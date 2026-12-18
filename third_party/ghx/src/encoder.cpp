#include "preset_model.hpp"
#include "predictor_model.hpp"
#include "cross_model.hpp"
#include "raw_lzma.hpp"
#include "context_model.hpp"
#include "ghx/encoder.hpp"
#include "ieee.hpp"
#include <charconv>
#include <locale>
#include <sstream>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <numeric>
#include <limits>
#include <stdexcept>
#include <vector>
#include <zlib.h>
#include <bzlib.h>
#include <lzma.h>
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

namespace ghx {
namespace {
using U=std::uint64_t;
using I=std::int64_t;
using S=std::string;
using V=std::string_view;
void check(bool b,const char* msg) { if(!b) throw std::runtime_error(msg); }
void le(S& out,U n,unsigned bytes=4) {
    for(unsigned i=0;i<bytes;++i) out.push_back(char((n>>(8*i))&255));
}
U read32(V s,std::size_t p) {
    check(p<=s.size() && s.size()-p>=4,"truncated record");
    U n=0; for(unsigned i=0;i<4;++i) n|=U(static_cast<unsigned char>(s[p+i]))<<(8*i);
    return n;
}
void var(S& s,U n) {
    while(n>=128) {s.push_back(char((n&127)|128)); n>>=7;}
    s.push_back(char(n));
}
U zig(I n) { return n<0?U(-(n+1))*2+1:U(n)*2; }
void blob(S& s,V v) {var(s,v.size()); s.append(v);}
bool digit(char c) {return c>='0' && c<='9';}
struct Predictor {
    unsigned order;
    std::array<I,13> last{},gap{};
    void encode(S& out,V token) {
        bool neg=!token.empty() && token.front()=='-';
        std::size_t i=neg?1:0, first=i;
        I value=0; unsigned scale=0; bool fraction=false;
        bool valid=i<token.size();
        for(;valid && i<token.size();++i) {
            char c=token[i];
            if(c=='.' && !fraction && i>first && i+1<token.size()) {fraction=true;continue;}
            if(!digit(c) || (i==first+1 && token[first]=='0' && !fraction) ||
                value>(1000000000000000000LL-(c-'0'))/10) {valid=false;break;}
            value=value*10+c-'0';
            if(fraction && ++scale>12) valid=false;
        }
        if(!valid || (neg && value==0)) {out.push_back(13);blob(out,token);return;}
        if(neg) value=-value;
        I prediction=order==0?0:order==1?last[scale]:last[scale]+gap[scale];
        out.push_back(char(scale));var(out,zig(value-prediction));
        gap[scale]=value-last[scale];last[scale]=value;
    }
};
S filter(V raw,int cross=-1,bool extended=false) {
    std::array<S,5> cols;
    Predictor time{2},lane{1},sustain{0};
    std::array<Predictor,256> times{},sustains{};
    unsigned prior=0;
    if(cross>=0)for(unsigned j=0;j<(extended?256u:16u);++j){times[j].order=1+(cross&1);sustains[j].order=(cross>>1)&1;}
    std::size_t p=0; U count=0; I prev=0;
    while(p<raw.size()) {
        auto sec=read32(raw,p),n=read32(raw,p+4);p+=8;
        check(n>0 && n<=max_note && n<=raw.size()-p,"invalid raw record");
        V note=raw.substr(p,static_cast<std::size_t>(n));p+=static_cast<std::size_t>(n);
        if(note.front()!='[' || note.back()!=']') return {};
        note.remove_prefix(1);note.remove_suffix(1);
        auto a=note.find(','); if(a==V::npos) return {};
        auto b=note.find(',',a+1); if(b==V::npos) return {};
        auto c=note.find(',',b+1);
        var(cols[0],zig(I(sec)-prev)); prev=I(sec);
        auto lane_token=note.substr(a+1,b-a-1);
        auto tail=c==V::npos?V{}:note.substr(c);
        unsigned ctx=extended?detail::combined_context(lane_token,tail,prior,unsigned(cross)):detail::lane_context(lane_token,15);
        prior=detail::lane_context(lane_token,15);
        (cross<0?time:times[ctx]).encode(cols[1],note.substr(0,a));
        lane.encode(cols[2],lane_token);
        (cross<0?sustain:sustains[ctx]).encode(cols[3],note.substr(b+1,c==V::npos?V::npos:c-b-1));
        blob(cols[4],c==V::npos?V{}:note.substr(c)); ++count;
    }
    S result;le(result,count);
    for(auto& col:cols) le(result,col.size());
    for(auto& col:cols) result+=col;
    return result;
}
S deflate_bytes(V input,int level,int strategy=Z_DEFAULT_STRATEGY) {
    z_stream z{};
    check(deflateInit2(&z,level,Z_DEFLATED,15,9,strategy)==Z_OK,"zlib init failed");
    S out(deflateBound(&z,static_cast<uLong>(input.size())),'\0');
    z.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
    z.avail_in=static_cast<uInt>(input.size());
    z.next_out=reinterpret_cast<Bytef*>(out.data());z.avail_out=static_cast<uInt>(out.size());
    int r=deflate(&z,Z_FINISH);auto size=z.total_out;deflateEnd(&z);
    check(r==Z_STREAM_END,"zlib compression failed");out.resize(size);return out;
}
S bzip(V input,int level) {
    unsigned n=static_cast<unsigned>(input.size()+input.size()/100+601);
    S out(n,'\0');int r=BZ2_bzBuffToBuffCompress(out.data(),&n,const_cast<char*>(input.data()),
        static_cast<unsigned>(input.size()),level,0,30);
    check(r==BZ_OK,"bzip2 compression failed");out.resize(n);return out;
}
S xz(V input,std::uint32_t preset) {
    S out(lzma_stream_buffer_bound(input.size()),'\0');std::size_t n=0;
    auto r=lzma_easy_buffer_encode(preset,LZMA_CHECK_CRC64,nullptr,
        reinterpret_cast<const std::uint8_t*>(input.data()),input.size(),
        reinterpret_cast<std::uint8_t*>(out.data()),&n,out.size());
    check(r==LZMA_OK,"XZ compression failed");out.resize(n);return out;
}
S raw_lzma(V input,std::uint32_t preset,int lc=-1) {
    lzma_options_lzma opts{};check(!lzma_lzma_preset(&opts,preset),"invalid raw LZMA2 preset");
    opts.dict_size=detail::raw_dictionary(input.size());
    if(lc>=0){opts.lc=static_cast<unsigned>(lc);opts.lp=0;opts.pb=0;}
    lzma_filter filters[]={{LZMA_FILTER_LZMA2,&opts},{LZMA_VLI_UNKNOWN,nullptr}};
    S out(lzma_stream_buffer_bound(input.size()),'\0');std::size_t n=0;
    auto r=lzma_raw_buffer_encode(filters,nullptr,
        reinterpret_cast<const std::uint8_t*>(input.data()),input.size(),
        reinterpret_cast<std::uint8_t*>(out.data()),&n,out.size());
    if(r==LZMA_BUF_ERROR)return {};
    check(r==LZMA_OK,"raw LZMA2 compression failed");out.resize(n);return out;
}
S compact_lzma(V input) {
    S best;
    for(std::uint32_t p:{3u,6u,6u|LZMA_PRESET_EXTREME}){
        auto candidate=raw_lzma(input,p);
        if(!candidate.empty() && (best.empty() || candidate.size()<best.size()))best=std::move(candidate);
    }
    return best;
}
S zstd(V input,int level) {
    S out(ZSTD_compressBound(input.size()),'\0');
    auto n=ZSTD_compress(out.data(),out.size(),input.data(),input.size(),level);
    check(!ZSTD_isError(n),"Zstandard compression failed");out.resize(n);
    ZSTD_frameHeader header{};
    if(ZSTD_getFrameHeader(&header,out.data(),out.size())!=0 ||
       header.windowSize>max_block || header.frameContentSize!=input.size()) return {};
    return out;
}
S rans(V input) {
    constexpr U scale=4096,low=1u<<23;
    std::array<U,256> count{},freq{},start{};
    std::vector<unsigned> symbols;
    for(unsigned char b:input) ++count[b];
    for(unsigned b=0;b<256;++b) if(count[b]) symbols.push_back(b);
    U free=scale-symbols.size(),sum=0;
    for(auto b:symbols) {freq[b]=1+count[b]*free/input.size();sum+=freq[b];}
    auto rank=symbols;
    std::sort(rank.begin(),rank.end(),[&](unsigned a,unsigned b){
        auto x=count[a]*free%input.size(),y=count[b]*free%input.size();
        return x==y?a<b:x>y;
    });
    for(U i=0;i<scale-sum;++i) ++freq[rank[static_cast<std::size_t>(i)]];
    S out;le(out,symbols.size(),2);U cumulative=0;
    for(auto b:symbols) {start[b]=cumulative;cumulative+=freq[b];out.push_back(char(b));le(out,freq[b],2);}
    U state=low;S stream;
    for(auto it=input.rbegin();it!=input.rend();++it) {
        unsigned b=static_cast<unsigned char>(*it);U f=freq[b];
        while(state>=((low>>12)<<8)*f) {stream.push_back(char(state&255));state>>=8;}
        state=(state/f<<12)+state%f+start[b];
    }
    le(out,state);out.append(stream.rbegin(),stream.rend());return out;
}
S context(V input) {
    std::array<S,17> streams;unsigned ctx=16;
    for(unsigned char b:input) {streams[ctx].push_back(char(b));ctx=b>>4;}
    S head,body;
    for(auto& stream:streams) {
        auto packed=stream.empty()?S{}:rans(stream);
        bool use=packed.size()<stream.size() && !packed.empty();
        head.push_back(char(use));le(head,stream.size());le(head,use?packed.size():stream.size());
        body+=use?packed:stream;
    }
    return head+body;
}
S arithmetic(V data) {
    std::array<std::vector<unsigned short>,4> prob;
    std::array<std::vector<unsigned char>,4> count;
    for(unsigned i=0;i<4;++i) {
        auto n=i?65536:256;prob[i].assign(n,2048);count[i].assign(n,0);
    }
    U low=0,range=0xffffffffu,pending=1;unsigned cache=0,h=0;S out;
    auto shift=[&]() {
        U lo=low&0xffffffffu,carry=low>>32;
        if(lo<0xff000000u || carry) {
            out.push_back(char((cache+carry)&255));
            out.append(static_cast<std::size_t>(pending-1),char((255+carry)&255));
            cache=unsigned(lo>>24);pending=0;
        }
        ++pending;low=(lo<<8)&0xffffffffu;
    };
    for(unsigned char byte:data) {
        unsigned prefix=1;
        for(int pos=7;pos>=0;--pos) {
            unsigned bit=(byte>>pos)&1;
            std::array<unsigned,4> k{prefix,((h&255)<<8)|prefix,
                (((h&65535)*257)^(prefix*251))&65535,
                (((h&65535)*40503)^((h>>16)*509)^(prefix*257))&65535};
            unsigned num=0,den=0;
            for(unsigned i=0;i<4;++i) {unsigned w=1+count[i][k[i]];num+=w*prob[i][k[i]];den+=w;}
            U cut=(range>>12)*std::clamp(num/den,1u,4095u);
            if(bit) {low+=cut;range-=cut;} else range=cut;
            while(range<(1u<<24)) {range<<=8;shift();}
            int target=bit?1:4095;
            for(unsigned i=0;i<4;++i) {
                auto& q=prob[i][k[i]];int d=target-int(q);
                if(d>0) q=static_cast<unsigned short>(q+(d+31)/32);
                else if(d<0) q=static_cast<unsigned short>(q-(-d+31)/32);
                auto& n=count[i][k[i]];if(n<15) ++n;
            }
            prefix=prefix*2+bit;
        }
        h=((h<<8)|byte)&0xffffff;
    }
    for(unsigned i=0;i<5;++i) shift();
    return out;
}
S high_context(V data) {
    detail::ContextModel model;
    U low=0,range=0xffffffffu,pending=1;unsigned cache=0;S out;
    auto shift=[&]() {
        U lo=low&0xffffffffu,carry=low>>32;
        if(lo<0xff000000u || carry) {
            out.push_back(char((cache+carry)&255));
            out.append(static_cast<std::size_t>(pending-1),char((255+carry)&255));
            cache=unsigned(lo>>24);pending=0;
        }
        ++pending;low=(lo<<8)&0xffffffffu;
    };
    for(unsigned char byte:data) {
        unsigned prefix=1;
        for(int pos=7;pos>=0;--pos) {
            unsigned bit=(byte>>pos)&1;
            U cut=(range>>12)*model.predict(prefix);
            if(bit) {low+=cut;range-=cut;} else range=cut;
            while(range<(1u<<24)) {range<<=8;shift();}
            model.update(bit);
            prefix=prefix*2+bit;
        }
        model.finish(byte);
    }
    for(unsigned i=0;i<5;++i) shift();
    return out;
}
S dictionary(V data,U count) {
    std::vector<V> tails;
    std::map<V,U> counts;
    std::size_t pos=0;
    for(U i=0;i<count;++i) {
        U n=0;unsigned shift=0;
        while(true) {
            check(pos<data.size() && shift<=21,"bad suffix token");
            unsigned b=static_cast<unsigned char>(data[pos++]);n|=U(b&127)<<shift;
            if(b<128) break;
            shift+=7;
        }
        check(n<=max_note && n<=data.size()-pos,"bad suffix length");
        auto tail=data.substr(pos,static_cast<std::size_t>(n));pos+=static_cast<std::size_t>(n);
        tails.push_back(tail);++counts[tail];
    }
    check(pos==data.size(),"trailing suffix tokens");
    std::vector<V> ranked;
    for(auto& pair:counts)
        if(pair.second>1 && !pair.first.empty() && pair.first.size()<=65536) ranked.push_back(pair.first);
    std::sort(ranked.begin(),ranked.end(),[&](V a,V b) {
        auto x=a.size()*(counts.at(a)-1),y=b.size()*(counts.at(b)-1);
        return x==y?a<b:x>y;
    });
    std::vector<V> entries;std::map<V,U> ids;std::size_t budget=65536;
    for(auto tail:ranked) {
        if(entries.size()==256) break;
        if(tail.size()<=budget) {entries.push_back(tail);ids[tail]=entries.size();budget-=tail.size();}
    }
    if(entries.empty()) return {};
    S out;var(out,entries.size());
    for(auto tail:entries) blob(out,tail);
    for(auto tail:tails) {
        auto it=ids.find(tail);
        if(it==ids.end()) {var(out,0);blob(out,tail);}
        else var(out,it->second);
    }
    return out;
}
EncodedBlock choose(V data,CompressionProfile profile,bool advanced,bool allow_stored=true,bool allow_arithmetic=true) {
    EncodedBlock best{0,S(data)};
    auto offer=[&](unsigned id,S payload) {
        if(!payload.empty() && ((!allow_stored && best.codec==0) || payload.size()<best.payload.size() ||
           (payload.size()==best.payload.size() && id<best.codec))) best={id,std::move(payload)};
    };
    bool fast=profile==CompressionProfile::fast, absolute=profile==CompressionProfile::absolute || profile==CompressionProfile::v20_absolute || profile==CompressionProfile::v21_absolute || profile==CompressionProfile::v22_absolute || profile==CompressionProfile::v23_absolute || profile==CompressionProfile::v25_absolute || profile==CompressionProfile::v26_absolute || profile==CompressionProfile::v11_absolute || profile==CompressionProfile::v12_absolute || (profile==CompressionProfile::v13_absolute || profile==CompressionProfile::v14_absolute);
    offer(1,deflate_bytes(data,fast?1:9));
    if(!fast) {offer(2,bzip(data,9));offer(7,zstd(data,9));}
    if(profile==CompressionProfile::maximum || absolute) {offer(3,xz(data,6));offer(7,zstd(data,19));offer(9,rans(data));}
    if(absolute) {
        for(int strategy:{Z_FILTERED,Z_RLE,Z_HUFFMAN_ONLY}) offer(1,deflate_bytes(data,9,strategy));
        for(int level:{1,5}) offer(2,bzip(data,level));
        offer(3,xz(data,3));offer(3,xz(data,6|LZMA_PRESET_EXTREME));offer(7,zstd(data,3));
        if(advanced) offer(12,context(data));
        if(allow_arithmetic && data.size()<=65536) offer(13,arithmetic(data));
    }
    return best;
}
S mixed(V filtered,CompressionProfile profile,bool compact=true) {
    U count=read32(filtered,0);S header,body;
    if(compact) var(header,count);else le(header,count);
    std::size_t p=24;
    for(unsigned i=0;i<5;++i) {
        auto n=read32(filtered,4+4*i);
        check(n>0 && n<=filtered.size()-p,"invalid column length");
        auto raw=filtered.substr(p,static_cast<std::size_t>(n));p+=static_cast<std::size_t>(n);
        auto best=choose(raw,profile,true,true,compact);U intermediate=n;bool dict=false;
        if(i==4) {
            auto transformed=dictionary(raw,count);
            if(!transformed.empty() && transformed.size()<=max_block) {
                auto candidate=choose(transformed,profile,true,true,compact);
                S extra;var(extra,transformed.size());
                if(candidate.payload.size()+extra.size()<best.payload.size()) {
                    best=std::move(candidate);intermediate=transformed.size();dict=true;
                }
            }
        }
        header.push_back(char(best.codec|(dict?128:0)));
        if(compact) {
            var(header,n);if(dict) var(header,intermediate);var(header,best.payload.size());
        } else {
            le(header,n);le(header,intermediate);le(header,best.payload.size());
        }
        body+=best.payload;
    }
    check(p==filtered.size(),"invalid columns");return header+body;
}
struct BinaryBits {
    S& out;
    unsigned byte=0,used=0;
    void put(U value,unsigned width) {
        for(unsigned j=0;j<width;++j) {
            byte|=unsigned((value>>j)&1)<<used;
            if(++used==8) {out.push_back(char(byte));byte=used=0;}
        }
    }
    void finish(){if(used)out.push_back(char(byte));byte=used=0;}
};
unsigned bit_width(U x){unsigned n=0;while(x){++n;x>>=1;}return n;}
S patched_chunk(const std::vector<U>& values,std::size_t start,std::size_t count) {
    check(count && count<=128,"invalid residual chunk");
    std::array<unsigned,65> hist{},tail{};
    for(std::size_t j=0;j<count;++j)++hist[bit_width(values[start+j])];
    for(int w=63;w>=0;--w)tail[w]=tail[w+1]+hist[w+1];
    unsigned width=0;std::size_t best_cost=std::numeric_limits<std::size_t>::max();
    for(unsigned w=0;w<=64;++w) {
        auto n=tail[w];
        std::size_t cost=1+(count*w+7)/8+1+(n>=128)+n+
            (n==1 && count==128 && bit_width(values[start+count-1])>w);
        for(unsigned k=w;k<64;k+=7)cost+=tail[k];
        if(cost<best_cost){best_cost=cost;width=w;}
    }
    S out(1,char(width));BinaryBits bits{out};
    for(std::size_t j=0;j<count;++j)bits.put(values[start+j],width);
    bits.finish();var(out,tail[width]);std::size_t previous=0;
    for(std::size_t j=0;j<count;++j) {
        U high=width==64?0:values[start+j]>>width;
        if(high){var(out,j+1-previous);var(out,high);previous=j+1;}
    }
    check(out.size()==best_cost,"patch cost mismatch");
    return out;
}
std::vector<S> binary_candidates(const std::vector<V>& tokens,bool patched=false) {
    constexpr I limit=1000000000000000000LL;
    std::vector<I> values;
    std::vector<unsigned> scales;
    unsigned scale=0;
    for(auto token:tokens) {
        bool neg=!token.empty() && token.front()=='-';
        std::size_t p=neg?1:0,first=p;
        if(p==token.size() || token.size()>32)return {};
        I value=0;unsigned s=0;bool fraction=false;
        for(;p<token.size();++p) {
            auto ch=token[p];
            if(ch=='.' && !fraction && p>first && p+1<token.size()) {fraction=true;continue;}
            if(!digit(ch) || (p==first+1 && token[first]=='0' && !fraction) ||
               value>(limit-(ch-'0'))/10)return {};
            value=value*10+ch-'0';
            if(fraction && ++s>12)return {};
        }
        if(neg && !value)return {};
        values.push_back(neg?-value:value);scales.push_back(s);scale=std::max(scale,s);
    }
    if(values.empty())return {};
    bool minimal=true,constant=true;U factor=0;
    for(std::size_t i=0;i<values.size();++i) {
        for(unsigned j=scales[i];j<scale;++j) {
            if(values[i]>limit/10 || values[i]<-limit/10)return {};
            values[i]*=10;
        }
        auto v=values[i];unsigned s=scale;
        while(s && v%10==0){v/=10;--s;}
        minimal=minimal && s==scales[i];constant=constant && scales[i]==scales[0];
        factor=std::gcd(factor,U(values[i]<0?-values[i]:values[i]));
    }
    if(!factor)factor=1;
    for(auto& v:values)v/=I(factor);
    unsigned style=minimal?0:constant?1:2;
    S extra;
    if(style==1)extra.push_back(char(scales[0]));
    else if(style==2){BinaryBits bits{extra};for(auto s:scales)bits.put(s,4);bits.finish();}
    std::vector<S> result;
    for(unsigned order=0;order<4;++order) {
        std::vector<U> residuals;I prev=0,gap=0;
        for(auto v:values) {
            residuals.push_back(order==3?(U(v)^U(prev)):zig(v-(order==0?0:order==1?prev:prev+gap)));
            gap=v-prev;prev=v;
        }
        for(unsigned method=0;method<(patched?4u:3u);++method) {
            S out;for(auto b:{scale,style,order,method})out.push_back(char(b));
            var(out,factor);out+=extra;bool valid=true;
            for(std::size_t i=0;i<residuals.size();i+=128) {
                auto n=std::min<std::size_t>(128,residuals.size()-i);
                auto m=*std::max_element(residuals.begin()+i,residuals.begin()+i+n);
                unsigned width=bit_width(m);
                if(method==0) {
                    out.push_back(char(width));BinaryBits bits{out};
                    for(std::size_t j=0;j<n;++j)bits.put(residuals[i+j],width);
                    bits.finish();
                } else if(method==3) {
                    out+=patched_chunk(residuals,i,n);
                } else if(method==2) {
                    width=(width+7)/8;out.push_back(char(width));
                    for(unsigned b=0;b<width;++b)for(std::size_t j=0;j<n;++j)
                        out.push_back(char((residuals[i+j]>>(8*b))&255));
                } else {
                    unsigned best=0;U cost=std::numeric_limits<U>::max();
                    for(unsigned k=width>10?width-10:0;k<=std::min(63u,width);++k) {
                        if((m>>k)>127)continue;
                        U current=0;for(std::size_t j=0;j<n;++j)current+=(residuals[i+j]>>k)+1+k;
                        if(current<cost){best=k;cost=current;}
                    }
                    if(cost==std::numeric_limits<U>::max()){valid=false;break;}
                    out.push_back(char(best));BinaryBits bits{out};
                    for(std::size_t j=0;j<n;++j) {
                        U v=residuals[i+j],q=v>>best;
                        for(U k=0;k<q;++k)bits.put(0,1);
                        bits.put(1,1);bits.put(v,best);
                    }
                    bits.finish();
                }
                if(out.size()>max_block){valid=false;break;}
            }
            if(valid)result.push_back(std::move(out));
        }
    }
    return result;
}
// Apple libc++ in supported SDKs lacks floating-point from_chars.
// This is only a candidate parser; the caller checks exact token rendering
// before admitting any IEEE encoding, so parsing differences cannot change
// stored note bytes. A classic locale avoids decimal-comma dependence.
bool parse_ieee_token(V token,double& d) {
#ifdef __APPLE__
    std::istringstream input{S(token)};
    input.imbue(std::locale::classic());
    input >> std::noskipws >> d;
    return bool(input) && input.eof() && std::isfinite(d);
#else
    auto parsed=std::from_chars(token.data(),token.data()+token.size(),d,std::chars_format::general);
    return parsed.ec==std::errc{} && parsed.ptr==token.data()+token.size() && std::isfinite(d);
#endif
}
std::vector<S> ieee_candidates(const std::vector<V>& tokens,bool patched=false) {
    static_assert(sizeof(double)==8 && std::numeric_limits<double>::is_iec559,
                  "IEEE candidate encoder requires binary64 double");
    std::vector<U> values;unsigned styles=3;
    for(auto token:tokens) {
        if(token.empty() || token.size()>1100)return {};
        double d=0;
        if(!parse_ieee_token(token,d))return {};
        U word=0;std::memcpy(&word,&d,sizeof word);
        for(unsigned style=0;style<2;++style)
            if((styles&(1u<<style)) && ieee::render(word,style)!=token)styles&=~(1u<<style);
        if(!styles)return {};
        values.push_back(word);
    }
    if(values.empty())return {};
    unsigned style=(styles&1)?0:1;
    std::vector<S> result;
    for(unsigned predictor=0;predictor<4;++predictor) {
        std::vector<U> residuals;U previous=0,gap=0;
        for(auto word:values) {
            U r=predictor==0?word:predictor==1?(word^previous):
                predictor==2?word-previous:word-previous-gap;
            residuals.push_back(r);gap=word-previous;previous=word;
        }
        std::array<S,4> streams;
        for(unsigned m=0;m<4;++m) {
            streams[m].push_back(char(style));streams[m].push_back(char(predictor));streams[m].push_back(char(m));
        }
        for(std::size_t i=0;i<residuals.size();i+=128) {
            auto n=std::min<std::size_t>(128,residuals.size()-i);
            unsigned width=bit_width(*std::max_element(residuals.begin()+i,residuals.begin()+i+n));
            std::array<S,3> chunks;
            chunks[0].push_back(char(width));BinaryBits bits{chunks[0]};
            for(std::size_t j=0;j<n;++j)bits.put(residuals[i+j],width);
            bits.finish();
            unsigned bytes=(width+7)/8;chunks[1].push_back(char(bytes));
            for(unsigned b=0;b<bytes;++b)for(std::size_t j=0;j<n;++j)
                chunks[1].push_back(char((residuals[i+j]>>(8*b))&255));
            for(std::size_t j=0;j<n;++j)var(chunks[2],residuals[i+j]);
            unsigned best=0;
            for(unsigned m=0;m<3;++m) {
                streams[m]+=chunks[m];
                if(chunks[m].size()<chunks[best].size())best=m;
            }
            streams[3].push_back(char(best));streams[3]+=chunks[best];
        }
        for(auto& stream:streams)if(stream.size()<=max_block)result.push_back(std::move(stream));
        if(patched){S out;for(unsigned x:{style,predictor,4u})out.push_back(char(x));
            for(std::size_t i=0;i<residuals.size();i+=128)out+=patched_chunk(residuals,i,std::min<std::size_t>(128,residuals.size()-i));
            if(out.size()<=max_block)result.push_back(std::move(out));}
    }
    return result;
}
S entropy_plane(V plane,bool high=false,bool compact=false) {
    unsigned width=0;for(unsigned char b:plane)width=std::max(width,bit_width(b));
    if(!width)return S(1,'\0');
    S best;
    for(unsigned w:{width,8u}) {
        S raw;
        if(w==8)raw=plane;
        else {BinaryBits bits{raw};for(unsigned char b:plane)bits.put(b,w);bits.finish();}
        std::array<std::pair<unsigned,S>,7> candidates{{{0,raw},{1,deflate_bytes(raw,9)},{7,zstd(raw,9)},{9,rans(raw)},{12,raw.size()>=512?context(raw):S{}},{20,high && raw.size()>=32 && raw.size()<=4096?high_context(raw):S{}},{21,compact && raw.size()>=32?compact_lzma(raw):S{}}}};
        for(auto& item:candidates) {
            if(item.second.empty())continue;
            S entry;entry.push_back(char(w));entry.push_back(char(item.first));var(entry,item.second.size());entry+=item.second;
            if(best.empty() || entry.size()<best.size())best=std::move(entry);
        }
    }
    return best;
}
std::vector<S> entropy_candidates(const std::vector<V>& tokens,bool high=false,bool compact=false) {
    std::vector<U> values;unsigned styles=3;
    for(auto token:tokens) {
        if(token.empty() || token.size()>1100)return {};
        double d=0;
        if(!parse_ieee_token(token,d))return {};
        U word=0;std::memcpy(&word,&d,sizeof word);
        for(unsigned style=0;style<2;++style)
            if((styles&(1u<<style)) && ieee::render(word,style)!=token)styles&=~(1u<<style);
        if(!styles)return {};
        values.push_back(word);
    }
    if(values.empty())return {};
    unsigned style=(styles&1)?0:1;
    std::vector<S> result;
    for(unsigned predictor=0;predictor<6;++predictor) {
        std::vector<U> res;U last=0,gap=0,combined=0;
        for(auto v:values) {
            U r=predictor==0?v:predictor==1?v^last:
                (predictor==2 || predictor==4)?v-last:v-last-gap;
            if(predictor>=4)r=(r<<1)^(r>>63?std::numeric_limits<U>::max():0);
            res.push_back(r);combined|=r;gap=v-last;last=v;
        }
        unsigned shift=0;
        if(combined)while(!((combined>>shift)&1))++shift;
        unsigned planes=(bit_width(combined>>shift)+7)/8;
        S out;for(unsigned b:{style,predictor,shift,planes})out.push_back(char(b));
        for(unsigned p=0;p<planes;++p) {
            S plane;plane.reserve(res.size());
            for(auto r:res)plane.push_back(char((r>>(shift+8*p))&255));
            out+=entropy_plane(plane,high,compact);
        }
        if(out.size()<=max_block)result.push_back(std::move(out));
    }
    return result;
}
S encode_preset(V data,unsigned model) {
    const auto& freq=detail::preset_models()[model];
    std::array<unsigned,256> starts{};unsigned sum=0;
    for(unsigned b=0;b<256;++b){starts[b]=sum;sum+=freq[b];}
    constexpr U low=1u<<23;U state=low;S stream;
    for(auto it=data.rbegin();it!=data.rend();++it){
        auto b=static_cast<unsigned char>(*it);U f=freq[b];
        while(state>=((low>>12)<<8)*f){stream.push_back(char(state&255));state>>=8;}
        state=(state/f<<12)+state%f+starts[b];
    }
    S out(1,char(model));le(out,state);out.append(stream.rbegin(),stream.rend());return out;
}
S best_preset(V data,std::size_t upper) {
    if(data.empty() || data.size()>262144 || upper<=5)return {};
    std::array<U,256> counts{};for(unsigned char b:data)++counts[b];
    std::array<std::pair<double,unsigned>,8> scores{};
    for(unsigned m=0;m<8;++m){
        double score=0;
        for(unsigned b=0;b<256;++b)if(counts[b])
            score+=double(counts[b])*(12-std::log2(double(detail::preset_models()[m][b])));
        scores[m]={score,m};
    }
    std::sort(scores.begin(),scores.end());S best;
    for(unsigned i=0;i<2;++i){
        auto candidate=encode_preset(data,scores[i].second);
        if(candidate.size()<upper && (best.empty() || candidate.size()<best.size() ||
           (candidate.size()==best.size() && static_cast<unsigned char>(candidate[0])<static_cast<unsigned char>(best[0]))))
            best=std::move(candidate);
    }
    return best;
}
S compact_directory(V data,bool preset=false) {
    std::size_t p=0;
    auto byte=[&](){check(p<data.size(),"truncated source directory");return unsigned(static_cast<unsigned char>(data[p++]));};
    auto get=[&](){U n=0;for(unsigned i=0;i<10;++i){auto b=byte();check(i<9 || b<=1,"directory integer overflow");n|=U(b&127)<<(7*i);
        if(b<128){check(!i || b,"noncanonical directory integer");return n;}}
        throw std::runtime_error("unterminated directory integer");};
    struct Entry {unsigned mode,codec;U n,stored;};
    S result,body;var(result,get());std::array<Entry,5> entries{};
    for(auto& e:entries){
        e={byte(),byte(),get(),get()};
        check(e.mode<=3 && e.codec<=31 && e.stored>0 && e.stored<=e.n && e.n<=max_block,"invalid source directory");
    }
    for(unsigned i=0;i<5;++i){
        auto e=entries[i];check(e.stored<=data.size()-p,"truncated source stream");
        V payload=data.substr(p,static_cast<std::size_t>(e.stored));p+=static_cast<std::size_t>(e.stored);
        S replacement;
        if(preset && e.codec!=20 && e.codec!=21 && e.stored>5 && e.n<=262144){
            auto raw=decode_block(e.codec,payload,static_cast<std::size_t>(e.n));
            replacement=best_preset(raw,payload.size());
            if(!replacement.empty()){e.codec=26;payload=replacement;e.stored=payload.size();}
        }
        bool same=e.n==e.stored;
        result.push_back(char((e.mode<<5)|e.codec|(same?128:0)));
        if(i<4)var(result,e.stored);
        if(!same)var(result,e.n);
        body+=payload;
    }
    check(p==data.size(),"trailing source directory");return result+body;
}
S binary_encode(V raw,V filtered,unsigned max_mode=1,bool high=false,bool compact=false,bool patched=false) {
    auto choose_high=[&](V input,CompressionProfile profile,bool advanced){
        auto best=choose(input,profile,advanced);
        if(high && input.size()>=32 && input.size()<=16384){
            auto packed=high_context(input);
            if(packed.size()<best.payload.size())best={20,std::move(packed)};
        }
        if(compact){auto packed=compact_lzma(input);if(!packed.empty() && packed.size()<best.payload.size())best={21,std::move(packed)};}
        return best;
    };
    std::array<std::vector<V>,3> tokens;
    std::size_t pos=0;
    while(pos<raw.size()) {
        auto n=read32(raw,pos+4);pos+=8;
        V note=raw.substr(pos+1,static_cast<std::size_t>(n)-2);pos+=static_cast<std::size_t>(n);
        for(unsigned i=0;i<3;++i) {
            auto end=note.find(',');
            tokens[i].push_back(note.substr(0,end));
            if(end==V::npos)break;
            note.remove_prefix(end+1);
        }
    }
    S header,body;auto count=read32(filtered,0);var(header,count);pos=24;
    for(unsigned i=0;i<5;++i) {
        auto n=read32(filtered,4+4*i);
        auto data=filtered.substr(pos,static_cast<std::size_t>(n));pos+=static_cast<std::size_t>(n);
        auto best=choose_high(data,CompressionProfile::absolute,true);
        unsigned mode=0;U length=n;
        if(i>=1 && i<=3) {
            auto candidates=binary_candidates(tokens[i-1],patched);
            std::stable_sort(candidates.begin(),candidates.end(),[](const S& a,const S& b){return a.size()<b.size();});
            // Test the four smallest transformed streams and a byte-plane candidate.
            bool plane=false,patch_seen=false;
            for(std::size_t j=0;j<candidates.size();++j) {
                auto& candidate=candidates[j];bool is_plane=candidate[3]==2,is_patch=candidate[3]==3;
                if(j>=4 && (!is_plane || plane) && (!is_patch || patch_seen))continue;
                plane=plane||is_plane;patch_seen=patch_seen||is_patch;
                auto packed=choose_high(candidate,CompressionProfile::maximum,false);
                if(packed.payload.size()<best.payload.size()) {
                    mode=1;length=candidate.size();best=std::move(packed);
                }
            }
        }
        if(max_mode>=2 && i>=1 && i<=3) {
            auto candidates=ieee_candidates(tokens[i-1],patched);
            std::stable_sort(candidates.begin(),candidates.end(),[](const S& a,const S& b){return a.size()<b.size();});
            bool plane=false,patch_seen=false;
            for(std::size_t j=0;j<candidates.size();++j) {
                auto& candidate=candidates[j];bool is_plane=candidate[2]==1,is_patch=candidate[2]==4;
                if(j>=4 && (!is_plane || plane) && (!is_patch || patch_seen))continue;
                plane=plane||is_plane;patch_seen=patch_seen||is_patch;
                auto packed=choose_high(candidate,CompressionProfile::maximum,false);
                if(packed.payload.size()<best.payload.size()) {
                    mode=2;length=candidate.size();best=std::move(packed);
                }
            }
        }
        if(max_mode>=3 && i>=1 && i<=3) {
            for(auto& candidate:entropy_candidates(tokens[i-1],high,compact)) {
                if(candidate.size()<best.payload.size()) {
                    mode=3;length=candidate.size();best={0,std::move(candidate)};
                }
            }
        }
        header.push_back(char(mode));header.push_back(char(best.codec));
        var(header,length);var(header,best.payload.size());body+=best.payload;
    }
    return header+body;
}
bool predictor_token(V token,unsigned& scale,I& value){
    if(token.empty() || token.size()>32)return false;
    bool neg=token.front()=='-';std::size_t start=neg?1:0;
    if(start>=token.size())return false;
    value=0;scale=0;bool fraction=false;
    for(std::size_t j=start;j<token.size();++j){
        char ch=token[j];
        if(ch=='.' && !fraction && j>start && j+1<token.size()){fraction=true;continue;}
        if(!digit(ch) || (j==start+1 && token[start]=='0' && !fraction) ||
           value>(I(detail::coefficient_limit)-(ch-'0'))/10)return false;
        value=value*10+ch-'0';if(fraction && ++scale>12)return false;
    }
    if(neg && !value)return false;
    if(neg)value=-value;return true;
}
S predictor_stream(const std::vector<std::array<V,3>>& rows,unsigned field,unsigned mode){
    bool conditioned=(mode>=5 && mode<=9)||mode==11,adaptive=mode>=10;
    std::array<detail::History,208> state{};S out(1,char(mode));
    for(std::size_t start=0;start<rows.size();start+=128){
        std::array<S,5> options;std::array<bool,5> valid{{true,true,true,true,true}};
        unsigned first=adaptive?0:mode%5,last=adaptive?4:first;
        for(std::size_t i=start;i<std::min(start+128,rows.size());++i){
            auto token=rows[i][field];unsigned scale=0;I value=0;
            if(!predictor_token(token,scale,value)){
                for(unsigned o=first;o<=last;++o)if(valid[o]){options[o].push_back(13);blob(options[o],token);}
                continue;
            }
            auto& history=state[detail::context(rows[i][1],scale,conditioned)];
            for(unsigned o=first;o<=last;++o)if(valid[o]){
                U res;
                if(!detail::residual(value,history.predict(o),res)){valid[o]=false;continue;}
                options[o].push_back(char(scale));var(options[o],res);
            }
            history.push(value);
        }
        unsigned best=5;
        for(unsigned o=first;o<=last;++o)if(valid[o] && (best==5 || options[o].size()<options[best].size()))best=o;
        if(best==5)return {};
        if(adaptive){if(out.size()==max_block)return {};out.push_back(char(best));}
        if(options[best].size()>max_block-out.size())return {};
        out+=options[best];
    }
    return out;
}
S predictor_descriptor(V data,unsigned codec,V payload){
    S result(1,char(codec));var(result,data.size());var(result,payload.size());return result;
}
struct PredictorChoice {S descriptor,payload;std::size_t raw=0;};
PredictorChoice predictor_choose(V data){
    PredictorChoice best{predictor_descriptor(data,0,data),S(data),data.size()};
    auto offer=[&](unsigned codec,S payload){
        if(payload.empty() || payload.size()>data.size())return;
        auto head=predictor_descriptor(data,codec,payload);
        if(head.size()+payload.size()<best.descriptor.size()+best.payload.size())best={std::move(head),std::move(payload),data.size()};
    };
    offer(1,deflate_bytes(data,9));offer(2,bzip(data,9));offer(3,xz(data,6));return best;
}
S predictor_encode(V raw){
    std::vector<std::array<V,3>> rows;S section,tail;std::size_t p=0;I previous=0;
    while(p<raw.size()){
        auto sec=read32(raw,p),n=read32(raw,p+4);p+=8;
        check(n>0 && n<=max_note && n<=raw.size()-p,"invalid raw record");
        V note=raw.substr(p,static_cast<std::size_t>(n));p+=static_cast<std::size_t>(n);
        if(note.front()!='[' || note.back()!=']')return {};
        note.remove_prefix(1);note.remove_suffix(1);
        auto a=note.find(',');if(a==V::npos)return {};
        auto b=note.find(',',a+1);if(b==V::npos)return {};
        auto c=note.find(',',b+1);
        rows.push_back({note.substr(0,a),note.substr(a+1,b-a-1),note.substr(b+1,c==V::npos?V::npos:c-b-1)});
        var(section,zig(I(sec)-previous));previous=I(sec);
        blob(tail,c==V::npos?V{}:note.substr(c));
    }
    if(rows.empty())return {};
    std::array<PredictorChoice,5> cols;
    cols[0]=predictor_choose(section);cols[4]=predictor_choose(tail);
    for(unsigned field=0;field<3;++field){
        auto& best=cols[field+1];
        for(unsigned mode=0;mode<12;++mode){
            if(field==1 && mode>=5 && mode!=10)continue;
            auto data=predictor_stream(rows,field,mode);if(data.empty())continue;
            auto candidate=predictor_choose(data);
            if(best.payload.empty() || candidate.descriptor.size()+candidate.payload.size()<best.descriptor.size()+best.payload.size())best=std::move(candidate);
        }
        if(best.payload.empty())return {};
    }
    S head,body;var(head,rows.size());std::size_t total=0;
    for(auto& col:cols){total+=col.raw;if(total>max_block)return {};head+=col.descriptor;body+=col.payload;}
    if(head.size()+body.size()>max_block)return {};
    return head+body;
}
S cross_encode(V raw,unsigned mode,bool extended=false) {
    auto filtered=filter(raw,int(mode),extended);
    if(filtered.empty() || filtered.size()>max_block)return {};
    S header(1,char(mode)),body;
    var(header,read32(filtered,0));std::size_t pos=24;
    for(unsigned i=0;i<5;++i) {
        auto n=read32(filtered,4+4*i);
        auto candidate=choose(V(filtered).substr(pos,std::size_t(n)),CompressionProfile::absolute,true);
        pos+=std::size_t(n);
        header.push_back(char(candidate.codec));var(header,n);var(header,candidate.payload.size());
        body+=candidate.payload;
    }
    return header+body;
}
}
bool accumulate_training(TrainingHistogram& hist,V raw) {
    check(!raw.empty() && raw.size()<=max_block,"invalid training block");
    auto f=filter(raw);
    if(f.empty() || f.size()>max_block)return false;
    TrainingHistogram local{};
    std::size_t p=24;
    for(unsigned i=0;i<5;++i){
        auto n=read32(f,4+4*i);
        check(n<=f.size()-p,"invalid training column");
        for(unsigned char b:V(f).substr(p,n))++local[i][b];
        p+=n;
    }
    check(p==f.size(),"invalid training extent");
    for(unsigned i=0;i<5;++i)for(unsigned b=0;b<256;++b)
        check(local[i][b]<=std::numeric_limits<U>::max()-hist[i][b],"training count overflow");
    for(unsigned i=0;i<5;++i)for(unsigned b=0;b<256;++b)hist[i][b]+=local[i][b];
    return true;
}
void validate_model_bank(const ModelBank& models){
    for(const auto& row:models){
        unsigned sum=0;
        for(auto n:row){check(n>=1 && n<=4096,"invalid trained frequency");sum+=n;}
        check(sum==4096,"invalid trained frequency sum");
    }
}
ModelBank normalize_training(const TrainingHistogram& hist){
    ModelBank models{};
    for(unsigned i=0;i<5;++i){
        U total=0;
        for(auto n:hist[i]){check(n<=std::numeric_limits<U>::max()-total,"training total overflow");total+=n;}
        if(!total){models[i].fill(16);continue;}
        std::array<U,256> remainder{};
        std::array<unsigned,256> rank{};
        unsigned sum=0;
        // Exact quotient and remainder of n*3840/total without a 128-bit
        // integer or overflowing uint64, including on MSVC.
        for(unsigned b=0;b<256;++b){
            U n=hist[i][b],r=0,q=0;
            for(int bit=11;bit>=0;--bit){
                q*=2;
                if(r>=total-r){r-=total-r;++q;}else r+=r;
                if((3840u>>bit)&1u){
                    if(r>=total-n){r-=total-n;++q;}else r+=n;
                }
            }
            models[i][b]=1+static_cast<unsigned>(q);sum+=models[i][b];
            remainder[b]=r;rank[b]=b;
        }
        check(sum<=4096 && 4096-sum<=256,"invalid training normalization");
        std::sort(rank.begin(),rank.end(),[&](unsigned a,unsigned b){
            return remainder[a]==remainder[b]?a<b:remainder[a]>remainder[b];
        });
        for(unsigned j=0;j<4096-sum;++j)++models[i][rank[j]];
    }
    validate_model_bank(models);return models;
}
std::string encode_trained(V raw,const ModelBank& models){
    validate_model_bank(models);
    check(!raw.empty() && raw.size()<=max_block,"invalid trained block");
    auto f=filter(raw);
    if(f.empty() || f.size()>max_block)return {};
    S head,body;var(head,read32(f,0));std::size_t p=24;
    constexpr U low=1u<<23;
    for(unsigned i=0;i<5;++i){
        auto n=read32(f,4+4*i);
        check(n<=f.size()-p,"invalid training column");
        auto data=V(f).substr(p,n);p+=n;
        std::array<U,256> start{};U cumulative=0;
        for(unsigned b=0;b<256;++b){start[b]=cumulative;cumulative+=models[i][b];}
        U state=low;S stream,packed;
        for(auto it=data.rbegin();it!=data.rend();++it){
            unsigned b=static_cast<unsigned char>(*it);U freq=models[i][b];
            while(state>=((low>>12)<<8)*freq){stream.push_back(char(state&255));state>>=8;}
            state=(state/freq<<12)+state%freq+start[b];
        }
        le(packed,state);packed.append(stream.rbegin(),stream.rend());
        S best_descriptor,best_payload(data);
        best_descriptor.push_back(0);var(best_descriptor,n);
        auto offer=[&](unsigned codec,S payload){
            if(payload.empty() || payload.size()>n)return;
            S desc(1,char(codec));var(desc,n);var(desc,payload.size());
            if(desc.size()+payload.size()<best_descriptor.size()+best_payload.size()){
                best_descriptor=std::move(desc);best_payload=std::move(payload);
            }
        };
        offer(1,deflate_bytes(data,9));offer(27,std::move(packed));
        head+=best_descriptor;body+=best_payload;
    }
    check(p==f.size(),"invalid training extent");head+=body;
    if(head.size()>max_block)return {};
    try{if(decode_trained(head,raw.size(),models)!=raw)return {};}
    catch(const std::runtime_error&){return {};}
    return head;
}
EncodedBlock encode_block(V raw,CompressionProfile profile) {
    check(!raw.empty() && raw.size()<=max_block,"invalid raw block size");
    const bool higher=profile==CompressionProfile::absolute;
    if(profile==CompressionProfile::v38_absolute)profile=CompressionProfile::absolute;
    auto best=choose(raw,profile,true);
    const bool filtered_deflate=(profile==CompressionProfile::balanced || profile==CompressionProfile::maximum);
    auto offer=[&](unsigned id,S payload) {
        if(!payload.empty() && (payload.size()<best.payload.size() ||
           (payload.size()==best.payload.size() && id<best.codec))) best={id,std::move(payload)};
    };
    auto offer_compact=[&](V data) {
        if(profile!=CompressionProfile::absolute && profile!=CompressionProfile::v25_absolute && profile!=CompressionProfile::v26_absolute)return;
        try{
            auto candidate=compact_directory(data);
            if(candidate.size()<best.payload.size() && decode_block(24,candidate,raw.size())==raw)
                offer(24,std::move(candidate));
        }catch(const std::runtime_error&){} // retain earlier candidate
        if(profile==CompressionProfile::absolute){
            try{auto candidate=compact_directory(data,true);
                if(candidate.size()<best.payload.size() && decode_block(26,candidate,raw.size())==raw)offer(26,std::move(candidate));
            }catch(const std::runtime_error&){}
        }
    };
    if(filtered_deflate)offer(1,deflate_bytes(raw,9,Z_FILTERED));
    if(profile!=CompressionProfile::fast) {
        auto filtered=filter(raw);
        if(!filtered.empty() && filtered.size()<=max_block) {
            auto f=choose(filtered,profile,false,false);
            if(filtered_deflate){
                S payload;
                le(payload,filtered.size());
                payload+=deflate_bytes(filtered,9,Z_FILTERED);
                offer(4,std::move(payload));
            }
            // Short predictive columns often have few distinct literals.
            // Compare complete codec 21 payloads, including the mode and size.
            if((profile==CompressionProfile::maximum || higher) && filtered.size()<=(256u<<10)){
                for(int lc:{1,0}){
                    auto packed=raw_lzma(filtered,6u|LZMA_PRESET_EXTREME,lc);
                    if(packed.empty())continue;
                    S payload(1,'\1');
                    le(payload,filtered.size());
                    payload+=packed;
                    offer(21,std::move(payload));
                }
            }
            if(f.codec==1 || f.codec==2 || f.codec==3 || f.codec==7 || f.codec==9 || f.codec==13) {
                S prefix;le(prefix,filtered.size());prefix+=f.payload;
                offer(f.codec<=3?f.codec+3:f.codec+1,std::move(prefix));
            }
            if(profile==CompressionProfile::absolute || profile==CompressionProfile::v20_absolute || profile==CompressionProfile::v21_absolute || profile==CompressionProfile::v22_absolute || profile==CompressionProfile::v23_absolute || profile==CompressionProfile::v25_absolute || profile==CompressionProfile::v26_absolute || profile==CompressionProfile::v11_absolute || profile==CompressionProfile::v12_absolute || (profile==CompressionProfile::v13_absolute || profile==CompressionProfile::v14_absolute)) offer(15,mixed(filtered,profile));
            if(profile==CompressionProfile::absolute || profile==CompressionProfile::v20_absolute || profile==CompressionProfile::v21_absolute || profile==CompressionProfile::v22_absolute || profile==CompressionProfile::v23_absolute || profile==CompressionProfile::v25_absolute || profile==CompressionProfile::v26_absolute || profile==CompressionProfile::v12_absolute || (profile==CompressionProfile::v13_absolute || profile==CompressionProfile::v14_absolute)) {
                auto candidate=binary_encode(raw,filtered);
                offer_compact(candidate);
                if(candidate.size()<best.payload.size()) {
                    try {if(decode_block(16,candidate,raw.size())==raw) offer(16,std::move(candidate));}
                    catch(const std::runtime_error&) {} // expanded transform exceeds a wire bound
                }
            }
            if(profile==CompressionProfile::absolute || profile==CompressionProfile::v20_absolute || profile==CompressionProfile::v21_absolute || profile==CompressionProfile::v22_absolute || profile==CompressionProfile::v23_absolute || profile==CompressionProfile::v25_absolute || profile==CompressionProfile::v26_absolute || (profile==CompressionProfile::v13_absolute || profile==CompressionProfile::v14_absolute)) {
                auto candidate=binary_encode(raw,filtered,2);
                offer_compact(candidate);
                if(candidate.size()<best.payload.size()) {
                    try {if(decode_block(17,candidate,raw.size())==raw) offer(17,std::move(candidate));}
                    catch(const std::runtime_error&) {} // retain prior candidates
                }
            }
            if(profile==CompressionProfile::absolute || profile==CompressionProfile::v20_absolute || profile==CompressionProfile::v21_absolute || profile==CompressionProfile::v22_absolute || profile==CompressionProfile::v23_absolute || profile==CompressionProfile::v25_absolute || profile==CompressionProfile::v26_absolute || profile==CompressionProfile::v14_absolute) {
                auto candidate=binary_encode(raw,filtered,3);
                offer_compact(candidate);
                if(candidate.size()<best.payload.size()) {
                    try {if(decode_block(18,candidate,raw.size())==raw) offer(18,std::move(candidate));}
                    catch(const std::runtime_error&) {} // retain prior candidates
                }
            }
        }
    }
    if(profile==CompressionProfile::absolute || profile==CompressionProfile::v20_absolute || profile==CompressionProfile::v21_absolute || profile==CompressionProfile::v22_absolute || profile==CompressionProfile::v23_absolute || profile==CompressionProfile::v25_absolute || profile==CompressionProfile::v26_absolute)for(unsigned mode=0;mode<4;++mode) {
        auto candidate=cross_encode(raw,mode);
        if(!candidate.empty() && candidate.size()<best.payload.size()) {
            try {if(decode_block(19,candidate,raw.size())==raw) offer(19,std::move(candidate));}
            catch(const std::runtime_error&) {}
        }
    }
    if(profile==CompressionProfile::absolute || profile==CompressionProfile::v21_absolute || profile==CompressionProfile::v22_absolute || profile==CompressionProfile::v23_absolute || profile==CompressionProfile::v25_absolute || profile==CompressionProfile::v26_absolute) {
        auto filtered=filter(raw);
        if(!filtered.empty() && filtered.size()<=max_block){
            auto candidate=binary_encode(raw,filtered,3,true);
                offer_compact(candidate);
            if(candidate.size()<best.payload.size()){
                try {if(decode_block(20,candidate,raw.size())==raw)offer(20,std::move(candidate));}
                catch(const std::runtime_error&) {}
            }
        }
    }
    if(profile==CompressionProfile::absolute || profile==CompressionProfile::v22_absolute || profile==CompressionProfile::v23_absolute || profile==CompressionProfile::v25_absolute || profile==CompressionProfile::v26_absolute) {
        auto packed=compact_lzma(raw);
        if(!packed.empty())offer(21,S(1,'\0')+packed);
        auto filtered=filter(raw);
        if(!filtered.empty() && filtered.size()<=max_block){
            packed=compact_lzma(filtered);
            if(!packed.empty()){S payload(1,'\1');le(payload,filtered.size());payload+=packed;offer(21,std::move(payload));}
            auto candidate=binary_encode(raw,filtered,3,true,true);
                offer_compact(candidate);
            if(candidate.size()<best.payload.size()){
                try {if(decode_block(22,candidate,raw.size())==raw)offer(22,std::move(candidate));}
                catch(const std::runtime_error&) {}
            }
        }
    }
    if(profile==CompressionProfile::absolute || profile==CompressionProfile::v23_absolute || profile==CompressionProfile::v25_absolute || profile==CompressionProfile::v26_absolute) {
        auto filtered=filter(raw);
        if(!filtered.empty() && filtered.size()<=max_block){
            auto candidate=binary_encode(raw,filtered,3,true,true,true);
                offer_compact(candidate);
            if(candidate.size()<best.payload.size()){
                try {if(decode_block(23,candidate,raw.size())==raw)offer(23,std::move(candidate));}
                catch(const std::runtime_error&) {}
            }
        }
    }
    if(profile==CompressionProfile::absolute || profile==CompressionProfile::v26_absolute)for(unsigned mode=0;mode<16;++mode){
        auto candidate=cross_encode(raw,mode,true);
        if(!candidate.empty() && candidate.size()<best.payload.size()){
            try{if(decode_block(25,candidate,raw.size())==raw)offer(25,std::move(candidate));}
            catch(const std::runtime_error&){}
        }
    }
    if(higher){
        try{auto candidate=predictor_encode(raw);
            if(!candidate.empty() && candidate.size()<best.payload.size() && decode_block(30,candidate,raw.size())==raw)offer(30,std::move(candidate));
        }catch(const std::runtime_error&){}
    }
    check(decode_block(best.codec,best.payload,raw.size())==raw,"native encoder roundtrip mismatch");
    return best;
}
std::string encode_block_as(unsigned codec,V raw) {
    check(!raw.empty() && raw.size()<=max_block,"invalid raw block size");
    auto standard=[&](unsigned id,V input)->S {
        switch(id) {
            case 0:return S(input);
            case 1:return deflate_bytes(input,9);
            case 2:return bzip(input,9);
            case 3:return xz(input,6);
            case 7:return zstd(input,9);
            case 9:return rans(input);
            case 12:return context(input);
            case 13:return arithmetic(input);
            default:throw std::runtime_error("unsupported byte encoder");
        }
    };
    S result;
    if(codec==21)result=S(1,'\0')+compact_lzma(raw);
    else if(codec==19) result=cross_encode(raw,1);
    else if(codec==25) result=cross_encode(raw,13,true);
    else if(codec==30) result=predictor_encode(raw);
    else if(codec==11 || codec==15 || codec==16 || codec==17 || codec==18 || codec==20 || codec==22 || codec==23 || codec==24 || codec==26 || (codec>=4 && codec<=6) || codec==8 || codec==10 || codec==14) {
        auto filtered=filter(raw);
        check(!filtered.empty() && filtered.size()<=max_block,"unavailable column transform");
        if(codec==26)result=compact_directory(binary_encode(raw,filtered,3,true,true,true),true);
        else if(codec==24)result=compact_directory(binary_encode(raw,filtered,3,true,true,true));
        else if(codec==23)result=binary_encode(raw,filtered,3,true,true,true);
        else if(codec==22)result=binary_encode(raw,filtered,3,true,true);
        else if(codec==20) result=binary_encode(raw,filtered,3,true);
        else if(codec>=16 && codec<=18) result=binary_encode(raw,filtered,codec-15);
        else if(codec==11 || codec==15) result=mixed(filtered,CompressionProfile::absolute,codec==15);
        else {
            auto payload=standard(codec<=6?codec-3:codec-1,filtered);
            check(!payload.empty(),"codec could not encode filtered input");
            le(result,filtered.size());result+=payload;
        }
    } else result=standard(codec,raw);
    check(!result.empty() && result.size()<=max_block &&
          decode_block(codec,result,raw.size())==raw,"forced codec roundtrip or size mismatch");
    return result;
}

}
