#include "ghx/writer.hpp"
#include "ghx/temporal.hpp"
#include "limits.hpp"
#include "worker_pool.hpp"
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
Result encode(V raw,U rows,WriterOptions options) {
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
    std::vector<Result> whole;whole.push_back(encode(raw,rows,options));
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
// Recover ordinary physical frames and recompute their index bounds from
// exact source slices. No checkpoint-supplied temporal metadata is trusted.
std::vector<Result> recover_window(V raw,U rows,const std::vector<S>& frames,const WriterOptions& options){
    check(!frames.empty() && frames.size()<=4,"invalid checkpoint partition");
    std::vector<Result> results;std::size_t offset=0;U total=0;
    for(const auto& frame:frames){
        V data(frame);std::size_t pos=0;U n=0,size=0;unsigned codec=0;V checksum;
        auto integer=[&](unsigned width){
            check(width<=data.size()-pos,"short checkpoint frame integer");
            U value=0;for(unsigned i=0;i<width;++i)value|=U(static_cast<unsigned char>(data[pos++]))<<(8*i);return value;
        };
        auto var=[&](){
            U value=0;for(unsigned i=0;i<4;++i){
                auto b=integer(1);value|=(b&127)<<(7*i);
                if(b<128){check(!i || b,"noncanonical checkpoint integer");return value;}
            }throw std::runtime_error("oversized checkpoint integer");
        };
        if(options.compact_blocks){
            codec=static_cast<unsigned>(integer(1));n=var();size=var();
        }else{
            check(data.size()>=52 && data.substr(0,4)=="BLK1" && data.substr(5,3)==V("\0\0\0",3),"invalid checkpoint frame header");
            pos=4;codec=static_cast<unsigned>(integer(1));pos+=3;n=integer(4);size=integer(4);
            auto stored=integer(4);check(stored==data.size()-52,"checkpoint frame length mismatch");
        }
        check((codec<=26 || codec==30 || (codec==27&&options.models)) && pos<=data.size() && data.size()-pos>32 &&
              data.size()-pos-32<=max_block && n>0 && n<=rows-total &&
              size>0 && size<=max_block && size<=raw.size()-offset && n<=size/8,
              "invalid checkpoint block");
        checksum=data.substr(pos,32);pos+=32;
        auto part=raw.substr(offset,static_cast<std::size_t>(size));
        check(hash(part)==checksum && (codec==27?decode_trained(data.substr(pos),static_cast<std::size_t>(size),*options.models):decode_block(codec,data.substr(pos),static_cast<std::size_t>(size)))==part,
              "checkpoint frame differs from source");
        std::size_t cursor=0;U count=0;
        while(cursor<part.size()){
            check(part.size()-cursor>=8,"checkpoint split cuts a record");
            U length=0;for(unsigned i=0;i<4;++i)length|=U(static_cast<unsigned char>(part[cursor+4+i]))<<(8*i);
            check(length>0 && length<=max_note && length<=part.size()-cursor-8,"checkpoint split cuts a record");
            cursor+=8+static_cast<std::size_t>(length);++count;
        }
        check(count==n,"checkpoint partition row mismatch");
        Result result;
        // The fork's internal Result always carries a legacy BLK1 header,
        // even when the journal stores the exact compact physical frame.
        result.bytes="BLK1";result.bytes.push_back(char(codec));result.bytes.append(3,'\0');
        le(result.bytes,n);le(result.bytes,size);le(result.bytes,data.size()-pos);
        result.bytes.append(checksum);result.bytes.append(data.substr(pos));
        if(options.indexed)result.bounds=temporal_bounds(part);
        results.push_back(std::move(result));offset+=static_cast<std::size_t>(size);total+=n;
    }
    check(offset==raw.size() && total==rows,"checkpoint partition coverage mismatch");
    return results;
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
// Check a recovered zlib candidate against the exact page bytes. The
// empty sentinel is permitted only as trusted local encoder state; the
// final Reader independently checks the selected page and every record.
S cached_page(V raw,unsigned kind,U ordinal,const PageCompressionCache& cache){
    if(!cache)return compress_manifest(raw,0);
    check(raw.size()>0&&raw.size()<=max_block,"page cache input exceeds bounds");
    auto result=cache(kind,ordinal,raw,[&](){return compress_manifest(raw,0);});
    if(result.empty())return result;
    check(result.size()<raw.size(),"invalid cached compression extent");
    S restored(raw.size()+1,'\0');
    z_stream z{};
    check(inflateInit(&z)==Z_OK,"page cache inflate init failed");
    struct Cleanup {z_stream* z;~Cleanup(){inflateEnd(z);}} guard{&z};
    z.next_in=reinterpret_cast<Bytef*>(result.data());z.avail_in=static_cast<uInt>(result.size());
    z.next_out=reinterpret_cast<Bytef*>(restored.data());z.avail_out=static_cast<uInt>(restored.size());
    check(inflate(&z,Z_FINISH)==Z_STREAM_END&&z.avail_in==0&&z.total_out==raw.size()&&
          V(restored).substr(0,raw.size())==raw,"cached page differs from exact input");
    return result;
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
    PageCompressionCache cache;
    explicit PageSpool(std::size_t w,bool i,PageCompressionCache c={}):width(w),indexed(i),cache(std::move(c)){}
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
            auto compressed=cached_page(*raw,raw==&json?0u:1u,entry_count,cache);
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
                auto packed=cached_page(raw,3,i/group_width,cache);const auto& data=packed.empty()?raw:packed;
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
    PageCompressionCache cache;
    explicit SectionSpool(std::size_t w,PageCompressionCache c={}):width(w),cache(std::move(c)){}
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
        auto packed=cached_page(pending,2,entry_count,cache);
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
    struct Pending {std::shared_future<std::vector<Result>> task;std::shared_ptr<const S> checkpoint_raw;U rows=0;};
    std::deque<Pending> pending;
    S cached_raw;
    U cached_rows=0;
    std::vector<Result> cached_results;
    std::shared_future<std::vector<Result>> cached_future;
    WindowCacheStats cache_stats;
    S offsets,index;
    std::unique_ptr<PageSpool> spool;
    std::unique_ptr<SectionSpool> section_spool;
    // Declared last: join all tasks before other writer members are destroyed.
    std::unique_ptr<detail::WorkerPool> pool;
    detail::WorkerPool& workers(){
        if(!pool)pool=std::make_unique<detail::WorkerPool>(options.workers);
        return *pool;
    }
    Impl(std::ostream& o,WriterOptions opts):out(o),options(opts) {
        check(opts.block_size>0 && opts.block_size<=max_block,"invalid block target");
        check(opts.workers>=1 && opts.workers<=4,"workers must be 1..4");
        check(!opts.checkpoint_encoder||(opts.workers==1&&!opts.adaptive_blocks&&!opts.models&&!opts.reuse_identical_blocks),"checkpoint requires fixed single-worker encoding without cache or bank");
        check(bool(opts.checkpoint_recover)==bool(opts.checkpoint_commit)&&(!opts.checkpoint_recover||(!opts.checkpoint_encoder&&!opts.reuse_identical_blocks)),"invalid window checkpoint hooks");
        check(opts.page_rows<=4096&&(!opts.compact_blocks||opts.page_rows)&&(!opts.models||opts.compact_blocks),"invalid page rows or compact/model layout");
        if(opts.models)for(const auto& model:*opts.models){unsigned sum=0;for(auto n:model){check(n&&n<=4096-sum,"invalid model frequency");sum+=n;}check(sum==4096,"invalid model sum");}
        if(opts.page_rows)spool=std::make_unique<PageSpool>(opts.page_rows,opts.indexed,opts.page_compression_cache);
        check(opts.section_rows<=4096&&(!opts.section_rows||(opts.compact_blocks&&opts.page_rows)),"section pages require compact paged blocks");
        if(opts.section_rows)section_spool=std::make_unique<SectionSpool>(opts.section_rows,opts.page_compression_cache);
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
    void commit_window(V data,U count,const std::vector<Result>& results){
        std::vector<S> frames;frames.reserve(results.size());
        for(const auto& r:results){
            const auto& b=r.bytes;
            if(!options.compact_blocks){frames.push_back(b);continue;}
            check(b.size()>=53&&V(b).substr(0,4)=="BLK1","invalid internal block header");
            auto field=[&](size_t at){U n=0;for(unsigned i=0;i<4;++i)n|=U(static_cast<unsigned char>(b[at+i]))<<(8*i);return n;};
            check(field(16)==b.size()-52,"invalid internal frame extent");
            S frame(1,b[4]);var(frame,field(8));var(frame,field(12));
            frame.append(b,20,32);frame.append(b,52,S::npos);
            frames.push_back(std::move(frame));
        }
        (void)recover_window(data,count,frames,options);
        options.checkpoint_commit(data,count,frames);
    }
    void drain() {
        auto& next=pending.front();
        const auto& results=next.task.get();
        if(options.checkpoint_commit){check(bool(next.checkpoint_raw),"missing checkpoint raw window");commit_window(*next.checkpoint_raw,next.rows,results);}
        for(const auto& r:results)publish(r);
        pending.pop_front();
    }
    void flush() {
        if(!rows) return;
        auto count=rows;rows=0;
        S data;data.swap(raw);
        if(options.checkpoint_recover){
            auto recovered=options.checkpoint_recover(data,count);
            if(!recovered.empty()){
                check(pending.empty(),"recovered checkpoint after newly scheduled window");
                for(const auto& r:recover_window(data,count,recovered,options))publish(r);
                return;
            }
            if(options.workers==1){
                auto results=segment(data,count,options);commit_window(data,count,results);
                for(const auto& r:results)publish(r);
            }else{
                auto opts=options;opts.checkpoint_recover={};opts.checkpoint_commit={};opts.page_compression_cache={};
                auto shared=std::make_shared<const S>(std::move(data));
                auto task=workers().submit([shared,count,opts](){return segment(*shared,count,opts);}).share();
                pending.push_back(Pending{std::move(task),std::move(shared),count});
                if(pending.size()>=options.workers)drain();
            }
            return;
        }
        const bool hit=options.reuse_identical_blocks&&count==cached_rows&&data==cached_raw;
        if(hit)++cache_stats.hits;else ++cache_stats.misses;
        if(!hit&&options.reuse_identical_blocks){cached_raw=data;cached_rows=count;}
        if(options.workers==1){
            if(options.reuse_identical_blocks){
                if(!hit)cached_results=segment(data,count,options);
                for(const auto& r:cached_results)publish(r);
            }else for(const auto& r:segment(data,count,options))publish(r);
        }else{
            if(hit)pending.push_back(Pending{cached_future,{},0});
            else{
                auto opts=options;opts.page_compression_cache={};
                auto task=workers().submit([data=std::move(data),count,opts]() mutable {
                    return segment(data,count,opts);
                }).share();
                if(options.reuse_identical_blocks)cached_future=task;
                pending.push_back(Pending{std::move(task),{},0});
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
std::vector<std::string> encode_checkpoint_window(V raw,U rows,WriterOptions options){
    check(rows>0&&!raw.empty()&&raw.size()<=max_block&&!options.models&&!options.checkpoint_encoder&&
          !options.checkpoint_recover&&!options.checkpoint_commit,"invalid prefix encoder window");
    std::vector<S> frames;
    for(auto& result:segment(raw,rows,options))frames.push_back(std::move(result.bytes));
    return frames;
}
void Writer::append_checkpoint_frame(V frame){
    auto& p=*impl_;
    check(!p.finished&&!p.failed,"writer is closed");
    try{
        check(!p.options.models&&!p.options.checkpoint_encoder&&!p.options.checkpoint_recover&&!p.options.checkpoint_commit,
              "invalid prefix writer configuration");
        check(frame.size()>=53&&frame.substr(0,4)=="BLK1"&&frame.substr(5,3)==V("\0\0\0",3),"invalid prefix frame header");
        auto field=[&](size_t at){U n=0;for(unsigned i=0;i<4;++i)n|=U(static_cast<unsigned char>(frame[at+i]))<<(8*i);return n;};
        auto codec=static_cast<unsigned char>(frame[4]);auto count=field(8),size=field(12),stored=field(16);
        check((codec<=26||codec==30)&&count>0&&size>0&&size<=max_block&&count<=size/8&&
              stored>0&&stored<=max_block&&stored==frame.size()-52&&count<=p.options.max_notes-p.total,
              "invalid prefix frame extent or count");
        auto raw=decode_block(codec,frame.substr(52),static_cast<size_t>(size));
        check(raw.size()==size&&hash(raw)==frame.substr(20,32),"prefix frame checksum mismatch");
        V data(raw);size_t pos=0;U seen=0;auto previous=p.previous;
        while(pos<data.size()){
            check(data.size()-pos>=8,"short prefix record");
            auto integer=[&](size_t at){U n=0;for(unsigned i=0;i<4;++i)n|=U(static_cast<unsigned char>(data[at+i]))<<(8*i);return n;};
            auto section=integer(pos),length=integer(pos+4);pos+=8;
            check(length>0&&length<=max_note&&length<=data.size()-pos&&seen<count&&
                  ((!p.total&&!seen)||section>=previous),"invalid prefix record");
            validate_note_json(data.substr(pos,static_cast<size_t>(length)));pos+=static_cast<size_t>(length);
            previous=static_cast<std::uint32_t>(section);++seen;
        }
        check(seen==count,"prefix frame note count mismatch");
        p.flush();while(!p.pending.empty())p.drain();
        Result result;result.bytes=frame;if(p.options.indexed)result.bounds=temporal_bounds(raw);
        p.publish(result);p.total+=count;p.previous=previous;
    }catch(...){p.failed=true;throw;}
}
void Writer::append_research_frame(unsigned tag,U count,std::size_t raw_size,V checksum,V payload){
    auto& p=*impl_;
    check(!p.finished&&!p.failed,"writer is closed");
    try{
        check(p.options.compact_blocks&&p.options.page_rows&&!p.options.indexed&&!p.options.models&&
              !p.options.section_rows&&!p.options.directory_groups&&!p.options.checkpoint_encoder&&
              !p.options.checkpoint_recover&&!p.options.checkpoint_commit,"invalid research replay layout");
        check(tag<=255&&tag!=27&&count>0&&raw_size>0&&raw_size<=max_block&&count<=raw_size/8&&
              count<=p.options.max_notes-p.total&&checksum.size()==32&&!payload.empty()&&payload.size()<=max_block,
              "invalid research replay frame");
        check(p.raw.empty()&&p.pending.empty(),"mixed research replay");
        Result result;result.bytes="BLK1";result.bytes.push_back(char(tag));result.bytes.append(3,'\0');
        le(result.bytes,count);le(result.bytes,raw_size);le(result.bytes,payload.size());
        result.bytes.append(checksum);result.bytes.append(payload);
        p.publish(result);p.total+=count;
    }catch(...){p.failed=true;throw;}
}
void Writer::append_indexed_research_block(const VerifiedBlock& block,unsigned tag,V payload){
    auto& p=*impl_;
    check(!p.finished&&!p.failed,"writer is closed");
    try{
        check(p.options.compact_blocks&&p.options.page_rows&&!p.options.indexed&&!p.options.models&&
              !p.options.section_rows&&!p.options.directory_groups&&!p.options.checkpoint_encoder&&
              !p.options.checkpoint_recover&&!p.options.checkpoint_commit,"invalid research writer configuration");
        check((tag==43||tag==44||tag==45)&&!payload.empty()&&payload.size()<=max_block&&block.count_>0&&
              block.encoded_.size()>=53&&block.count_<=p.options.max_notes-p.total&&
              (!p.total||block.first_>=p.previous),"invalid research block");
        p.flush();while(!p.pending.empty())p.drain();
        Result result;result.bytes=block.encoded_.substr(0,52);result.bytes[4]=char(tag);
        S size;le(size,payload.size(),4);result.bytes.replace(16,4,size);result.bytes.append(payload);
        p.publish(result);p.total+=block.count_;p.previous=block.last_;
    }catch(...){p.failed=true;throw;}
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
        if(p.options.checkpoint_recover){
            check(p.options.models&&!preserve_model_payload,"verified-block checkpoint requires trained pass");
            auto frames=p.options.checkpoint_recover(block.raw_,block.count_);
            if(!frames.empty()){
                auto recovered=recover_window(block.raw_,block.count_,frames,p.options);
                check(recovered.size()==1,"trained checkpoint changed baseline partition");
                p.publish(recovered.front());
                p.total+=block.count_;p.previous=block.last_;return;
            }
        }
        Result result;
        result.bytes=block.encoded_;
        if(p.options.models&&!preserve_model_payload){auto trained=encode_trained(block.raw_,*p.options.models);
            if(!trained.empty()&&trained.size()<result.bytes.size()-52){
                result.bytes.resize(52);result.bytes[4]=char(27);
                S size;le(size,trained.size());result.bytes.replace(16,4,size);result.bytes+=trained;
            }
        }
        if(p.options.indexed)result.bounds=block.bounds_verified_?block.bounds_:temporal_bounds(block.raw_);
        if(p.options.checkpoint_commit)p.commit_window(block.raw_,block.count_,std::vector<Result>{result});
        p.publish(result);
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
