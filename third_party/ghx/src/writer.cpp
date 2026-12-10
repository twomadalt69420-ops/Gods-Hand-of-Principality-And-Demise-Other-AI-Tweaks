#include "ghx/writer.hpp"
#include "ghx/temporal.hpp"
#include "limits.hpp"
#include <openssl/sha.h>
#include <openssl/evp.h>
#include <cstdio>
#include <algorithm>
#include <zlib.h>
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
    auto encoded=options.checkpoint_encoder?options.checkpoint_encoder(raw,rows):encode_block(raw,options.profile);
    if(options.models){auto trained=encode_trained(raw,*options.models);
        if(!trained.empty()&&trained.size()<encoded.payload.size())encoded={27,std::move(trained)};}
    Result result;
    result.bytes="BLK1";result.bytes.push_back(char(encoded.codec));result.bytes.append(3,'\0');
    le(result.bytes,rows);le(result.bytes,raw.size());le(result.bytes,encoded.payload.size());
    result.bytes+=hash(raw);result.bytes+=encoded.payload;
    if(options.indexed) result.bounds=temporal_bounds(raw);
    return result;
}
std::vector<Result> segment(V raw,U rows,WriterOptions options,unsigned depth=2) {
    std::vector<Result> whole;whole.push_back(encode(S(raw),rows,options));
    if(!options.adaptive_blocks || !depth || raw.size()<2048)return whole;
    std::size_t p=0,cut=0,section_cut=0,distance=std::numeric_limits<std::size_t>::max(),section_distance=distance;
    U count=0,left=0,section_left=0,previous=0;
    while(p<raw.size()) {
        check(raw.size()-p>=8,"truncated segmentation record");
        U n=0,section=0;
        for(unsigned i=0;i<4;++i){n|=U(static_cast<unsigned char>(raw[p+4+i]))<<(8*i);
            section|=U(static_cast<unsigned char>(raw[p+i]))<<(8*i);}
        if(count && section!=previous && p>=1024 && raw.size()-p>=1024){
            auto d=p*2>raw.size()?p*2-raw.size():raw.size()-p*2;
            if(d<section_distance){section_distance=d;section_cut=p;section_left=count;}
        }
        previous=section;
        check(n && n<=raw.size()-p-8,"invalid segmentation record");
        p+=8+static_cast<std::size_t>(n);++count;
        if(p>=1024 && raw.size()-p>=1024) {
            auto d=p*2>raw.size()?p*2-raw.size():raw.size()-p*2;
            if(d<distance){distance=d;cut=p;left=count;}
        }
    }
    check(count==rows,"segmentation count mismatch");
    if(!cut)return whole;
    std::size_t best_cost=whole.front().bytes.size()+64;
    auto try_cut=[&](std::size_t at,U n){
        auto a=segment(raw.substr(0,at),n,options,depth-1);
        auto b=segment(raw.substr(at),rows-n,options,depth-1);
        std::size_t cost=0;
        for(const auto& r:a)cost+=r.bytes.size()+64;
        for(const auto& r:b)cost+=r.bytes.size()+64;
        if(cost>=best_cost)return;
        best_cost=cost;
        for(auto& r:b)a.push_back(std::move(r));
        whole=std::move(a);
    };
    try_cut(cut,left);
    if(depth==2 && section_cut && section_cut!=cut)try_cut(section_cut,section_left);
    return whole;
}
// Keep only a smaller compressed envelope; avoid compressBound-sized
// allocations and platform-dependent 32-bit zlib aggregate counters.
S compress_manifest(V raw,unsigned prefix=4) {
    if(raw.size()<=prefix || (prefix==4 && raw.size()>0xffffffffULL))return {};
    S result;le(result,raw.size(),prefix);
    z_stream z{};
    check(deflateInit(&z,9)==Z_OK,"manifest compression init failed");
    struct Cleanup {z_stream* z;~Cleanup(){deflateEnd(z);}} guard{&z};
    std::array<unsigned char,65536> output{};
    std::size_t pos=0;
    for(;;) {
        if(!z.avail_in && pos<raw.size()) {
            auto k=std::min<std::size_t>(1u<<20,raw.size()-pos);
            z.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(raw.data()+pos));
            z.avail_in=static_cast<uInt>(k);pos+=k;
        }
        z.next_out=output.data();z.avail_out=static_cast<uInt>(output.size());
        auto r=deflate(&z,pos==raw.size()?Z_FINISH:Z_NO_FLUSH);
        check(r==Z_OK || r==Z_STREAM_END,"manifest compression failed");
        auto made=output.size()-z.avail_out;
        if(made>=raw.size()-result.size())return {};
        result.append(reinterpret_cast<const char*>(output.data()),made);
        if(r==Z_STREAM_END) {
            check(pos==raw.size() && !z.avail_in,"manifest compression incomplete");
            return result;
        }
    }
}
// Temporary disk files are owned by RAII, not retained in the output directory.
class Spool {
    std::unique_ptr<std::FILE,decltype(&std::fclose)> f_{std::tmpfile(),std::fclose};
public:
    Spool(){check(bool(f_),"cannot create page spool");}
    void write(V v){check(std::fwrite(v.data(),1,v.size(),f_.get())==v.size(),"page spool write failed");}
    void rewind(){check(std::fflush(f_.get())==0 && std::fseek(f_.get(),0,SEEK_SET)==0,"page spool rewind failed");}
    std::size_t read(char* data,std::size_t n){
        auto got=std::fread(data,1,n,f_.get());
        check(!std::ferror(f_.get()),"page spool read failed");return got;
    }
};
void var(S& s,U n){while(n>=128){s.push_back(char((n&127)|128));n>>=7;}s.push_back(char(n));}
struct PageRow {U offset;std::array<S,3> bounds;};
struct PageSpool {
    Spool pages,entries;
    std::vector<PageRow> rows;
    U bytes=0,blocks=0,entry_count=0;
    std::size_t charge=0,width;
    bool indexed;
    explicit PageSpool(std::size_t w,bool i):width(w),indexed(i){}
    void append(U offset,const std::array<S,3>& bounds){
        // Bound both candidate encodings before accumulating another row.
        std::size_t cost=96;
        if(indexed)for(const auto& b:bounds){check(b.size()<=max_note,"page bound exceeds limit");cost+=b.size();}
        check(cost<=max_block-charge,"page exceeds budget; choose fewer page rows");
        charge+=cost;rows.push_back({offset,indexed?bounds:std::array<S,3>{}});++blocks;
        if(rows.size()==width)flush();
    }
    void flush(){
        if(rows.empty())return;
        S json="[",binary="PGD1";
        for(std::size_t i=0;i<rows.size();++i){
            const auto& row=rows[i];
            if(i){json+=",";var(binary,row.offset-rows[i-1].offset);}
            json+="["+std::to_string(row.offset);
            if(indexed)json+=",[\""+row.bounds[0]+"\",\""+row.bounds[1]+"\",\""+row.bounds[2]+"\"]";
            json+="]";
        }
        json+="]";
        if(indexed)for(unsigned j=0;j<3;++j)for(const auto& row:rows){var(binary,row.bounds[j].size());binary+=row.bounds[j];}
        S best;std::size_t raw_size=0;
        for(const auto* raw:{&json,&binary}){
            check(raw->size()<=max_block,"page exceeds block limit");
            auto compressed=compress_manifest(*raw,0);
            auto& candidate=compressed.empty()?*raw:compressed;
            if(best.empty() || candidate.size()<best.size() ||
               (candidate.size()==best.size() && raw->size()<raw_size)){
                best=candidate;raw_size=raw->size();
            }
        }
        S entry;le(entry,bytes,8);le(entry,rows.front().offset,8);
        le(entry,best.size());le(entry,raw_size);entry+=hash(best);
        check(best.size()<=std::numeric_limits<U>::max()-bytes,"page spool offset overflow");
        entries.write(entry);pages.write(best);bytes+=best.size();++entry_count;
        rows.clear();charge=0;
    }
    template<class Write>
    S finish(U block_end,Write write,std::size_t group_width=0){
        flush();pages.rewind();std::array<char,65536> buf{};
        U copied=0;
        while(auto n=pages.read(buf.data(),buf.size())){write(V(buf.data(),n));copied+=n;}
        check(copied==bytes,"page spool size mismatch");
        entries.rewind();
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        check(ctx && EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"directory hash init failed");
        auto next_entry=[&](){
            check(entries.read(buf.data(),56)==56,"truncated entry spool");
            U offset=0;for(unsigned j=0;j<8;++j)offset|=U(static_cast<unsigned char>(buf[j]))<<(8*j);
            check(offset<=std::numeric_limits<U>::max()-block_end,"page offset overflow");
            S entry;le(entry,offset+block_end,8);entry.append(buf.data()+8,48);return entry;
        };
        auto emit=[&](V entry){
            check(EVP_DigestUpdate(ctx.get(),entry.data(),entry.size())==1,"directory hash failed");write(entry);
        };
        if(!group_width){for(U i=0;i<entry_count;++i)emit(next_entry());}
        else{
            check(group_width==16 || group_width==64 || group_width==256,"invalid group width");
            Spool body;U groups=entry_count/group_width+(entry_count%group_width!=0);
            check(groups<=std::numeric_limits<U>::max()/48,"group table overflow");
            U offset=groups*48;
            auto get=[](V v,unsigned at,unsigned n){U x=0;for(unsigned j=0;j<n;++j)x|=U(static_cast<unsigned char>(v[at+j]))<<(8*j);return x;};
            for(U i=0;i<entry_count;){
                U count=std::min<U>(group_width,entry_count-i),previous=0,next=0;S raw;
                for(U j=0;j<count;++j){
                    auto row=next_entry();auto pos=get(row,0,8),first=get(row,8,8),stored=get(row,16,4),size=get(row,20,4);
                    if(!j){var(raw,pos);next=pos;}
                    check(pos==next && first>previous && stored>0 && stored<=size && size<=max_block && stored<=std::numeric_limits<U>::max()-next,"invalid group page entry");
                    var(raw,first-previous);var(raw,stored);var(raw,size-stored);raw.append(row,24,32);
                    previous=first;next+=stored;
                }
                auto packed=compress_manifest(raw,0);const auto& data=packed.empty()?raw:packed;
                S entry;le(entry,offset,8);le(entry,data.size());le(entry,raw.size());entry+=hash(data);
                emit(entry);body.write(data);check(data.size()<=std::numeric_limits<U>::max()-offset,"group extent overflow");offset+=data.size();i+=count;
            }
            U written=groups*48;body.rewind();
            while(auto n=body.read(buf.data(),buf.size())){write(V(buf.data(),n));written+=n;}
            check(written==offset,"group body size mismatch");
        }
        check(entries.read(buf.data(),1)==0,"trailing entry spool data");
        std::array<unsigned char,32> digest{};unsigned len=0;
        check(EVP_DigestFinal_ex(ctx.get(),digest.data(),&len)==1 && len==32,"directory hash failed");
        S hex;constexpr char alphabet[]="0123456789abcdef";
        for(auto b:digest){hex+=alphabet[b>>4];hex+=alphabet[b&15];}return hex;
    }
};
struct SectionSpool {
    Spool pages,entries;
    S pending="[";
    U count=0,bytes=0,entry_count=0;
    std::size_t rows=0,width;
    explicit SectionSpool(std::size_t w):width(w){}
    void append(U ordinal,V skeleton){
        check(ordinal==count && ordinal<(U(1)<<32),"section ordinal mismatch");
        check(!skeleton.empty() && pending.size()<max_block &&
              skeleton.size()<=max_block-pending.size()-1 &&
              (!rows || skeleton.size()<max_block-pending.size()-1),
              "section page exceeds limit; choose fewer section rows");
        if(rows)pending.push_back(',');
        pending.append(skeleton);++count;++rows;
        if(rows==width)flush();
    }
    void append_stored(V stored,std::size_t raw,U n){
        check(!rows && n>0 && n<=width && count<= (U(1)<<32)-n &&
              !stored.empty() && stored.size()<=raw && raw<=max_block,
              "invalid copied section page");
        check(stored.size()<=std::numeric_limits<U>::max()-bytes,"section spool overflow");
        S entry;le(entry,bytes,8);le(entry,stored.size());le(entry,raw);entry+=hash(stored);
        entries.write(entry);pages.write(stored);bytes+=stored.size();++entry_count;count+=n;
    }
    void flush(){
        if(!rows)return;
        pending.push_back(']');
        auto packed=compress_manifest(pending,0);
        const auto& stored=packed.empty()?pending:packed;
        check(stored.size()<=std::numeric_limits<U>::max()-bytes,"section spool overflow");
        S entry;le(entry,bytes,8);le(entry,stored.size());le(entry,pending.size());entry+=hash(stored);
        entries.write(entry);pages.write(stored);bytes+=stored.size();++entry_count;
        pending="[";rows=0;
    }
    template<class Write>
    S finish(U start,Write write){
        flush();
        check(bytes<=std::numeric_limits<U>::max()-start,"section directory overflow");
        auto directory=start+bytes;
        std::array<char,65536> buf{};
        pages.rewind();U copied=0;
        while(auto n=pages.read(buf.data(),buf.size())){write(V(buf.data(),n));copied+=n;}
        check(copied==bytes,"section spool size mismatch");
        entries.rewind();
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        check(ctx && EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"section directory hash init failed");
        for(U i=0;i<entry_count;++i){
            check(entries.read(buf.data(),48)==48,"truncated section entry spool");
            U offset=0;for(unsigned j=0;j<8;++j)offset|=U(static_cast<unsigned char>(buf[j]))<<(8*j);
            check(offset<=bytes,"section offset overflow");
            S entry;le(entry,start+offset,8);entry.append(buf.data()+8,40);
            check(EVP_DigestUpdate(ctx.get(),entry.data(),entry.size())==1,"section directory hash failed");write(entry);
        }
        check(entries.read(buf.data(),1)==0,"trailing section entry spool data");
        std::array<unsigned char,32> digest{};unsigned len=0;
        check(EVP_DigestFinal_ex(ctx.get(),digest.data(),&len)==1 && len==32,"section directory hash failed");
        S hex;constexpr char alphabet[]="0123456789abcdef";
        for(auto b:digest){hex+=alphabet[b>>4];hex+=alphabet[b&15];}
        return ",\"section_count\":"+std::to_string(count)+
               ",\"section_rows\":"+std::to_string(width)+
               ",\"section_start\":"+std::to_string(start)+
               ",\"section_directory\":"+std::to_string(directory)+
               ",\"section_directory_sha256\":\""+hex+"\"";
    }
};
void append_bounded(S& dst,V value) {
    auto max_meta=limits::manifest_bytes();
    check(dst.size()<=max_meta && value.size()<=max_meta-dst.size(),"manifest exceeds limit");dst.append(value);
}
}
struct Writer::Impl {
    std::ostream& out;
    WriterOptions options;
    S raw;
    U position=0,total=0,rows=0;
    std::uint32_t previous=0;
    bool finished=false,failed=false;
    std::deque<std::shared_future<std::vector<Result>>> pending;
    S cached_raw;
    U cached_rows=0;
    std::vector<Result> cached_results;
    std::shared_future<std::vector<Result>> cached_future;
    WindowCacheStats cache_stats;
    S offsets,index;
    std::unique_ptr<PageSpool> spool;
    std::unique_ptr<SectionSpool> section_spool;
    Impl(std::ostream& o,WriterOptions opts):out(o),options(opts) {
        check(opts.block_size>0 && opts.block_size<=max_block,"invalid block target");
        check(opts.workers>=1 && opts.workers<=4,"workers must be 1..4");
        check(!opts.checkpoint_encoder||(opts.workers==1&&!opts.adaptive_blocks&&!opts.models&&!opts.reuse_identical_blocks),"checkpoint requires fixed single-worker encoding without cache or bank");
        check(opts.page_rows<=4096&&(!opts.compact_blocks||opts.page_rows)&&(!opts.models||opts.compact_blocks),"invalid page rows or compact/model layout");
        if(opts.models)for(const auto& model:*opts.models){unsigned sum=0;for(auto n:model){check(n&&n<=4096-sum,"invalid model frequency");sum+=n;}check(sum==4096,"invalid model sum");}
        if(opts.page_rows)spool=std::make_unique<PageSpool>(opts.page_rows,opts.indexed);
        check(opts.section_rows<=4096&&(!opts.section_rows||(opts.compact_blocks&&opts.page_rows)),"section pages require compact paged blocks");
        if(opts.section_rows)section_spool=std::make_unique<SectionSpool>(opts.section_rows);
        if(opts.models)options.models=std::make_shared<const ModelBank>(*opts.models);
        check(!opts.directory_groups||(opts.compact_blocks&&opts.page_rows&&(opts.directory_groups==16||opts.directory_groups==64||opts.directory_groups==256)),"invalid grouped writer layout");
        S header="GHX1";le(header,opts.directory_groups?8:section_spool?(opts.models?7:6):spool?(opts.models?5:opts.compact_blocks?4:3):opts.indexed?2:1);write(header);
    }
    void write(V v) {
        check(v.size()<=std::numeric_limits<U>::max()-position,"archive offset overflow");
        out.write(v.data(),static_cast<std::streamsize>(v.size()));
        check(bool(out),"archive write failed");position+=v.size();
    }
    void publish(const Result& result) {
        if(spool){
            spool->append(position,result.bounds);
            if(options.compact_blocks){
                // All Result objects carry a verified legacy block header.
                // Keep its compressed payload and SHA-256 intact.
                auto& b=result.bytes;
                check(b.size()>=53&&V(b).substr(0,4)=="BLK1","invalid internal block header");
                auto field=[&](size_t at){U n=0;for(unsigned i=0;i<4;++i)n|=U(static_cast<unsigned char>(b[at+i]))<<(8*i);return n;};
                check(field(16)==b.size()-52,"invalid internal block extent");
                S header(1,b[4]);var(header,field(8));var(header,field(12));
                header.append(b,20,32);write(header);write(V(b).substr(52));
            }else write(result.bytes);
            return;
        }
        if(!offsets.empty()) append_bounded(offsets,",");
        append_bounded(offsets,std::to_string(position));
        if(options.indexed) {
            if(!index.empty()) append_bounded(index,",");
            append_bounded(index,"[\""+result.bounds[0]+"\",\""+result.bounds[1]+"\",\""+result.bounds[2]+"\"]");
        }
        write(result.bytes);
    }
    void drain() {
        auto task=std::move(pending.front());pending.pop_front();
        for(const auto& r:task.get())publish(r);
    }
    void flush() {
        if(!rows) return;
        auto count=rows;rows=0;
        S data;data.swap(raw);
        const bool hit=options.reuse_identical_blocks&&count==cached_rows&&data==cached_raw;
        if(hit)++cache_stats.hits;else ++cache_stats.misses;
        if(!hit&&options.reuse_identical_blocks){cached_raw=data;cached_rows=count;}
        if(options.workers==1){
            if(options.reuse_identical_blocks){
                if(!hit)cached_results=segment(data,count,options);
                for(const auto& r:cached_results)publish(r);
            }else for(const auto& r:segment(data,count,options))publish(r);
        }else{
            if(hit)pending.push_back(cached_future);
            else{
                auto opts=options;
                auto task=std::async(std::launch::async,[data=std::move(data),count,opts]() mutable {
                    return segment(data,count,opts);
                }).share();
                if(options.reuse_identical_blocks)cached_future=task;
                pending.push_back(std::move(task));
            }
            if(pending.size()>=options.workers)drain();
        }
    }
};
Writer::Writer(std::ostream& out,WriterOptions options):impl_(std::make_unique<Impl>(out,options)){}
Writer::~Writer()=default;
WindowCacheStats Writer::window_cache_stats() const noexcept{return impl_->cache_stats;}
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
void Writer::append_verified_block(const VerifiedBlock& block,bool preserve_model_payload) {
    auto& p=*impl_;
    check(!p.finished&&!p.failed,"writer is closed");
    try{
        check(block.count_>0&&!block.raw_.empty()&&block.encoded_.size()>=53,"invalid verified block");
        if(preserve_model_payload){
            check(p.options.models&&block.source_models_&&*p.options.models==*block.source_models_,
                  "verified source model bank differs from destination");
        }else check(block.reusable(),"trained block requires exact model reuse or re-encoding");
        check(block.count_<=p.options.max_notes-p.total,"note budget exceeded");
        check(!p.total||block.first_>=p.previous,"section order mismatch");
        p.flush();while(!p.pending.empty())p.drain();
        Result result;
        result.bytes=block.encoded_;
        if(p.options.models&&!preserve_model_payload){auto trained=encode_trained(block.raw_,*p.options.models);
            if(!trained.empty()&&trained.size()<result.bytes.size()-52){
                result.bytes.resize(52);result.bytes[4]=char(27);
                S size;le(size,trained.size());result.bytes.replace(16,4,size);result.bytes+=trained;
            }
        }
        if(p.options.indexed)result.bounds=block.bounds_verified_?block.bounds_:temporal_bounds(block.raw_);
        p.publish(std::move(result));
        p.total+=block.count_;p.previous=block.last_;
    }catch(...){p.failed=true;throw;}
}
void Writer::append_section(std::uint32_t section,V skeleton){
    auto& p=*impl_;check(!p.finished&&!p.failed,"writer is closed");
    try{check(bool(p.section_spool),"section paging is not enabled");
        validate_json_value(skeleton);p.section_spool->append(section,skeleton);
    }catch(...){p.failed=true;throw;}
}
U Writer::finish(V skeleton) {
    auto& p=*impl_;
    check(!p.finished && !p.failed,"writer is closed");
    try {
        check(!skeleton.empty() && skeleton.size()<=limits::manifest_bytes(),"invalid skeleton length");
        if(p.section_spool)check(!p.total||p.previous<p.section_spool->count,"missing final section skeleton");
        p.flush();while(!p.pending.empty()) p.drain();
        if(p.spool) {
            // Flush last page before computing the directory start.
            p.spool->flush();
            auto end=p.position;
            check(p.spool->bytes<=std::numeric_limits<U>::max()-end,"directory offset overflow");
            auto directory=end+p.spool->bytes;
            auto digest=p.spool->finish(end,[&](V v){p.write(v);},p.options.directory_groups);
            S meta="{\"chart\":";
            append_bounded(meta,skeleton);
            append_bounded(meta,",\"notes\":"+std::to_string(p.total)+
                ",\"blocks\":"+std::to_string(p.spool->blocks)+
                ",\"page_rows\":"+std::to_string(p.options.page_rows)+
                ",\"block_end\":"+std::to_string(end)+
                ",\"directory\":"+std::to_string(directory)+
                ",\"directory_sha256\":\""+digest+"\",\"indexed\":"+
                (p.options.indexed?"true":"false"));
            if(p.section_spool)append_bounded(meta,p.section_spool->finish(p.position,[&](V v){p.write(v);}));
            if(p.options.models){
                append_bounded(meta,",\"models\":[");
                for(unsigned i=0;i<5;++i){
                    if(i)append_bounded(meta,",");
                    append_bounded(meta,"[");
                    for(unsigned b=0;b<256;++b){
                        if(b)append_bounded(meta,",");
                        append_bounded(meta,std::to_string((*p.options.models)[i][b]));
                    }
                    append_bounded(meta,"]");
                }
                append_bounded(meta,"]");
            }
            if(p.options.directory_groups)append_bounded(meta,",\"base_revision\":"+std::to_string(p.section_spool?(p.options.models?7:6):(p.options.models?5:4))+",\"directory_groups\":"+std::to_string(p.options.directory_groups));
            append_bounded(meta,"}");
            S root(1,char(0));le(root,meta.size(),8);
            auto compressed=compress_manifest(meta,0);
            if(!compressed.empty()){root[0]=1;root+=compressed;}else root+=meta;
            auto offset=p.position;p.write(root);
            S footer=p.options.directory_groups?"GHP8":p.section_spool?(p.options.models?"GHP7":"GHP6"):p.options.models?"GHP5":p.options.compact_blocks?"GHP4":"GHP3";le(footer,offset,8);le(footer,root.size(),8);footer+=hash(root);
            p.write(footer);p.out.flush();check(bool(p.out),"archive flush failed");
            p.finished=true;return p.total;
        }
        S meta="{\"chart\":";
        append_bounded(meta,skeleton);
        append_bounded(meta,",\"blocks\":[");append_bounded(meta,p.offsets);
        append_bounded(meta,"],\"notes\":"+std::to_string(p.total));
        if(p.options.indexed) {
            append_bounded(meta,",\"temporal\":[");append_bounded(meta,p.index);append_bounded(meta,"]");
        }
        append_bounded(meta,"}");
        S footer="GHXE";
        if(p.options.compressed_manifest) {
            auto candidate=compress_manifest(meta);
            if(!candidate.empty()) {meta=std::move(candidate);footer="GHXZ";}
        }
        auto offset=p.position;p.write(meta);
        le(footer,offset,8);le(footer,meta.size(),8);footer+=hash(meta);
        p.write(footer);p.out.flush();check(bool(p.out),"archive flush failed");
        p.finished=true;return p.total;
    } catch(...) {p.failed=true;throw;}
}
void write_grouped_archive(Reader& reader,const std::filesystem::path& source,std::ostream& out,std::size_t width){
    const auto base=reader.base_revision();
    check(base>=4 && base<=7 && (width==0 || width==16 || width==64 || width==256),"invalid group layout");
    U position=0;
    auto write=[&](V data){
        check(data.size()<=std::numeric_limits<U>::max()-position,"archive offset overflow");
        out.write(data.data(),static_cast<std::streamsize>(data.size()));check(bool(out),"archive write failed");position+=data.size();
    };
    S header="GHX1";le(header,width?8:base);write(header);
    std::ifstream in(source,std::ios::binary);check(bool(in),"cannot open source");
    in.seekg(8);U left=reader.directory_offset()-8;std::array<char,65536> buf{};
    while(left){auto n=static_cast<std::size_t>(std::min<U>(left,buf.size()));in.read(buf.data(),static_cast<std::streamsize>(n));check(bool(in),"source prefix truncated");write(V(buf.data(),n));left-=n;}
    U directory=position;
    auto get=[](V v,unsigned at,unsigned n){U x=0;for(unsigned i=0;i<n;++i)x|=U(static_cast<unsigned char>(v[at+i]))<<(8*i);return x;};
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
    check(ctx && EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"directory hash init failed");
    auto entry_write=[&](V data){check(EVP_DigestUpdate(ctx.get(),data.data(),data.size())==1,"directory hash failed");write(data);};
    if(!width){
        for(std::size_t i=0;i<reader.directory_pages();++i)entry_write(reader.directory_entry(i));
    }else{
        Spool body;auto pages=reader.directory_pages();
        U groups=pages/width+(pages%width!=0);check(groups<=std::numeric_limits<U>::max()/48,"group table overflow");
        U offset=groups*48;
        for(std::size_t i=0;i<pages;){
            auto count=std::min(width,pages-i);S raw;U previous=0,next=0;
            for(std::size_t j=0;j<count;++j){
                auto row=reader.directory_entry(i+j);
                auto pos=get(row,0,8),first=get(row,8,8),stored=get(row,16,4),size=get(row,20,4);
                if(!j){var(raw,pos);next=pos;}
                check(pos==next && first>previous && stored>0 && stored<=size && size<=max_block && stored<=std::numeric_limits<U>::max()-next,"invalid page entry");
                var(raw,first-previous);var(raw,stored);var(raw,size-stored);raw.append(row,24,32);
                previous=first;next+=stored;
            }
            auto packed=compress_manifest(raw,0);const auto& data=packed.empty()?raw:packed;
            S entry;le(entry,offset,8);le(entry,data.size());le(entry,raw.size());entry+=hash(data);
            entry_write(entry);body.write(data);check(data.size()<=std::numeric_limits<U>::max()-offset,"group extent overflow");offset+=data.size();i+=count;
        }
        body.rewind();while(auto n=body.read(buf.data(),buf.size()))write(V(buf.data(),n));
        check(position-directory==offset,"group extent mismatch");
    }
    std::array<unsigned char,32> bytes{};unsigned len=0;check(EVP_DigestFinal_ex(ctx.get(),bytes.data(),&len)==1 && len==32,"directory hash failed");
    S hex;constexpr char alphabet[]="0123456789abcdef";for(auto b:bytes){hex+=alphabet[b>>4];hex+=alphabet[b&15];}
    // block_end is unchanged; derive it from the first page offset or the empty prefix.
    U end=reader.directory_pages()?get(reader.directory_entry(0),0,8):8;
    S meta="{\"chart\":";append_bounded(meta,reader.chart_json());
    append_bounded(meta,",\"notes\":"+std::to_string(reader.declared_notes())+",\"blocks\":"+std::to_string(reader.blocks())+
        ",\"page_rows\":"+std::to_string(reader.directory_page_rows())+",\"block_end\":"+std::to_string(end)+
        ",\"directory\":"+std::to_string(directory)+",\"directory_sha256\":\""+hex+"\",\"indexed\":"+(reader.indexed()?"true":"false"));
    if(base==5 || base==7){
        append_bounded(meta,",\"models\":[");
        const auto& models=reader.model_bank();
        for(unsigned i=0;i<5;++i){
            if(i)append_bounded(meta,",");append_bounded(meta,"[");
            for(unsigned j=0;j<256;++j){if(j)append_bounded(meta,",");append_bounded(meta,std::to_string(models[i][j]));}
            append_bounded(meta,"]");
        }
        append_bounded(meta,"]");
    }
    if(base>=6){
        SectionSpool sections(reader.section_page_rows());U remaining=reader.sections();
        for(U i=0;i<reader.section_pages();++i){auto page=reader.stored_section_page(i);auto n=std::min<U>(remaining,reader.section_page_rows());sections.append_stored(page.bytes,page.raw_size,n);remaining-=n;}
        check(!remaining,"section count mismatch");append_bounded(meta,sections.finish(position,write));
    }
    if(width)append_bounded(meta,",\"base_revision\":"+std::to_string(base)+",\"directory_groups\":"+std::to_string(width));
    append_bounded(meta,"}");S root(1,char(0));le(root,meta.size(),8);auto packed=compress_manifest(meta,0);
    if(!packed.empty()){root[0]=1;root+=packed;}else root+=meta;
    U offset=position;write(root);S footer="GHP";footer.push_back(char('0'+(width?8:base)));
    le(footer,offset,8);le(footer,root.size(),8);footer+=hash(root);write(footer);out.flush();check(bool(out),"archive flush failed");
}

}
