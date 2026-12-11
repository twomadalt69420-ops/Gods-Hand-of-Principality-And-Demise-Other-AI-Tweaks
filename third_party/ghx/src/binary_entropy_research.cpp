#include "ghx/binary_entropy_research.hpp"
#include "ghx/encoder.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace ghx::research {
namespace {
using U=std::uint64_t;
using S=std::string;
using V=std::string_view;
using F=std::array<U,2>;
using IDs=std::vector<unsigned char>;
constexpr U L=U(1)<<23;
void need(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
void put(S& s,U n,unsigned width){for(unsigned i=0;i<width;++i)s.push_back(char((n>>(8*i))&255));}
struct Cursor {
    V data;std::size_t pos=0;
    V take(std::size_t n){need(n<=data.size()-pos,"short entropy extent");auto v=data.substr(pos,n);pos+=n;return v;}
    U le(unsigned n){U v=0;auto bytes=take(n);for(unsigned i=0;i<n;++i)v|=U(static_cast<unsigned char>(bytes[i]))<<(8*i);return v;}
    bool done()const{return pos==data.size();}
};
F train(const IDs& ids,unsigned p,unsigned ctx){
    std::array<F,2> counts{};unsigned prev=0;
    for(auto b:ids){++counts[ctx?prev:0][b];prev=b;}
    U scale=U(1)<<p;
    auto q=[&](const F& c){auto n=c[0]+c[1];return n?std::max<U>(1,std::min<U>(scale-1,(c[0]*scale+n/2)/n)):scale/2;};
    auto a=q(counts[0]);return {a,ctx?q(counts[1]):a};
}
S encode_ids(const IDs& ids,unsigned p,unsigned ctx,const F& f){
    U scale=U(1)<<p,x=L;S tail;
    for(std::size_t i=ids.size();i>0;){
        --i;auto b=ids[i];auto zero=f[ctx && i?ids[i-1]:0];
        U freq=b?scale-zero:zero,start=b?zero:0;
        U threshold=((L>>p)<<8)*freq;
        while(x>=threshold){tail.push_back(char(x&255));x>>=8;}
        x=(x/freq)*scale+x%freq+start;
    }
    S out;put(out,x,4);out.append(tail.rbegin(),tail.rend());return out;
}
S decode_outer(unsigned codec,V bytes,std::size_t n){
    need(codec==0||codec==1||codec==2||codec==21,"invalid entropy byte codec");
    need(n>0&&n<=max_block&&!bytes.empty(),"invalid entropy byte extent");
    if(codec==21){S framed(1,'\0');framed.append(bytes);return decode_block(21,framed,n);}
    return decode_block(codec,bytes,n);
}
S encode_outer(unsigned codec,V bytes){
    if(codec==0)return S(bytes);
    auto result=encode_block_as(codec,bytes);
    if(codec==21){need(!result.empty()&&result.front()=='\0',"invalid raw LZMA frame");result.erase(0,1);}
    return result;
}
}

S decode_binary_entropy(V wire,std::size_t expected){
    need(expected>0&&expected<=max_block&&wire.size()>5&&wire.size()<=max_block,"entropy frame extent");
    Cursor outer{wire};auto codec=unsigned(outer.le(1));auto n=std::size_t(outer.le(4));
    S body=decode_outer(codec,outer.take(wire.size()-outer.pos),n);
    Cursor c{body};auto p=unsigned(c.le(1)),ctx=unsigned(c.le(1));
    auto rows=c.le(4);F f{c.le(2),c.le(2)};
    need((p==12||p==16)&&ctx<=1&&rows>=2&&rows<=expected/9,"invalid entropy model");
    U scale=U(1)<<p;
    need(f[0]>0&&f[0]<scale&&f[1]>0&&f[1]<scale&&(ctx||f[0]==f[1]),"invalid entropy frequencies");
    std::array<V,2> keys;
    for(auto& key:keys){auto len=c.le(4);need(len>4&&len<=max_note+4,"invalid entropy key");key=c.take(std::size_t(len));}
    need(keys[0]!=keys[1],"duplicate entropy keys");
    U x=c.le(4);need(x>=L&&x<L*256,"invalid entropy state");
    unsigned prev=0;S out;out.reserve(expected);IDs ids;ids.reserve(std::size_t(rows));bool used_one=false;
    for(U i=0;i<rows;++i){
        auto zero=f[ctx?prev:0],slot=x&(scale-1);unsigned b=slot>=zero?1:0;
        need(i!=0||b==0,"invalid first entropy key");
        auto freq=b?scale-zero:zero,start=b?zero:0;
        x=freq*(x>>p)+slot-start;
        while(x<L)x=(x<<8)|c.le(1);
        ids.push_back(static_cast<unsigned char>(b));prev=b;used_one|=b!=0;
        auto key=keys[b];auto note=key.substr(4);
        need(out.size()<=expected&&8+note.size()<=expected-out.size(),"entropy output budget");
        out.append(key.substr(0,4));put(out,note.size(),4);out.append(note);
    }
    need(c.done()&&x==L&&out.size()==expected&&used_one&&train(ids,p,ctx)==f,"entropy termination or model mismatch");
    return out;
}

std::vector<S> binary_entropy_stored_candidates(V raw){
    need(!raw.empty()&&raw.size()<=max_block,"entropy input extent");
    Cursor c{raw};std::array<S,2> keys;unsigned distinct=0;IDs ids;
    while(!c.done()){
        auto sec=c.take(4);auto len=c.le(4);
        need(len>0&&len<=max_note,"invalid source record length");
        S key(sec);key.append(c.take(std::size_t(len)));
        unsigned b=0;
        for(;b<distinct;++b)if(keys[b]==key)break;
        if(b==distinct){if(distinct==2)return {};keys[distinct++]=std::move(key);}
        ids.push_back(static_cast<unsigned char>(b));
    }
    if(distinct!=2)return {};
    S table;for(const auto& key:keys){put(table,key.size(),4);table+=key;}
    std::vector<S> candidates;
    for(unsigned p:{12u,16u})for(unsigned ctx:{0u,1u}){
        auto f=train(ids,p,ctx);S body;put(body,p,1);put(body,ctx,1);put(body,ids.size(),4);
        put(body,f[0],2);put(body,f[1],2);body+=table;body+=encode_ids(ids,p,ctx,f);
        if(body.size()>max_block-5)continue;
        S wire(1,'\0');put(wire,body.size(),4);wire+=body;
        need(decode_binary_entropy(wire,raw.size())==raw,"native stored entropy inverse mismatch");
        candidates.push_back(std::move(wire));
    }
    return candidates;
}
S encode_binary_entropy(V raw){
    S best;
    for(const auto& stored_wire:binary_entropy_stored_candidates(raw)){
        V body=V(stored_wire).substr(5);
        for(unsigned codec:{0u,1u,2u,21u}){
            auto stored=encode_outer(codec,body);if(codec&&stored.size()>=body.size())continue;
            S wire;put(wire,codec,1);put(wire,body.size(),4);wire+=stored;
            if(wire.size()>max_block)continue;
            need(decode_binary_entropy(wire,raw.size())==raw,"native entropy inverse mismatch");
            if(best.empty()||wire.size()<best.size())best=std::move(wire);
        }
    }
    return best;
}
}
