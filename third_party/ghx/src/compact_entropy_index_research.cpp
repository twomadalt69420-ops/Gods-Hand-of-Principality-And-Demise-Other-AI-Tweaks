#include "ghx/compact_entropy_index_research.hpp"
#include "ghx/codec.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>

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
// One complete sequential verification, without retaining decoded records or
// an ID array. The callback sees the exact decoder state before each symbol.
template<class Before>
void verify_body(const Body& b,std::size_t expected,Before before){
    need(expected>0&&expected<=max_block,"compact expected extent");
    std::array<std::array<U,2>,2> counts{};
    auto q=b.initial();std::size_t produced=0;bool used_one=false;
    for(U i=0;i<b.rows;++i){
        before(i,q);
        const auto model=b.ctx?q.prev:0;
        b.step(q);
        need(i!=0||q.prev==0,"invalid first compact key");
        ++counts[model][q.prev];used_one|=q.prev!=0;
        const auto extent=4+b.keys[q.prev].size(); // section + length + note
        need(extent<=expected-produced,"compact output budget");
        produced+=extent;
    }
    const U scale=U(1)<<b.p;
    auto frequency=[&](const std::array<U,2>& row){
        const U n=row[0]+row[1];
        return n?std::max<U>(1,std::min<U>(scale-1,(row[0]*scale+n/2)/n)):scale/2;
    };
    const U f0=frequency(counts[0]),f1=b.ctx?frequency(counts[1]):f0;
    need(q.state==L&&q.pos==b.stream.size()&&produced==expected&&used_one&&
         b.f[0]==f0&&b.f[1]==f1,"compact termination or model mismatch");
}
S checked_wire(V input,std::size_t expected){
    need(expected>0&&expected<=max_block&&input.size()>8&&input.size()<=max_block,"compact frame extent");
    return S(input);
}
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
    Impl(V input,std::size_t expected):wire(checked_wire(input,expected)){
        Cursor c{wire};stride=unsigned(c.le(4));auto n=c.le(4);
        need(valid_stride(stride)&&n>0&&n<=wire.size()-8,"compact header");
        auto data=c.take(std::size_t(n));body=parse(data,expected);index=V(wire).substr(c.pos);
        const U count=(body.rows-1)/stride,bits=count*body.width();
        need(index.size()==(bits+7)/8,"compact table extent");
        if(bits%8)need((static_cast<unsigned char>(index.back())>>(bits%8))==0,"compact padding");
        verify_body(body,expected,[&](U i,const Point& q){
            if(i&&i%stride==0){
                const auto saved=extract(body,index,std::size_t(i/stride-1));
                need(saved.state==q.state&&saved.pos==q.pos&&saved.prev==(body.ctx?q.prev:0),"compact checkpoint mismatch");
            }
        });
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
    need(valid_stride(stride)&&expected>0&&expected<=max_block,"invalid stride or expected extent");
    S data=unwrapped(binary_payload);auto b=parse(data,expected);
    const U bits=((b.rows-1)/stride)*b.width();
    need(data.size()+8+(bits+7)/8<=max_block,"compact payload budget");
    S wire;wire.reserve(data.size()+8+std::size_t((bits+7)/8));
    put(wire,stride,4);put(wire,data.size(),4);wire+=data;
    U acc=0;unsigned used=0;
    verify_body(b,expected,[&](U i,const Point& q){
        if(i&&i%stride==0){
            acc|=packed_point(b,q)<<used;used+=b.width();
            while(used>=8){wire.push_back(char(acc&255));acc>>=8;used-=8;}
        }
    });
    if(used)wire.push_back(char(acc));
    need(wire.size()<=max_block,"compact payload budget");
    CompactEntropyView checked(wire,expected);return wire;
}
}
