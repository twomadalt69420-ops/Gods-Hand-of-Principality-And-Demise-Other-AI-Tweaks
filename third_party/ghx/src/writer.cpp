#include "ghx/writer.hpp"
#include "ghx/temporal.hpp"
#include <openssl/sha.h>
#include <deque>
#include <future>
#include <limits>
#include <stdexcept>
#include <utility>
namespace ghx {
namespace {
using U=std::uint64_t;
using S=std::string;
using V=std::string_view;
constexpr std::size_t max_meta=64u<<20;
void check(bool b,const char* msg) { if(!b) throw std::runtime_error(msg); }
void le(S& out,U n,unsigned bytes=4) {
    for(unsigned i=0;i<bytes;++i) out.push_back(char((n>>(8*i))&255));
}
S hash(V data) {
    unsigned char digest[SHA256_DIGEST_LENGTH];
    check(SHA256(reinterpret_cast<const unsigned char*>(data.data()),data.size(),digest)!=nullptr,"SHA-256 failure");
    return S(reinterpret_cast<const char*>(digest),sizeof digest);
}
struct Result {
    S bytes;
    std::array<S,3> bounds;
};
Result encode(S raw,U rows,WriterOptions options) {
    auto encoded=encode_block(raw,options.profile);
    Result result;
    result.bytes="BLK1";result.bytes.push_back(char(encoded.codec));result.bytes.append(3,'\0');
    le(result.bytes,rows);le(result.bytes,raw.size());le(result.bytes,encoded.payload.size());
    result.bytes+=hash(raw);result.bytes+=encoded.payload;
    if(options.indexed) result.bounds=temporal_bounds(raw);
    return result;
}
void append_bounded(S& dst,V value) {
    check(value.size()<=max_meta-dst.size(),"manifest exceeds limit");dst.append(value);
}
}
struct Writer::Impl {
    std::ostream& out;
    WriterOptions options;
    S raw;
    U position=0,total=0,rows=0;
    std::uint32_t previous=0;
    bool finished=false,failed=false;
    std::deque<std::future<Result>> pending;
    S offsets,index;
    Impl(std::ostream& o,WriterOptions opts):out(o),options(opts) {
        check(opts.block_size>0 && opts.block_size<=max_block,"invalid block target");
        check(opts.workers>=1 && opts.workers<=4,"workers must be 1..4");
        S header="GHX1";le(header,opts.indexed?2:1);write(header);
    }
    void write(V v) {
        check(v.size()<=std::numeric_limits<U>::max()-position,"archive offset overflow");
        out.write(v.data(),static_cast<std::streamsize>(v.size()));
        check(bool(out),"archive write failed");position+=v.size();
    }
    void publish(Result result) {
        if(!offsets.empty()) append_bounded(offsets,",");
        append_bounded(offsets,std::to_string(position));
        if(options.indexed) {
            if(!index.empty()) append_bounded(index,",");
            append_bounded(index,"[\""+result.bounds[0]+"\",\""+result.bounds[1]+"\",\""+result.bounds[2]+"\"]");
        }
        write(result.bytes);
    }
    void drain() {
        auto result=pending.front().get();pending.pop_front();publish(std::move(result));
    }
    void flush() {
        if(!rows) return;
        auto count=rows;rows=0;
        S data;data.swap(raw);
        if(options.workers==1) publish(encode(std::move(data),count,options));
        else {
            auto opts=options;
            pending.push_back(std::async(std::launch::async,[data=std::move(data),count,opts]() mutable {
                return encode(std::move(data),count,opts);
            }));
            if(pending.size()>=options.workers) drain();
        }
    }
};
Writer::Writer(std::ostream& out,WriterOptions options):impl_(std::make_unique<Impl>(out,options)){}
Writer::~Writer()=default;
void Writer::append(std::uint32_t section,V note) {
    auto& p=*impl_;
    check(!p.finished && !p.failed,"writer is closed");
    try {
        check(!note.empty() && note.size()<=max_note,"invalid note size");
        check(p.total<p.options.max_notes,"note budget exceeded");
        check(!p.total || section>=p.previous,"section order mismatch");
        validate_note_json(note);
        if(!p.raw.empty() && p.raw.size()+8+note.size()>p.options.block_size) p.flush();
        check(p.raw.size()+8+note.size()<=max_block,"record exceeds block capacity");
        le(p.raw,section);le(p.raw,note.size());p.raw.append(note);
        ++p.rows;++p.total;p.previous=section;
    } catch(...) {p.failed=true;throw;}
}
void Writer::append_verified_block(const VerifiedBlock& block) {
    auto& p=*impl_;
    check(!p.finished&&!p.failed,"writer is closed");
    try{
        check(block.count_>0&&!block.raw_.empty()&&!block.encoded_.empty(),"invalid verified block");
        check(block.count_<=p.options.max_notes-p.total,"note budget exceeded");
        check(!p.total||block.first_>=p.previous,"section order mismatch");
        p.flush();while(!p.pending.empty())p.drain();
        Result result;
        result.bytes=block.encoded_;
        if(p.options.indexed)result.bounds=temporal_bounds(block.raw_);
        p.publish(std::move(result));
        p.total+=block.count_;p.previous=block.last_;
    }catch(...){p.failed=true;throw;}
}
U Writer::finish(V skeleton) {
    auto& p=*impl_;
    check(!p.finished && !p.failed,"writer is closed");
    try {
        check(!skeleton.empty() && skeleton.size()<=max_meta,"invalid skeleton length");
        p.flush();while(!p.pending.empty()) p.drain();
        S meta="{\"chart\":";
        append_bounded(meta,skeleton);
        append_bounded(meta,",\"blocks\":[");append_bounded(meta,p.offsets);
        append_bounded(meta,"],\"notes\":"+std::to_string(p.total));
        if(p.options.indexed) {
            append_bounded(meta,",\"temporal\":[");append_bounded(meta,p.index);append_bounded(meta,"]");
        }
        append_bounded(meta,"}");
        auto offset=p.position;p.write(meta);
        S footer="GHXE";le(footer,offset,8);le(footer,meta.size(),8);footer+=hash(meta);
        p.write(footer);p.out.flush();check(bool(p.out),"archive flush failed");
        p.finished=true;return p.total;
    } catch(...) {p.failed=true;throw;}
}
}
