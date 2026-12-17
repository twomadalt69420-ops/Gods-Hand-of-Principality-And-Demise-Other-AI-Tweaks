#include "ghx/explicit_id_research.hpp"
#include "ghx/mapped_payload_research.hpp"
#include "ghx/codec.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <unordered_map>
#include <list>
#ifdef GHX_EXPLICIT_BROTLI_ENCODE
#include <brotli/encode.h>
#endif
#include <vector>
#include <zlib.h>
#include <bzlib.h>
#include <lzma.h>
#include <zstd.h>
#ifdef GHX_EXPLICIT_BROTLI
#include <brotli/decode.h>
#endif
#include <openssl/evp.h>

namespace ghx::research {
namespace {
using V = std::string_view;
using U = std::uint64_t;
void need(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
U le(V data) {
    need(data.size() <= 8, "integer extent");
    U v = 0;
    for (std::size_t i = 0; i < data.size(); ++i)
        v |= U(static_cast<unsigned char>(data[i])) << (8*i);
    return v;
}
struct Cursor {
    V data; std::size_t pos = 0;
    V take(std::size_t n) {
        need(n <= data.size()-pos, "short explicit extent");
        auto out = data.substr(pos,n); pos += n; return out;
    }
    U get(unsigned n) { return le(take(n)); }
};
unsigned bits(U v) { unsigned n=0; while(v){++n;v>>=1;} return n; }
U extract(V data, std::size_t i, unsigned width) {
    auto bit=i*width, byte=bit/8, shift=bit%8, n=(shift+width+7)/8;
    need(byte<=data.size() && n<=data.size()-byte,"packed extent");
    return (le(data.substr(byte,n))>>shift)&((U(1)<<width)-1);
}
void padding(V data, std::size_t n) {
    need(data.size()==(n+7)/8,"packed size");
    if(n%8)need((static_cast<unsigned char>(data.back())>>(n%8))==0,"packed padding");
}
#ifdef GHX_EXPLICIT_BROTLI
// Limit Brotli's additional allocations, not just its output buffer.
struct Budget { std::size_t used=0; };
struct alignas(std::max_align_t) Allocation { std::size_t size; };
constexpr std::size_t brotli_budget=64u<<20;
void* allocate(void* opaque,std::size_t n) {
    auto& budget=*static_cast<Budget*>(opaque);
    if(n>brotli_budget-budget.used || sizeof(Allocation)>brotli_budget-budget.used-n)return nullptr;
    auto* a=static_cast<Allocation*>(std::malloc(sizeof(Allocation)+n));
    if(!a)return nullptr;
    a->size=n+sizeof(Allocation);budget.used+=a->size;return a+1;
}
void release(void* opaque,void* p) {
    if(!p)return;
    auto* a=static_cast<Allocation*>(p)-1;
    static_cast<Budget*>(opaque)->used-=a->size;std::free(a);
}
#endif
std::string single(unsigned mode,V data,std::size_t size) {
    need(size>0 && size<=max_block && !data.empty() && data.size()<=size,"byte codec budget");
    std::string out(size+1,'\0');
    if(mode==1 || mode==2){
        z_stream z{};need(inflateInit2(&z,mode==1?15:-15)==Z_OK,"DEFLATE init");
        z.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));z.avail_in=static_cast<uInt>(data.size());
        z.next_out=reinterpret_cast<Bytef*>(out.data());z.avail_out=static_cast<uInt>(out.size());
        auto result=inflate(&z,Z_FINISH);auto n=z.total_out;auto left=z.avail_in;inflateEnd(&z);
        need(result==Z_STREAM_END && n==size && left==0,"DEFLATE extent");
    }else if(mode==3){
        bz_stream z{};need(BZ2_bzDecompressInit(&z,0,0)==BZ_OK,"bzip2 init");
        z.next_in=const_cast<char*>(data.data());z.avail_in=static_cast<unsigned>(data.size());
        z.next_out=out.data();z.avail_out=static_cast<unsigned>(out.size());
        auto result=BZ2_bzDecompress(&z);auto n=out.size()-z.avail_out;auto left=z.avail_in;BZ2_bzDecompressEnd(&z);
        need(result==BZ_STREAM_END && n==size && left==0,"bzip2 extent");
    }else if(mode==4){
        lzma_options_lzma options{};options.dict_size=65536;
        lzma_filter filters[]={{LZMA_FILTER_LZMA2,&options},{LZMA_VLI_UNKNOWN,nullptr}};
        std::size_t in_pos=0,out_pos=0;
        auto result=lzma_raw_buffer_decode(filters,nullptr,reinterpret_cast<const uint8_t*>(data.data()),&in_pos,data.size(),reinterpret_cast<uint8_t*>(out.data()),&out_pos,out.size());
        need(result==LZMA_OK && in_pos==data.size() && out_pos==size,"LZMA2 extent");
    }else if(mode==5){
        need(data.size()>=4 && le(data.substr(0,4))==0xfd2fb528u,"Zstandard magic");
        need(ZSTD_getFrameContentSize(data.data(),data.size())==size && ZSTD_findFrameCompressedSize(data.data(),data.size())==data.size(),"Zstandard frame extent");
        auto n=ZSTD_decompress(out.data(),size,data.data(),data.size());
        need(!ZSTD_isError(n) && n==size,"Zstandard output extent");
    }else if(mode==6){
#ifdef GHX_EXPLICIT_BROTLI
        Budget budget;
        std::unique_ptr<BrotliDecoderState,decltype(&BrotliDecoderDestroyInstance)> state(BrotliDecoderCreateInstance(allocate,release,&budget),BrotliDecoderDestroyInstance);
        need(bool(state),"Brotli init");
        auto* in=reinterpret_cast<const uint8_t*>(data.data());auto* dst=reinterpret_cast<uint8_t*>(out.data());
        auto available=data.size(),space=out.size();std::size_t total=0;
        auto result=BrotliDecoderDecompressStream(state.get(),&available,&in,&space,&dst,&total);
        need(result==BROTLI_DECODER_RESULT_SUCCESS && available==0 && total==size && out.size()-space==size,"Brotli extent");
#else
        throw std::runtime_error("explicit Brotli decoder unavailable");
#endif
    }else throw std::runtime_error("unknown byte codec");
    out.resize(size);return out;
}
std::string component(unsigned version,unsigned mode,V data,std::size_t size) {
    need(size>0 && size<=max_block && !data.empty() && data.size()<=size,"component extent");
    if(!mode){need(data.size()==size,"raw extent");return std::string(data);}
    unsigned limit=version==1?1:version==2?4:6;
    if(mode<=limit)return single(mode,data,size);
    unsigned inner=mode&15,outer=mode>>4;
    need(version>=2 && inner && outer && inner<=limit && outer<=limit && inner!=outer && data.size()>4,"layer mode");
    auto middle=le(data.substr(0,4));
    need(data.size()<middle && middle<size,"layer extent");
    return single(inner,single(outer,data.substr(4),std::size_t(middle)),size);
}
U dictionary_var(Cursor& c) {
    U n=0;
    for(unsigned j=0;j<5;++j){
        auto b=c.get(1);need(j<4 || b<=15,"dictionary integer overflow");
        n|=(b&127)<<(7*j);
        if(b<128){need(!j || b,"noncanonical dictionary integer");return n;}
    }
    throw std::runtime_error("dictionary integer overflow");
}
void append32(std::string& out,U n) {
    for(unsigned j=0;j<4;++j)out.push_back(char((n>>(8*j))&255));
}
std::string dictionary_component(unsigned version,unsigned mode,V data,std::size_t size,std::size_t k) {
    if(version<5 || !(mode&128))return component(version,mode,data,size);
    need(size<=max_block && k>=1 && k<=4096 && size>=9*k && data.size()>1 && data.size()<=size,"dictionary transform extent");
    Cursor c{data};auto variant=c.get(1);need(variant<=1,"dictionary transform");
    unsigned codec=mode&127;std::string expanded;V plain;
    if(codec){
        auto n=dictionary_var(c);auto body=c.take(data.size()-c.pos);
        need(n>0 && n<size && !body.empty() && body.size()<n,"transformed storage extent");
        expanded=component(version,codec,body,std::size_t(n));plain=expanded;
    }else plain=c.take(data.size()-c.pos);
    need(!plain.empty() && plain.size()<size,"transformed dictionary extent");
    Cursor d{plain};std::string out;out.reserve(size);std::size_t previous_start=0,previous_size=0;
    for(std::size_t j=0;j<k;++j){
        auto section=dictionary_var(d);auto shared=variant?dictionary_var(d):0;auto n=dictionary_var(d);
        need(shared<=previous_size && shared+n>0 && shared+n<=max_note,"dictionary note extent");
        need(8+shared+n<=size-out.size(),"dictionary raw budget");
        auto suffix=d.take(std::size_t(n));
        if(variant && shared<previous_size && !suffix.empty())
            need(out[previous_start+std::size_t(shared)]!=suffix[0],"noncanonical dictionary prefix");
        append32(out,4+shared+n);append32(out,section);
        // Numeric offsets remain valid even if the string reallocates.
        auto next_start=out.size();
        if(shared)out.append(out,previous_start,std::size_t(shared));
        out.append(suffix);
        previous_start=next_start;previous_size=std::size_t(shared+n);
    }
    need(d.pos==plain.size() && out.size()==size,"dictionary termination");
    return out;
}
}

std::string decode_explicit_bytes(unsigned mode, std::string_view data, std::size_t size) {
    return single(mode, data, size);
}

std::string decode_ghe6_id_page(std::string_view page, std::size_t bits) {
    need(page.size() >= 2 && bits > 0 && bits <= 65536u * 12u, "GHE6 page extent");
    auto raw = component(6, static_cast<unsigned char>(page.front()), page.substr(1), (bits + 7) / 8);
    padding(raw, bits);
    return raw;
}

struct ExplicitIdView::Impl {
    std::string owned, dictionary, cached;
    std::unique_ptr<MappedPayload> mapped;
    V wire, directory, data;
    std::vector<V> keys;
    std::size_t expected, rows=0, stride=0, pages=0, cached_page=std::numeric_limits<std::size_t>::max();
    unsigned version=0,width=0,offset_width=0;
    std::size_t header_bytes=0,dictionary_bytes=0;
    bool verified=false;
    U verified_ids=0,verified_bits=0,verified_packed_bytes=0,verified_pages=0;
    Impl(std::string bytes,std::size_t n):owned(std::move(bytes)),wire(owned),expected(n){parse();}
    Impl(const std::filesystem::path& path,U offset,std::size_t length,std::size_t n):mapped(std::make_unique<MappedPayload>(path,offset,length)),wire(mapped->bytes()),expected(n){parse();}
    std::size_t offset(std::size_t p) const {
        need(p<=pages,"page offset ordinal");
        if(version<4)return std::size_t(le(directory.substr(4*p,4)));
        if(!p)return 0;
        if(p==pages)return data.size();
        return std::size_t(extract(directory,p-1,offset_width));
    }
    std::size_t count(std::size_t p) const {return std::min(stride,rows-p*stride);}
    void parse(){
        need(expected>0 && expected<=max_block && wire.size()>=4 && wire.size()<=max_block,"explicit frame extent");
        Cursor c{wire};auto magic=c.take(4);
        need(magic.substr(0,3)=="GHE" && magic[3]>='1' && magic[3]<='6',"explicit magic");
        version=unsigned(magic[3]-'0');
        unsigned dm;U k,dr,dn,sn;
        if(version==6){
            dm=unsigned(c.get(1));auto stride_id=c.get(1);
            need(stride_id<5,"compact header stride");stride=std::size_t(256)<<(2*stride_id);
            k=dictionary_var(c);need(k>=1 && k<=4096,"compact header alphabet");
            width=std::max(1u,bits(k-1));rows=std::size_t(dictionary_var(c));
            dr=dictionary_var(c);dn=dictionary_var(c);sn=dictionary_var(c);
        }else{
            width=unsigned(c.get(1));dm=unsigned(c.get(1));k=c.get(2);
            rows=std::size_t(c.get(4));stride=std::size_t(c.get(4));dr=c.get(4);dn=c.get(4);sn=c.get(4);
        }
        need(k>=1 && k<=4096 && width==std::max(1u,bits(k-1)),"explicit alphabet");
        need(stride==256 || stride==1024 || stride==4096 || stride==16384 || (version>=2 && stride==65536),"page stride");
        need(k<=rows && rows<=expected/9 && 9*k<=dr && dr<=expected && dn>0 && dn<=dr && sn>=2 && sn<=max_block,"explicit bounds");
        pages=(rows+stride-1)/stride;
        header_bytes=c.pos;dictionary_bytes=std::size_t(dn);
        auto packed_dict=c.take(std::size_t(dn));
        offset_width=std::max(1u,bits(sn-1));
        auto dbits=(pages-1)*offset_width;
        directory=c.take(version>=4?(dbits+7)/8:4*(pages+1));data=c.take(std::size_t(sn));
        need(c.pos==wire.size(),"trailing explicit bytes");
        if(version>=4)padding(directory,dbits);
        need(offset(0)==0 && offset(pages)==sn,"directory sentinels");
        for(std::size_t p=0;p<pages;++p){auto a=offset(p),b=offset(p+1);need(a<b && b<=sn && b-a>=2 && b-a<=1+(count(p)*width+7)/8,"page extent");}
        dictionary=dictionary_component(version,dm,packed_dict,std::size_t(dr),std::size_t(k));
        Cursor d{dictionary};std::unordered_set<V> seen;
        for(U j=0;j<k;++j){auto n=d.get(4);need(n>4 && n<=max_note+4,"key extent");auto key=d.take(std::size_t(n));need(seen.insert(key).second,"duplicate key");keys.push_back(key);}
        need(d.pos==dictionary.size(),"trailing dictionary");
    }
    V page(std::size_t p){
        need(p<pages,"page ordinal");
        if(p!=cached_page){
            auto a=offset(p),b=offset(p+1);auto bytes=data.substr(a,b-a);auto n=count(p)*width;
            auto raw=component(version,static_cast<unsigned char>(bytes[0]),bytes.substr(1),(n+7)/8);
            padding(raw,n);cached=std::move(raw);cached_page=p;
        }
        return cached;
    }
    V key(V bytes,std::size_t i) const {
        auto id=extract(bytes,i,width);need(id<keys.size(),"ID range");return keys[std::size_t(id)];
    }
    void verify(V digest,const ExplicitIdView::Visitor& visitor, std::string* restored=nullptr,
                const std::function<void(V)>& validate={}){
        verified=false;cached_page=std::numeric_limits<std::size_t>::max();
        verified_ids=verified_bits=verified_packed_bytes=verified_pages=0;
        need(restored || digest.size()==32,"digest extent");
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> md(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        need(bool(md) && EVP_DigestInit_ex(md.get(),EVP_sha256(),nullptr)==1,"SHA init");
        auto hash=[&](V bytes){if(restored)restored->append(bytes);need(EVP_DigestUpdate(md.get(),bytes.data(),bytes.size())==1,"SHA update");};
        std::vector<bool> seen(keys.size(),false);std::size_t distinct=0,size=0;
        for(std::size_t p=0;p<pages;++p){auto bytes=page(p);
            verified_packed_bytes+=bytes.size();++verified_pages;
            for(std::size_t i=0;i<count(p);++i){auto id=extract(bytes,i,width);need(id<keys.size(),"ID range");
                // Count a successfully extracted positive-width ID, not a
                // header-derived note count or a dictionary occurrence count.
                ++verified_ids;verified_bits+=width;
                if(!seen[std::size_t(id)]){need(id==distinct,"first-use order");if(validate)validate(keys[std::size_t(id)].substr(4));seen[std::size_t(id)]=true;++distinct;}
                auto k=keys[std::size_t(id)];auto note=k.substr(4);need(8+note.size()<=expected-size,"record budget");size+=8+note.size();
                std::array<char,4> length{};for(unsigned j=0;j<4;++j)length[j]=char((note.size()>>(8*j))&255);
                hash(k.substr(0,4));hash(V(length.data(),length.size()));hash(note);
                if(visitor)visitor({std::uint32_t(le(k.substr(0,4))),note});
            }
        }
        need(size==expected && distinct==keys.size() && verified_ids==rows &&
             verified_bits==U(rows)*width && verified_pages==pages,"record extent");
        std::array<unsigned char,EVP_MAX_MD_SIZE> result{};unsigned len=0;
        need(EVP_DigestFinal_ex(md.get(),result.data(),&len)==1 && len==32,"SHA final");
        if(!restored){
            need(V(reinterpret_cast<const char*>(result.data()),len)==digest,"record digest");
            verified=true;
        }
    }
};
ExplicitIdView::ExplicitIdView(std::string payload,std::size_t expected):impl_(std::make_unique<Impl>(std::move(payload),expected)){}
ExplicitIdView::ExplicitIdView(const std::filesystem::path& path,U offset,std::size_t length,std::size_t expected):impl_(std::make_unique<Impl>(path,offset,length,expected)){}
ExplicitIdView::~ExplicitIdView()=default;
void ExplicitIdView::verify(V digest,const Visitor& visitor){impl_->verify(digest,visitor);}
std::string ExplicitIdView::restore_records(const std::function<void(V)>& validate) {
    need(bool(validate), "missing note validator");
    std::string result;
    result.reserve(impl_->expected);
    impl_->verify({}, {}, &result, validate);
    return result;
}
ExplicitIdView::Record ExplicitIdView::record_at(std::size_t ordinal){
    auto& v=*impl_;need(v.verified && ordinal<v.rows,"unverified or invalid ordinal");
    auto k=v.key(v.page(ordinal/v.stride),ordinal%v.stride);return {std::uint32_t(le(k.substr(0,4))),k.substr(4)};
}
std::size_t ExplicitIdView::rows() const noexcept{return impl_->rows;}
std::size_t ExplicitIdView::stride() const noexcept{return impl_->stride;}
unsigned ExplicitIdView::width() const noexcept{return impl_->width;}
ExplicitIdView::Audit ExplicitIdView::audit() const {
    const auto& v=*impl_;need(v.verified,"unverified explicit audit");U packed=0;
    for(std::size_t p=0;p<v.pages;++p)packed+=(v.count(p)*v.width+7)/8;
    need(v.verified_packed_bytes==packed&&v.verified_ids==v.rows&&v.verified_bits==U(v.rows)*v.width&&
         v.verified_pages==v.pages,"explicit measured audit");
    return {v.verified_ids,v.verified_bits,v.verified_packed_bytes,v.data.size(),v.directory.size(),v.dictionary_bytes,v.header_bytes,v.verified_pages};
}

namespace {
using S=std::string;
void put(S& s,U value,unsigned n){for(unsigned j=0;j<n;++j)s.push_back(char((value>>(8*j))&255));}
S compress_single(unsigned mode,V raw,int level=-1,int strategy=Z_DEFAULT_STRATEGY,
                  int lc=-1,int lp=-1,int pb=-1,int window=16){
    need(!raw.empty()&&raw.size()<=max_block,"explicit encode extent");
    if(mode==1||mode==2){
        z_stream z{};need(deflateInit2(&z,level<0?9:level,Z_DEFLATED,mode==1?15:-15,8,strategy)==Z_OK,"explicit deflate init");
        S out(deflateBound(&z,static_cast<uLong>(raw.size())),'\0');
        z.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(raw.data()));z.avail_in=static_cast<uInt>(raw.size());
        z.next_out=reinterpret_cast<Bytef*>(out.data());z.avail_out=static_cast<uInt>(out.size());
        auto r=deflate(&z,Z_FINISH);auto n=z.total_out;deflateEnd(&z);
        need(r==Z_STREAM_END,"explicit deflate encode");out.resize(n);return out;
    }
    if(mode==3){
        unsigned n=static_cast<unsigned>(raw.size()+raw.size()/100+601);S out(n,'\0');
        auto r=BZ2_bzBuffToBuffCompress(out.data(),&n,const_cast<char*>(raw.data()),static_cast<unsigned>(raw.size()),level<0?9:level,0,30);
        need(r==BZ_OK,"explicit bzip encode");out.resize(n);return out;
    }
    if(mode==4){
        lzma_options_lzma options{};need(!lzma_lzma_preset(&options,level<0?6:unsigned(level)),"explicit LZMA preset");options.dict_size=65536;
        if(lc>=0)options.lc=unsigned(lc);
        if(lp>=0)options.lp=unsigned(lp);
        if(pb>=0)options.pb=unsigned(pb);
        lzma_filter filters[]={{LZMA_FILTER_LZMA2,&options},{LZMA_VLI_UNKNOWN,nullptr}};
        S out(lzma_stream_buffer_bound(raw.size()),'\0');std::size_t n=0;
        auto r=lzma_raw_buffer_encode(filters,nullptr,reinterpret_cast<const uint8_t*>(raw.data()),raw.size(),
             reinterpret_cast<uint8_t*>(out.data()),&n,out.size());
        need(r==LZMA_OK,"explicit LZMA encode");out.resize(n);return out;
    }
    if(mode==5){
        S out(ZSTD_compressBound(raw.size()),'\0');auto n=ZSTD_compress(out.data(),out.size(),raw.data(),raw.size(),level<0?19:level);
        need(!ZSTD_isError(n),"explicit Zstd encode");out.resize(n);return out;
    }
#ifdef GHX_EXPLICIT_BROTLI_ENCODE
    if(mode==6){
        S out(BrotliEncoderMaxCompressedSize(raw.size()),'\0');auto n=out.size();
        need(BrotliEncoderCompress(level<0?9:level,window,BROTLI_MODE_GENERIC,raw.size(),
             reinterpret_cast<const uint8_t*>(raw.data()),&n,reinterpret_cast<uint8_t*>(out.data())),"explicit Brotli encode");
        out.resize(n);return out;
    }
#endif
    throw std::runtime_error("explicit encoder mode unavailable");
}
std::pair<unsigned,S> store_component_uncached(V raw,bool tuned){
#ifdef GHX_EXPLICIT_BROTLI_ENCODE
    constexpr unsigned limit=6;
#else
    constexpr unsigned limit=5;
#endif
    std::pair<unsigned,S> best{0,S(raw)};
    auto offer=[&](unsigned mode,S candidate){
        if(candidate.size()<best.second.size()||(candidate.size()==best.second.size()&&mode<best.first))
            best={mode,std::move(candidate)};
    };
    for(unsigned inner=1;inner<=limit;++inner){
        auto first=compress_single(inner,raw);
        if(first.size()>=raw.size())continue;
        offer(inner,first);
        if(first.size()<=5)continue;
        for(unsigned outer=1;outer<=limit;++outer)if(inner!=outer){
            S second;put(second,first.size(),4);second+=compress_single(outer,first);
            if(second.size()<first.size())offer(inner|(outer<<4),std::move(second));
        }
    }
    // Bounded parameter search over the same ordinary byte codecs. Always
    // retain the baseline on ties. The winning single stream per codec is
    // also tested with the default outer codecs; not an exhaustive cross
    // product of every possible setting. No wire or note grammar change.
    if(tuned&&raw.size()<=98304){
        auto less=[](V a,V b){return std::lexicographical_compare(a.begin(),a.end(),b.begin(),b.end(),
            [](char x,char y){return static_cast<unsigned char>(x)<static_cast<unsigned char>(y);});};
        auto improve=[&](unsigned mode,S candidate){
            if(candidate.size()<best.second.size())best={mode,std::move(candidate)};
        };
        for(unsigned inner=1;inner<=limit;++inner){
            S first=compress_single(inner,raw);
            auto trial=[&](S next){
                if(next.size()<first.size()||(next.size()==first.size()&&less(next,first)))first=std::move(next);
            };
            if(inner==1||inner==2){
                for(int strategy:{Z_FILTERED,Z_RLE,Z_HUFFMAN_ONLY,Z_FIXED})
                    trial(compress_single(inner,raw,9,strategy));
            }else if(inner==3){
                for(int level:{1,3})trial(compress_single(inner,raw,level));
            }else if(inner==4){
                for(int level:{0,9})trial(compress_single(inner,raw,level));
                trial(compress_single(inner,raw,6,Z_DEFAULT_STRATEGY,0,0,0));
                trial(compress_single(inner,raw,6,Z_DEFAULT_STRATEGY,0,0,2));
                trial(compress_single(inner,raw,6,Z_DEFAULT_STRATEGY,0,1,1));
            }else if(inner==5){
                for(int level:{1,3,9,15,22})trial(compress_single(inner,raw,level));
            }else if(inner==6){
                for(int quality:{4,6,11})trial(compress_single(inner,raw,quality));
                for(int quality:{9,11})trial(compress_single(inner,raw,quality,Z_DEFAULT_STRATEGY,-1,-1,-1,10));
            }
            if(first.size()>=raw.size())continue;
            improve(inner,first);
            if(first.size()<=5)continue;
            for(unsigned outer=1;outer<=limit;++outer)if(inner!=outer){
                S second;put(second,first.size(),4);second+=compress_single(outer,first);
                if(second.size()<first.size())improve(inner|(outer<<4),std::move(second));
            }
        }
    }
    need(component(4,best.first,best.second,raw.size())==raw,"explicit component inverse");
    return best;
}
struct Packer {
    S bytes;U acc=0;unsigned used=0;
    void append(U value,unsigned width){
        need(width>0&&width<=32&&value<(U(1)<<width),"explicit pack width");
        acc|=value<<used;used+=width;
        while(used>=8){bytes.push_back(char(acc&255));acc>>=8;used-=8;}
    }
    S finish(){if(used)bytes.push_back(char(acc));return std::move(bytes);}
};
}
struct ExplicitCompressionCache::Impl {
    struct Entry {S raw;std::pair<unsigned,S> stored;};
    using Iter=std::list<Entry>::iterator;
    std::list<Entry> lru;
    std::unordered_map<V,Iter> lookup;
    Stats stats;
    const bool tuned;
    explicit Impl(std::size_t budget,bool tune):tuned(tune){
        need(budget<=64u*1024*1024,"explicit compression cache budget");
        stats.byte_budget=budget;
    }
    std::pair<unsigned,S> compress(V raw){
        ++stats.requests;
        auto found=lookup.find(raw);
        if(found!=lookup.end()){
            ++stats.hits;
            auto at=found->second;lru.splice(lru.begin(),lru,at);
            return at->stored; // independently serialized bytes, never a reference
        }
        ++stats.misses;auto stored=store_component_uncached(raw,tuned);
        const auto cost=raw.size()+stored.second.size();
        if(stats.byte_budget&&cost<=stats.byte_budget){
            while(!lru.empty()&&(cost>stats.byte_budget-stats.retained_bytes||lru.size()>=4096)){
                auto& last=lru.back();
                stats.retained_bytes-=last.raw.size()+last.stored.second.size();
                lookup.erase(V(last.raw));lru.pop_back();++stats.evictions;
            }
            lru.push_front({S(raw),stored});
            lookup.emplace(V(lru.front().raw),lru.begin());
            stats.retained_bytes+=cost;
            stats.peak_retained_bytes=std::max(stats.peak_retained_bytes,stats.retained_bytes);
            stats.entries=lru.size();
        }
        return stored;
    }
};
ExplicitCompressionCache::ExplicitCompressionCache(std::size_t budget,bool tuned):impl_(std::make_unique<Impl>(budget,tuned)){}
ExplicitCompressionCache::~ExplicitCompressionCache()=default;
std::pair<unsigned,std::string> ExplicitCompressionCache::compress(V raw){return impl_->compress(raw);}
ExplicitCompressionCache::Stats ExplicitCompressionCache::stats() const{return impl_->stats;}
std::string encode_explicit_ids(V raw,unsigned stride,bool adaptive_dictionary,ExplicitCompressionCache* shared_cache){
    ExplicitCompressionCache local_cache(shared_cache?0:4u<<20);
    auto& compressor=shared_cache?*shared_cache:local_cache;
    need(!raw.empty()&&raw.size()<=max_block&&(stride==256||stride==1024||stride==4096||
         stride==16384||stride==65536),"explicit source options");
    Cursor c{raw};std::vector<S> keys;std::unordered_map<S,unsigned> lookup;
    std::vector<std::uint16_t> ids;
    while(c.pos<raw.size()){
        S key(c.take(4));auto n=c.get(4);need(n>0&&n<=max_note,"explicit source note");
        key.append(c.take(std::size_t(n)));auto it=lookup.find(key);
        if(it==lookup.end()){
            if(keys.size()==4096)return {};
            unsigned id=unsigned(keys.size());keys.push_back(key);it=lookup.emplace(std::move(key),id).first;
        }
        ids.push_back(static_cast<std::uint16_t>(it->second));
    }
    const unsigned width=std::max(1u,bits(keys.size()-1));
    S dictionary;for(const auto& key:keys){put(dictionary,key.size(),4);dictionary+=key;}
    auto dict=compressor.compress(dictionary);
    unsigned version=4;
    if(adaptive_dictionary){
        auto var=[](S& out,U n){while(n>=128){out.push_back(char((n&127)|128));n>>=7;}out.push_back(char(n));};
        auto less=[](V a,V b){return std::lexicographical_compare(a.begin(),a.end(),b.begin(),b.end(),
            [](char x,char y){return static_cast<unsigned char>(x)<static_cast<unsigned char>(y);});};
        auto offer=[&](unsigned mode,S bytes){
            if(bytes.size()<dict.second.size()||(bytes.size()==dict.second.size()&&version==5&&
                (mode<dict.first||(mode==dict.first&&less(bytes,dict.second))))){
                dict={mode,std::move(bytes)};version=5;
            }
        };
        for(unsigned variant=0;variant<=1;++variant){
            S plain;V previous;
            for(const auto& key:keys){
                V note=V(key).substr(4);var(plain,le(V(key).substr(0,4)));
                std::size_t shared=0;
                if(variant){
                    while(shared<previous.size()&&shared<note.size()&&previous[shared]==note[shared])++shared;
                    var(plain,shared);
                }
                var(plain,note.size()-shared);plain.append(note.substr(shared));previous=note;
            }
            if(plain.size()>=dictionary.size())continue;
            S direct(1,char(variant));direct+=plain;offer(128,std::move(direct));
            auto stored=compressor.compress(plain);
            if(stored.first){
                S body(1,char(variant));var(body,plain.size());body+=stored.second;
                offer(128|stored.first,std::move(body));
            }
        }
        need(dictionary_component(version,dict.first,dict.second,dictionary.size(),keys.size())==dictionary,
             "explicit compact dictionary inverse");
    }
    S data;std::vector<U> offsets;
    // Each page begins with a fresh bit accumulator; no run-length or
    // multiplier operation exists in this record grammar.
    // Memoized generic byte compression does not change page serialization.
    for(std::size_t start=0;start<ids.size();start+=stride){
        if(start)offsets.push_back(data.size());
        Packer p;for(std::size_t j=start;j<std::min(ids.size(),start+stride);++j)p.append(ids[j],width);
        auto packed=p.finish();auto stored=compressor.compress(packed);
        data.push_back(char(stored.first));data+=stored.second;
        if(data.size()>max_block)return {};
    }
    Packer index;const auto offset_width=std::max(1u,bits(data.size()-1));
    for(auto offset:offsets)index.append(offset,offset_width);
    S wire=version==5?"GHE5":"GHE4";put(wire,width,1);put(wire,dict.first,1);put(wire,keys.size(),2);
    put(wire,ids.size(),4);put(wire,stride,4);put(wire,dictionary.size(),4);put(wire,dict.second.size(),4);put(wire,data.size(),4);
    wire+=dict.second;wire+=index.finish();wire+=data;if(wire.size()>max_block)return {};
    S digest(32,'\0');unsigned len=0;
    need(EVP_Digest(raw.data(),raw.size(),reinterpret_cast<unsigned char*>(digest.data()),&len,EVP_sha256(),nullptr)==1&&len==32,"explicit source SHA");
    ExplicitIdView v(wire,raw.size());v.verify(digest);need(v.rows()==ids.size()&&v.audit().logical_id_bits==ids.size()*U(width),"explicit encode audit");
    return wire;
}

std::string compact_explicit_header(V parent,V raw){
    need(parent.size()>=28&&(parent.substr(0,4)=="GHE4"||parent.substr(0,4)=="GHE5"),
         "compact explicit parent magic");
    S digest(32,'\0');unsigned len=0;
    need(!raw.empty()&&raw.size()<=max_block&&EVP_Digest(raw.data(),raw.size(),
         reinterpret_cast<unsigned char*>(digest.data()),&len,EVP_sha256(),nullptr)==1&&len==32,"compact header source SHA");
    ExplicitIdView before(S(parent),raw.size());before.verify(digest);auto stats=before.audit();
    Cursor c{parent};c.take(4);auto width=c.get(1),mode=c.get(1),k=c.get(2),rows=c.get(4),stride=c.get(4);
    auto dr=c.get(4),dn=c.get(4),sn=c.get(4);
    unsigned stride_id=0;while(stride_id<5&&(U(256)<<(2*stride_id))!=stride)++stride_id;
    need(stride_id<5&&width==before.width(),"compact header stride");
    auto var=[](S& out,U n){while(n>=128){out.push_back(char((n&127)|128));n>>=7;}out.push_back(char(n));};
    S result="GHE6";put(result,mode,1);put(result,stride_id,1);
    for(U n:{k,rows,dr,dn,sn})var(result,n);
    result.append(parent.substr(c.pos));
    ExplicitIdView after(result,raw.size());after.verify(digest);auto actual=after.audit();
    need(result.size()<parent.size()&&after.rows()==before.rows()&&after.stride()==before.stride()&&
         after.width()==before.width()&&actual.logical_id_bits==stats.logical_id_bits&&
         actual.packed_id_bytes==stats.packed_id_bytes&&actual.stored_page_bytes==stats.stored_page_bytes&&
         actual.directory_bytes==stats.directory_bytes&&actual.dictionary_bytes==stats.dictionary_bytes&&
         actual.header_bytes+parent.size()==stats.header_bytes+result.size(),"compact header identity");
    return result;
}
}
