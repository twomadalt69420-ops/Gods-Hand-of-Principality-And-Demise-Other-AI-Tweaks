#include "ghx/compact_entropy_index_research.hpp"
#include "ghx/indexed_multisymbol_entropy_research.hpp"
#include "ghx/codec.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <stdexcept>
#include <vector>
#include <limits>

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
using I=std::int64_t;
struct Column {
    unsigned mode=0,width=0,k=0; I intercept=0,slope=0;
    std::array<U,256> table{}; U count=0,limit=0; V data;
    Column()=default;
    Column(Cursor& c,U count_,U limit_):count(count_),limit(limit_){
        need(count>0,"empty adaptive column");
        mode=unsigned(c.le(1));width=unsigned(c.le(1));
        need(mode<=3&&width<=32,"invalid adaptive column mode");
        if(mode==1){intercept=I(c.le(4));need(U(intercept)<=limit,"adaptive minimum extent");}
        else if(mode==2){
            intercept=std::bit_cast<I>(c.le(8));
            slope=std::bit_cast<std::int32_t>(std::uint32_t(c.le(4)));
        }else if(mode==3){
            k=unsigned(c.le(2));need(k>0&&k<=256&&k<=count,"adaptive dictionary extent");
            for(unsigned i=0;i<k;++i){
                table[i]=c.le(4);need(table[i]<=limit&&(!i||table[i]>table[i-1]),"adaptive dictionary order");
            }
            need(width==std::bit_width(k-1),"adaptive dictionary width");
        }
        const U bits=count*width;data=c.take(std::size_t((bits+7)/8));
        if(bits%8)need((static_cast<unsigned char>(data.back())>>(bits%8))==0,"adaptive padding");
    }
    U at(U i) const {
        need(i<count,"adaptive column ordinal");U v=0;
        if(width){
            const U bit=i*width,byte=bit/8,shift=bit%8,n=(shift+width+7)/8;
            need(byte<=data.size()&&n<=data.size()-byte,"adaptive column extent");
            Cursor c{data.substr(std::size_t(byte),std::size_t(n))};
            v=(c.le(unsigned(n))>>shift)&((U(1)<<width)-1);
        }
        if(mode==3){need(v<k,"adaptive dictionary ID");v=table[std::size_t(v)];}
        else{
            // Checkpoint count <= max_block/9/256; slope is int32.
            const I delta=I(i)*slope+I(v);
            need((delta>=0&&intercept<=std::numeric_limits<I>::max()-delta)||
                 (delta<0&&intercept>=std::numeric_limits<I>::min()-delta),"adaptive arithmetic overflow");
            const I value=intercept+delta;
            need(value>=0,"adaptive negative value");v=U(value);
        }
        need(v<=limit,"adaptive column value extent");return v;
    }
};
S pack_column(unsigned mode,V meta,const std::vector<U>& values){
    unsigned width=std::bit_width(*std::max_element(values.begin(),values.end()));
    need(width<=32,"adaptive width");
    S out;put(out,mode,1);put(out,width,1);out.append(meta);
    U acc=0;unsigned used=0;
    for(U v:values){acc|=v<<used;used+=width;
        while(used>=8){out.push_back(char(acc&255));acc>>=8;used-=8;}}
    if(used)out.push_back(char(acc));return out;
}
S encode_column(const std::vector<U>& values,U limit){
    need(!values.empty(),"empty checkpoint column");
    for(U v:values)need(v<=limit,"checkpoint column extent");
    S best=pack_column(0,{},values);
    auto offer=[&](S next){
        if(next.size()<best.size()||(next.size()==best.size()&&
           std::lexicographical_compare(next.begin(),next.end(),best.begin(),best.end(),
             [](char a,char b){return static_cast<unsigned char>(a)<static_cast<unsigned char>(b);})))best=std::move(next);
    };
    const U lo=*std::min_element(values.begin(),values.end());
    std::vector<U> residual;residual.reserve(values.size());
    for(U v:values)residual.push_back(v-lo);
    S meta;put(meta,lo,4);offer(pack_column(1,meta,residual));
    if(values.size()>1){
        const I difference=I(values.back())-I(values.front()),denom=I(values.size()-1);
        const I slope=difference/denom-(difference<0&&difference%denom!=0);
        std::vector<I> predicted;predicted.reserve(values.size());
        for(std::size_t i=0;i<values.size();++i)predicted.push_back(I(values[i])-I(i)*slope);
        const I intercept=*std::min_element(predicted.begin(),predicted.end()),hi=*std::max_element(predicted.begin(),predicted.end());
        if(U(hi-intercept)<(U(1)<<32)){
            residual.clear();for(I v:predicted)residual.push_back(U(v-intercept));
            meta.clear();put(meta,U(intercept),8);put(meta,U(slope),4);offer(pack_column(2,meta,residual));
        }
    }
    auto table=values;std::sort(table.begin(),table.end());table.erase(std::unique(table.begin(),table.end()),table.end());
    if(table.size()<=256){
        meta.clear();put(meta,table.size(),2);for(U v:table)put(meta,v,4);
        residual.clear();for(U v:values)residual.push_back(U(std::lower_bound(table.begin(),table.end(),v)-table.begin()));
        offer(pack_column(3,meta,residual));
    }
    return best;
}
}
// Share the tag-44 column encoder with the tag-45 constructor.
std::string encode_adaptive_checkpoint_column(const std::vector<std::uint64_t>& values,std::uint64_t limit){
    return encode_column(values,limit);
}
struct CompactEntropyView::Impl {
    S wire;Body body;V index;unsigned stride;bool adaptive;
    std::array<Column,3> columns;
    Point point(std::size_t i) const {
        if(!adaptive)return extract(body,index,i);
        Point q{columns[0].at(i),std::size_t(4+columns[1].at(i)),body.ctx?unsigned(columns[2].at(i)):0};
        need(q.state>=L&&q.state<L*256,"adaptive checkpoint state");return q;
    }
    Impl(V input,std::size_t expected,bool adaptive_,bool authenticated):wire(checked_wire(input,expected)),adaptive(adaptive_){
        Cursor c{wire};stride=unsigned(c.le(4));auto n=c.le(4);
        need(valid_stride(stride)&&n>0&&n<=wire.size()-8,"compact header");
        auto data=c.take(std::size_t(n));body=parse(data,expected);index=V(wire).substr(c.pos);
        const U count=(body.rows-1)/stride,bits=count*body.width();
        if(adaptive){
            Cursor in{index};
            if(count){
                columns[0]=Column(in,count,L*256-1);
                columns[1]=Column(in,count,body.stream.size()-4);
                if(body.ctx)columns[2]=Column(in,count,1);
            }
            need(in.pos==index.size(),"trailing adaptive metadata");
        }else{
            need(index.size()==(bits+7)/8,"compact table extent");
            if(bits%8)need((static_cast<unsigned char>(index.back())>>(bits%8))==0,"compact padding");
        }
        if(!authenticated)verify_body(body,expected,[&](U i,const Point& q){
            if(i&&i%stride==0){
                const auto saved=point(std::size_t(i/stride-1));
                need(saved.state==q.state&&saved.pos==q.pos&&saved.prev==(body.ctx?q.prev:0),"compact checkpoint mismatch");
            }
        });
    }
};
CompactEntropyView::CompactEntropyView(V wire,std::size_t expected,bool adaptive):CompactEntropyView(wire,expected,adaptive,false){}
CompactEntropyView::CompactEntropyView(V wire,std::size_t expected,bool adaptive,bool authenticated):p(std::make_unique<Impl>(wire,expected,adaptive,authenticated)){}
CompactEntropyView::~CompactEntropyView()=default;
std::size_t CompactEntropyView::notes() const{return std::size_t(p->body.rows);}
unsigned CompactEntropyView::stride() const{return p->stride;}
void CompactEntropyView::visit_records(const std::function<void(std::uint32_t,V)>& visitor) const{
    auto q=p->body.initial();
    for(U i=0;i<p->body.rows;++i){p->body.step(q);Cursor key{p->body.keys[q.prev]};
        auto section=std::uint32_t(key.le(4));visitor(section,key.data.substr(key.pos));}
}
std::pair<std::uint32_t,S> CompactEntropyView::record_at(std::size_t i) const{
    if(i>=notes())throw std::out_of_range("note ordinal");
    const auto page=i/p->stride,local=i%p->stride;
    auto q=page?p->point(page-1):p->body.initial();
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
std::vector<std::pair<S,S>> binary_checkpoint_batch(V payload,std::size_t expected,const std::vector<unsigned>& strides){
    need(!strides.empty()&&strides.size()<=3&&expected>0&&expected<=max_block,"binary checkpoint batch extent");
    for(std::size_t j=0;j<strides.size();++j)
        need(valid_stride(strides[j])&&(!j||strides[j]>strides[j-1]),"binary checkpoint batch strides");
    S data=unwrapped(payload);auto b=parse(data,expected);
    const auto minimum=strides.front();
    std::vector<Point> points;points.reserve(std::size_t((b.rows-1)/minimum));
    verify_body(b,expected,[&](U i,const Point& q){if(i&&i%minimum==0)points.push_back(q);});
    std::vector<std::pair<S,S>> result;result.reserve(strides.size());
    for(unsigned stride:strides){
        const U count=(b.rows-1)/stride,bits=count*b.width();
        if(data.size()+8+(bits+7)/8>max_block){result.emplace_back();continue;}
        S compact;put(compact,stride,4);put(compact,data.size(),4);compact+=data;
        S adaptive=compact;U acc=0;unsigned used=0;
        std::array<std::vector<U>,3> cols;
        for(auto& col:cols)col.reserve(std::size_t(count));
        for(U j=0;j<count;++j){
            const auto& q=points.at(std::size_t((j+1)*(stride/minimum)-1));
            acc|=packed_point(b,q)<<used;used+=b.width();
            while(used>=8){compact.push_back(char(acc&255));acc>>=8;used-=8;}
            cols[0].push_back(q.state);cols[1].push_back(q.pos-4);
            if(b.ctx)cols[2].push_back(q.prev);
        }
        if(used)compact.push_back(char(acc));
        if(count){adaptive+=encode_column(cols[0],L*256-1);adaptive+=encode_column(cols[1],b.stream.size()-4);
            if(b.ctx)adaptive+=encode_column(cols[2],1);}
        // The generation replay above already verifies the canonical model,
        // output extent and terminal state. Parse every emitted index using
        // the decoder, and compare every serialized checkpoint against that
        // replay. Do not repeat the same symbol stream for each wire.
        auto verify_serialized=[&](V wire,bool is_adaptive){
            CompactEntropyView checked(wire,expected,is_adaptive,true);
            const auto& v=*checked.p;
            Cursor header{v.wire};
            need(header.le(4)==stride&&header.le(4)==data.size()&&
                 header.take(data.size())==data&&v.body.rows==b.rows,"binary batch body identity");
            for(U j=0;j<count;++j){
                const auto actual=v.point(std::size_t(j));
                const auto& reference=points.at(std::size_t((j+1)*(stride/minimum)-1));
                need(actual.state==reference.state&&actual.pos==reference.pos&&
                     actual.prev==(b.ctx?reference.prev:0),"binary batch checkpoint mismatch");
            }
        };
        verify_serialized(compact,false);
        if(adaptive.size()>max_block)adaptive.clear();
        else verify_serialized(adaptive,true);
        result.emplace_back(std::move(compact),std::move(adaptive));
    }
    return result;
}
S adaptive_entropy_index(V compact,std::size_t expected){
    CompactEntropyView checked(compact,expected);
    Cursor c{compact};const auto stride=unsigned(c.le(4));const auto n=c.le(4);
    auto data=c.take(std::size_t(n));auto b=parse(data,expected);
    auto index=compact.substr(c.pos);const auto count=(b.rows-1)/stride;
    S out(compact.substr(0,c.pos));
    if(count){
        std::array<std::vector<U>,3> cols;
        for(auto& col:cols)col.reserve(std::size_t(count));
        for(U j=0;j<count;++j){
            auto q=extract(b,index,std::size_t(j));
            cols[0].push_back(q.state);cols[1].push_back(q.pos-4);
            if(b.ctx)cols[2].push_back(q.prev);
        }
        out+=encode_column(cols[0],L*256-1);
        out+=encode_column(cols[1],b.stream.size()-4);
        if(b.ctx)out+=encode_column(cols[2],1);
    }
    if(out.size()>max_block)return {};
    CompactEntropyView verified(out,expected,true);return out;
}
}
