#include "ghx/compact_entropy_index_research.hpp"
#include "ghx/binary_entropy_research.hpp"
#include "ghx/codec.hpp"
#include <array>
#include <bit>
#include <stdexcept>
#include <vector>

namespace ghx::research {
namespace {
using U=std::uint64_t;
using S=std::string;
using V=std::string_view;
constexpr U L=U(1)<<23;
void need(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
void put(S& s,U n,unsigned width){for(unsigned i=0;i<width;++i)s.push_back(char((n>>(8*i))&255));}
struct Cursor {
    V data;std::size_t pos=0;
    V take(std::size_t n){need(n<=data.size()-pos,"short compact extent");auto v=data.substr(pos,n);pos+=n;return v;}
    U le(unsigned n){U v=0;auto bytes=take(n);for(unsigned i=0;i<n;++i)v|=U(static_cast<unsigned char>(bytes[i]))<<(8*i);return v;}
};
bool valid_stride(unsigned s){return s==256||s==1024||s==4096;}
struct Point {U state;std::size_t pos;unsigned prev;};
struct Body {
    unsigned p,ctx;U rows;std::array<U,2> f;std::array<V,2> keys;V stream;
    Point initial() const {Cursor c{stream};auto x=c.le(4);need(L<=x&&x<L*256,"invalid initial state");return {x,4,0};}
    unsigned offset_bits() const {return std::bit_width(stream.size()-4);}
    unsigned width() const {return 31+offset_bits()+ctx;}
    void step(Point& q) const {
        const U scale=U(1)<<p,slot=q.state&(scale-1),zero=f[ctx?q.prev:0];
        const unsigned bit=slot>=zero?1:0;
        const U freq=bit?scale-zero:zero,start=bit?zero:0;
        q.state=freq*(q.state>>p)+slot-start;
        while(q.state<L){need(q.pos<stream.size(),"truncated entropy stream");q.state=(q.state<<8)|static_cast<unsigned char>(stream[q.pos++]);}
        q.prev=bit;
    }
};
Body parse(V body,std::size_t expected){
    Cursor c{body};Body b{};
    b.p=unsigned(c.le(1));b.ctx=unsigned(c.le(1));b.rows=c.le(4);b.f={c.le(2),c.le(2)};
    need((b.p==12||b.p==16)&&b.ctx<=1&&b.rows>=2&&b.rows<=expected/9,"invalid compact model");
    const U scale=U(1)<<b.p;
    need(b.f[0]>0&&b.f[0]<scale&&b.f[1]>0&&b.f[1]<scale&&(b.ctx||b.f[0]==b.f[1]),"invalid compact frequencies");
    for(auto& k:b.keys){auto n=c.le(4);need(n>4&&n<=max_note+4,"invalid compact key");k=c.take(std::size_t(n));}
    need(b.keys[0]!=b.keys[1],"duplicate compact key");
    b.stream=body.substr(c.pos);need(b.stream.size()>=4,"short compact stream");(void)b.initial();return b;
}
S unwrapped(V payload){
    need(payload.size()>5&&payload.size()<=max_block,"binary extent");
    Cursor c{payload};auto codec=unsigned(c.le(1));auto n=std::size_t(c.le(4));
    need(n>0&&n<=max_block&&(codec==0||codec==1||codec==2||codec==21),"binary outer extent");
    auto data=payload.substr(c.pos);
    if(codec==21){S framed(1,'\0');framed.append(data);return decode_block(21,framed,n);}
    return decode_block(codec,data,n);
}
S wrap(V body){S wire(1,'\0');put(wire,body.size(),4);wire.append(body);return wire;}
U packed_point(const Body& b,const Point& q){
    need(q.state>=L&&q.state<L*256&&q.pos>=4&&q.pos<=b.stream.size(),"invalid checkpoint state");
    return q.state|(U(q.pos-4)<<31)|(U(b.ctx?q.prev:0)<<(31+b.offset_bits()));
}
Point extract(const Body& b,V index,std::size_t j){
    const U bit=U(j)*b.width();const auto byte=std::size_t(bit/8);const auto shift=unsigned(bit%8);
    const auto n=(shift+b.width()+7)/8;
    need(n<=8&&byte<=index.size()&&n<=index.size()-byte,"checkpoint extent");
    Cursor c{index.substr(byte,n)};
    const U value=(c.le(n)>>shift)&((U(1)<<b.width())-1);
    const U mask=(U(1)<<b.offset_bits())-1;
    Point q{value&((U(1)<<31)-1),std::size_t(4+((value>>31)&mask)),unsigned(value>>(31+b.offset_bits()))};
    need(q.state>=L&&q.state<L*256&&q.pos<=b.stream.size()&&q.prev<=1,"invalid checkpoint fields");
    return q;
}
}
struct CompactEntropyView::Impl {
    S wire;Body body;V index;unsigned stride;
    Impl(V input,std::size_t expected):wire(input){
        need(expected>0&&expected<=max_block&&wire.size()>8&&wire.size()<=max_block,"compact frame extent");
        Cursor c{wire};stride=unsigned(c.le(4));auto n=c.le(4);
        need(valid_stride(stride)&&n>0&&n<=wire.size()-8,"compact header");
        auto data=c.take(std::size_t(n));body=parse(data,expected);index=V(wire).substr(c.pos);
        const U count=(body.rows-1)/stride,bits=count*body.width();
        need(index.size()==(bits+7)/8,"compact table extent");
        if(bits%8)need((static_cast<unsigned char>(index.back())>>(bits%8))==0,"compact padding");
        // Validate exact record extent, first-use order and canonical frequencies.
        (void)decode_binary_entropy(wrap(data),expected);
        auto q=body.initial();
        for(U i=0;i<body.rows;++i){
            if(i&&i%stride==0){
                const auto saved=extract(body,index,std::size_t(i/stride-1));
                need(saved.state==q.state&&saved.pos==q.pos&&saved.prev==(body.ctx?q.prev:0),"compact checkpoint mismatch");
            }
            body.step(q);
        }
        need(q.state==L&&q.pos==body.stream.size(),"compact termination");
    }
};
CompactEntropyView::CompactEntropyView(V wire,std::size_t expected):p(std::make_unique<Impl>(wire,expected)){}
CompactEntropyView::~CompactEntropyView()=default;
std::size_t CompactEntropyView::notes() const{return std::size_t(p->body.rows);}
unsigned CompactEntropyView::stride() const{return p->stride;}
std::pair<std::uint32_t,S> CompactEntropyView::record_at(std::size_t i) const{
    if(i>=notes())throw std::out_of_range("note ordinal");
    const auto page=i/p->stride,local=i%p->stride;
    auto q=page?extract(p->body,p->index,page-1):p->body.initial();
    for(std::size_t j=0;j<=local;++j)p->body.step(q);
    Cursor key{p->body.keys[q.prev]};auto section=std::uint32_t(key.le(4));
    return {section,S(key.data.substr(key.pos))};
}
S compact_entropy_index(V binary_payload,std::size_t expected,unsigned stride){
    need(valid_stride(stride),"invalid stride");
    (void)decode_binary_entropy(binary_payload,expected);
    S data=unwrapped(binary_payload);auto b=parse(data,expected);
    S wire;put(wire,stride,4);put(wire,data.size(),4);wire+=data;
    auto q=b.initial();U acc=0;unsigned used=0;
    for(U i=0;i<b.rows;++i){
        if(i&&i%stride==0){
            acc|=packed_point(b,q)<<used;used+=b.width();
            while(used>=8){wire.push_back(char(acc&255));acc>>=8;used-=8;}
        }
        b.step(q);
    }
    if(used)wire.push_back(char(acc));
    need(wire.size()<=max_block,"compact payload budget");
    CompactEntropyView checked(wire,expected);return wire;
}
}
