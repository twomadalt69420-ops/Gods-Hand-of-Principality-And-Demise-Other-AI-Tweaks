#include "ghx/multisymbol_entropy_research.hpp"
#include "ghx/encoder.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <vector>

namespace ghx::research {
namespace {
using U=std::uint64_t;
using S=std::string;
using V=std::string_view;
using IDs=std::vector<unsigned char>;
using Model=std::vector<U>;
using Models=std::vector<Model>;
constexpr U L=U(1)<<23;
constexpr unsigned max_keys=256;
void need(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
void put(S& s,U n,unsigned width){for(unsigned i=0;i<width;++i)s.push_back(char((n>>(8*i))&255));}
struct Cursor {
    V data;std::size_t pos=0;
    V take(std::size_t n){need(n<=data.size()-pos,"short multisymbol extent");auto v=data.substr(pos,n);pos+=n;return v;}
    U le(unsigned n){U v=0;auto bytes=take(n);for(unsigned i=0;i<n;++i)v|=U(static_cast<unsigned char>(bytes[i]))<<(8*i);return v;}
    bool done()const{return pos==data.size();}
};
Model normalize(const Model& counts,unsigned p){
    const U scale=U(1)<<p,k=counts.size();
    need(k>=3&&k<=max_keys&&k<scale,"invalid alphabet");
    U total=std::accumulate(counts.begin(),counts.end(),U(0));
    const bool empty=total==0;if(empty)total=k;
    Model f(k),remainders(k);std::vector<unsigned> order(k);
    std::iota(order.begin(),order.end(),0u);
    U assigned=0;
    for(unsigned i=0;i<k;++i){
        const U weighted=(empty?1:counts[i])*(scale-k);
        f[i]=1+weighted/total;remainders[i]=weighted%total;assigned+=f[i];
    }
    need(assigned<=scale&&scale-assigned<=k,"normalization extent");
    std::sort(order.begin(),order.end(),[&](unsigned a,unsigned b){
        return remainders[a]!=remainders[b]?remainders[a]>remainders[b]:a<b;
    });
    for(U i=0;i<scale-assigned;++i)++f[order[i]];
    return f;
}
Models train(const IDs& ids,unsigned k,unsigned p,unsigned contexts){
    Models counts(contexts,Model(k));unsigned prev=0;
    for(auto symbol:ids){++counts[prev%contexts][symbol];prev=symbol;}
    for(auto& row:counts)row=normalize(row,p);
    return counts;
}
Models starts(const Models& models){
    Models out;out.reserve(models.size());
    for(const auto& model:models){
        Model row(1,0);for(auto f:model)row.push_back(row.back()+f);
        out.push_back(std::move(row));
    }
    return out;
}
S encode_ids(const IDs& ids,unsigned p,const Models& models){
    auto cum=starts(models);const U scale=U(1)<<p;U x=L;S tail;
    for(std::size_t i=ids.size();i>0;){
        --i;const auto m=i?ids[i-1]%models.size():0;
        const auto symbol=ids[i];const U freq=models[m][symbol],start=cum[m][symbol];
        const U threshold=((L>>p)<<8)*freq;
        while(x>=threshold){tail.push_back(char(x&255));x>>=8;}
        x=(x/freq)*scale+x%freq+start;
    }
    S out;put(out,x,4);out.append(tail.rbegin(),tail.rend());return out;
}
S decode_outer(unsigned codec,V bytes,std::size_t n){
    need(codec==0||codec==1||codec==2||codec==21,"invalid multisymbol byte codec");
    need(n>0&&n<=max_block&&!bytes.empty(),"invalid multisymbol byte extent");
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

S decode_multisymbol_entropy(V wire,std::size_t expected){
    need(expected>0&&expected<=max_block&&wire.size()>5&&wire.size()<=max_block,"multisymbol frame extent");
    Cursor outer{wire};const auto codec=unsigned(outer.le(1));const auto n=std::size_t(outer.le(4));
    S body=decode_outer(codec,outer.take(wire.size()-outer.pos),n);
    Cursor c{body};const auto p=unsigned(c.le(1)),contexts=unsigned(c.le(1));
    const auto rows=c.le(4);const auto k=unsigned(c.le(2));
    need((p==12||p==16)&&(contexts==1||contexts==4)&&k>=3&&k<=max_keys&&k<=rows&&rows<=expected/9,"invalid multisymbol model");
    const U scale=U(1)<<p;
    Models models(contexts,Model(k));
    for(auto& model:models){
        U sum=0;for(auto& f:model){f=c.le(2);need(f>0&&f<=scale-sum,"invalid multisymbol frequency");sum+=f;}
        need(sum==scale,"invalid multisymbol frequency sum");
    }
    std::vector<V> keys;keys.reserve(k);std::set<V> unique;
    for(unsigned i=0;i<k;++i){
        const auto length=c.le(4);need(length>4&&length<=max_note+4,"invalid multisymbol key");
        auto key=c.take(std::size_t(length));need(unique.insert(key).second,"duplicate multisymbol key");keys.push_back(key);
    }
    U x=c.le(4);need(x>=L&&x<L*256,"invalid multisymbol state");
    auto cum=starts(models);unsigned prev=0,next_key=0;
    std::array<bool,max_keys> used{};IDs ids;ids.reserve(std::size_t(rows));S out;out.reserve(expected);
    for(U i=0;i<rows;++i){
        const auto m=prev%contexts;const auto slot=x&(scale-1);
        auto it=std::upper_bound(cum[m].begin(),cum[m].end(),slot);
        need(it!=cum[m].begin()&&it!=cum[m].end(),"invalid multisymbol slot");
        const auto symbol=unsigned(it-cum[m].begin()-1);
        x=models[m][symbol]*(x>>p)+slot-cum[m][symbol];
        while(x<L)x=(x<<8)|c.le(1);
        if(!used[symbol]){need(symbol==next_key,"invalid first key order");used[symbol]=true;++next_key;}
        ids.push_back(static_cast<unsigned char>(symbol));prev=symbol;
        const auto key=keys[symbol],note=key.substr(4);
        need(out.size()<=expected&&8+note.size()<=expected-out.size(),"multisymbol output budget");
        out.append(key.substr(0,4));put(out,note.size(),4);out.append(note);
    }
    need(c.done()&&x==L&&out.size()==expected&&next_key==k&&train(ids,k,p,contexts)==models,"multisymbol termination or model mismatch");
    return out;
}

std::vector<S> multisymbol_entropy_stored_candidates(V raw){
    need(!raw.empty()&&raw.size()<=max_block,"multisymbol input extent");
    Cursor c{raw};std::vector<S> keys;std::map<S,unsigned> lookup;IDs ids;
    while(!c.done()){
        auto sec=c.take(4);const auto len=c.le(4);
        need(len>0&&len<=max_note,"invalid source record length");
        S key(sec);key.append(c.take(std::size_t(len)));
        auto it=lookup.find(key);
        if(it==lookup.end()){
            if(keys.size()==max_keys)return {};
            const auto symbol=unsigned(keys.size());keys.push_back(key);it=lookup.emplace(std::move(key),symbol).first;
        }
        ids.push_back(static_cast<unsigned char>(it->second));
    }
    if(keys.size()<3)return {};
    const auto k=unsigned(keys.size());S table;
    for(const auto& key:keys){put(table,key.size(),4);table+=key;}
    std::vector<S> result;
    for(unsigned p:{12u,16u})for(unsigned contexts:{1u,4u}){
        auto models=train(ids,k,p,contexts);S body;
        put(body,p,1);put(body,contexts,1);put(body,ids.size(),4);put(body,k,2);
        for(const auto& model:models)for(auto f:model)put(body,f,2);
        body+=table;body+=encode_ids(ids,p,models);
        if(body.size()>max_block-5)continue;
        S wire(1,'\0');put(wire,body.size(),4);wire+=body;
        need(decode_multisymbol_entropy(wire,raw.size())==raw,"stored multisymbol inverse");
        result.push_back(std::move(wire));
    }
    return result;
}
S encode_multisymbol_entropy(V raw){
    S best;
    for(const auto& model:multisymbol_entropy_stored_candidates(raw)){
        V body=V(model).substr(5);
        for(unsigned codec:{0u,1u,2u,21u}){
            auto stored=encode_outer(codec,body);if(codec&&stored.size()>=body.size())continue;
            S wire;put(wire,codec,1);put(wire,body.size(),4);wire+=stored;
            if(wire.size()>max_block)continue;
            need(decode_multisymbol_entropy(wire,raw.size())==raw,"native multisymbol inverse mismatch");
            if(best.empty()||wire.size()<best.size()||(wire.size()==best.size()&&std::lexicographical_compare(wire.begin(),wire.end(),best.begin(),best.end(),[](char a,char b){return static_cast<unsigned char>(a)<static_cast<unsigned char>(b);})))best=std::move(wire);
        }
    }
    return best;
}
}
