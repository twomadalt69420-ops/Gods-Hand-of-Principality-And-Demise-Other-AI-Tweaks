#include "ghx/explicit_id_research.hpp"
#include "ghx/mapped_payload_research.hpp"
#include "ghx/codec.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <unordered_set>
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
}

struct ExplicitIdView::Impl {
    std::string owned, dictionary, cached;
    std::unique_ptr<MappedPayload> mapped;
    V wire, directory, data;
    std::vector<V> keys;
    std::size_t expected, rows=0, stride=0, pages=0, cached_page=std::numeric_limits<std::size_t>::max();
    unsigned version=0,width=0,offset_width=0;
    bool verified=false;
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
        need(expected>0 && expected<=max_block && wire.size()>=28 && wire.size()<=max_block,"explicit frame extent");
        Cursor c{wire};auto magic=c.take(4);
        need(magic.substr(0,3)=="GHE" && magic[3]>='1' && magic[3]<='4',"explicit magic");
        version=unsigned(magic[3]-'0');width=unsigned(c.get(1));auto dm=unsigned(c.get(1));auto k=c.get(2);
        rows=std::size_t(c.get(4));stride=std::size_t(c.get(4));auto dr=c.get(4),dn=c.get(4),sn=c.get(4);
        need(k>=1 && k<=4096 && width==std::max(1u,bits(k-1)),"explicit alphabet");
        need(stride==256 || stride==1024 || stride==4096 || stride==16384 || (version>=2 && stride==65536),"page stride");
        need(k<=rows && rows<=expected/9 && 9*k<=dr && dr<=expected && dn>0 && dn<=dr && sn>=2 && sn<=max_block,"explicit bounds");
        pages=(rows+stride-1)/stride;
        auto packed_dict=c.take(std::size_t(dn));
        offset_width=std::max(1u,bits(sn-1));
        auto dbits=(pages-1)*offset_width;
        directory=c.take(version==4?(dbits+7)/8:4*(pages+1));data=c.take(std::size_t(sn));
        need(c.pos==wire.size(),"trailing explicit bytes");
        if(version==4)padding(directory,dbits);
        need(offset(0)==0 && offset(pages)==sn,"directory sentinels");
        for(std::size_t p=0;p<pages;++p){auto a=offset(p),b=offset(p+1);need(a<b && b<=sn && b-a>=2 && b-a<=1+(count(p)*width+7)/8,"page extent");}
        dictionary=component(version,dm,packed_dict,std::size_t(dr));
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
    void verify(V digest,const ExplicitIdView::Visitor& visitor){
        verified=false;cached_page=std::numeric_limits<std::size_t>::max();
        need(digest.size()==32,"digest extent");
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> md(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        need(bool(md) && EVP_DigestInit_ex(md.get(),EVP_sha256(),nullptr)==1,"SHA init");
        auto hash=[&](V bytes){need(EVP_DigestUpdate(md.get(),bytes.data(),bytes.size())==1,"SHA update");};
        std::vector<bool> seen(keys.size(),false);std::size_t distinct=0,size=0;
        for(std::size_t p=0;p<pages;++p){auto bytes=page(p);
            for(std::size_t i=0;i<count(p);++i){auto id=extract(bytes,i,width);need(id<keys.size(),"ID range");
                if(!seen[std::size_t(id)]){need(id==distinct,"first-use order");seen[std::size_t(id)]=true;++distinct;}
                auto k=keys[std::size_t(id)];auto note=k.substr(4);need(8+note.size()<=expected-size,"record budget");size+=8+note.size();
                std::array<char,4> length{};for(unsigned j=0;j<4;++j)length[j]=char((note.size()>>(8*j))&255);
                hash(k.substr(0,4));hash(V(length.data(),length.size()));hash(note);
                if(visitor)visitor({std::uint32_t(le(k.substr(0,4))),note});
            }
        }
        need(size==expected && distinct==keys.size(),"record extent");
        std::array<unsigned char,EVP_MAX_MD_SIZE> result{};unsigned len=0;
        need(EVP_DigestFinal_ex(md.get(),result.data(),&len)==1 && len==32,"SHA final");
        need(V(reinterpret_cast<const char*>(result.data()),len)==digest,"record digest");verified=true;
    }
};
ExplicitIdView::ExplicitIdView(std::string payload,std::size_t expected):impl_(std::make_unique<Impl>(std::move(payload),expected)){}
ExplicitIdView::ExplicitIdView(const std::filesystem::path& path,U offset,std::size_t length,std::size_t expected):impl_(std::make_unique<Impl>(path,offset,length,expected)){}
ExplicitIdView::~ExplicitIdView()=default;
void ExplicitIdView::verify(V digest,const Visitor& visitor){impl_->verify(digest,visitor);}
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
    return {v.rows,U(v.rows)*v.width,packed,v.data.size(),v.directory.size(),le(v.wire.substr(20,4)),28};
}
}
