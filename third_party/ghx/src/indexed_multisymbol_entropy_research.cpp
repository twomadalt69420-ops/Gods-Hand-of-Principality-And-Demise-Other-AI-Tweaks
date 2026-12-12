#include "ghx/indexed_multisymbol_entropy_research.hpp"
#include "ghx/multisymbol_entropy_research.hpp"
#include "ghx/indexed_entropy_research.hpp"
#include "ghx/codec.hpp"
#include <openssl/evp.h>
#include <algorithm>
#include <array>
#include <bit>
#include <numeric>
#include <map>
#include <zlib.h>
#include <stdexcept>
namespace ghx::research {
namespace {
using U=std::uint64_t;using S=std::string;using V=std::string_view;
constexpr U L=U(1)<<23;
void need(bool x,const char* s){if(!x)throw std::runtime_error(s);}
void put(S& s,U x,unsigned n){for(unsigned j=0;j<n;++j)s.push_back(char((x>>(8*j))&255));}
struct Cursor{
    V data;std::size_t pos=0;
    V take(std::size_t n){need(n<=data.size()-pos,"tag45 short extent");auto s=data.substr(pos,n);pos+=n;return s;}
    U le(unsigned n){U x=0;auto s=take(n);for(unsigned i=0;i<n;++i)x|=U(static_cast<unsigned char>(s[i]))<<(8*i);return x;}
};
S digest(V raw){
    S d(32,'\0');unsigned len=0;
    need(EVP_Digest(raw.data(),raw.size(),reinterpret_cast<unsigned char*>(d.data()),&len,EVP_sha256(),nullptr)==1&&len==32,"tag45 hash");return d;
}
}
std::vector<S> indexed_multisymbol_candidates(V raw,unsigned stride){
    return indexed_multisymbol_from_models(raw,stride,multisymbol_entropy_stored_candidates(raw));
}
std::vector<S> indexed_multisymbol_from_models(V raw,unsigned stride,const std::vector<S>& models){
    need(stride==256||stride==1024||stride==4096,"tag45 stride");
    std::vector<S> result;
    if(models.empty())return result;
    const auto expected=digest(raw);
    for(const auto& stored:models){
        V body=V(stored).substr(5);Cursor c{body};
        unsigned p=unsigned(c.le(1)),ctx=unsigned(c.le(1));U rows=c.le(4),k=c.le(2);
        need((p==12||p==16)&&(ctx==1||ctx==4)&&k>=3&&k<=256&&k<=rows,"tag45 model");
        const U scale=U(1)<<p;
        std::vector<std::vector<U>> starts(ctx,std::vector<U>(std::size_t(k)+1));
        for(auto& row:starts){for(U j=0;j<k;++j)row[j+1]=row[j]+c.le(2);need(row.back()==scale,"tag45 frequency sum");}
        for(U j=0;j<k;++j)c.take(std::size_t(c.le(4)));
        V stream=body.substr(c.pos);Cursor bits{stream};U state=bits.le(4);unsigned prev=0;
        need(state>=L&&state<L*256,"tag45 initial");
        std::array<std::vector<U>,3> cols;
        const U count=(rows-1)/stride;
        for(auto& col:cols)col.reserve(std::size_t(count));
        for(U i=0;i<rows;++i){
            if(i&&i%stride==0){cols[0].push_back(state);cols[1].push_back(bits.pos-4);if(ctx>1)cols[2].push_back(prev%ctx);}
            const auto& row=starts[prev%ctx];auto slot=state&(scale-1);
            auto it=std::upper_bound(row.begin(),row.end(),slot);
            need(it!=row.begin()&&it!=row.end(),"tag45 entropy slot");
            prev=unsigned(it-row.begin()-1);state=(row[prev+1]-row[prev])*(state>>p)+slot-row[prev];
            while(state<L)state=(state<<8)|bits.le(1);
        }
        need(state==L&&bits.pos==stream.size(),"tag45 replay termination");
        S wire;put(wire,stride,4);put(wire,body.size(),4);wire.append(body);
        if(count){wire+=encode_adaptive_checkpoint_column(cols[0],L*256-1);
            wire+=encode_adaptive_checkpoint_column(cols[1],stream.size()-4);
            if(ctx>1)wire+=encode_adaptive_checkpoint_column(cols[2],ctx-1);}
        if(wire.size()>max_block)continue;
        IndexedEntropyView checked(45,wire,raw.size());checked.verify(expected);
        result.push_back(std::move(wire));
    }
    return result;
}

std::vector<S> multisymbol_checkpoint_batch(V raw,V stored,const std::vector<unsigned>& strides){
    need(!strides.empty()&&strides.size()<=3&&stored.size()>5&&stored.size()<=max_block&&
         raw.size()>0&&raw.size()<=max_block,"tag45 batch extent");
    for(std::size_t j=0;j<strides.size();++j)
        need((strides[j]==256||strides[j]==1024||strides[j]==4096)&&(!j||strides[j]>strides[j-1]),"tag45 batch strides");
    Cursor outer{stored};need(outer.le(1)==0&&outer.le(4)==stored.size()-5,"tag45 stored model");
    const auto expected=digest(raw);const auto minimum=strides.front();
        V body=stored.substr(5);Cursor c{body};
        unsigned p=unsigned(c.le(1)),ctx=unsigned(c.le(1));U rows=c.le(4),k=c.le(2);
        need((p==12||p==16)&&(ctx==1||ctx==4)&&k>=3&&k<=256&&k<=rows&&rows<=raw.size()/9,"tag45 model");
        const U scale=U(1)<<p;
        std::vector<std::vector<U>> starts(ctx,std::vector<U>(std::size_t(k)+1));
        for(auto& row:starts){for(U j=0;j<k;++j){auto f=c.le(2);need(f>0&&f<=scale-row[j],"tag45 frequency");row[j+1]=row[j]+f;}need(row.back()==scale,"tag45 frequency sum");}
        for(U j=0;j<k;++j)c.take(std::size_t(c.le(4)));
        V stream=body.substr(c.pos);Cursor bits{stream};U state=bits.le(4);unsigned prev=0;
        need(state>=L&&state<L*256,"tag45 initial");
        std::array<std::vector<U>,3> cols;
        const U count=(rows-1)/minimum;
        for(auto& col:cols)col.reserve(std::size_t(count));
        for(U i=0;i<rows;++i){
            if(i&&i%minimum==0){cols[0].push_back(state);cols[1].push_back(bits.pos-4);if(ctx>1)cols[2].push_back(prev%ctx);}
            const auto& row=starts[prev%ctx];auto slot=state&(scale-1);
            auto it=std::upper_bound(row.begin(),row.end(),slot);
            need(it!=row.begin()&&it!=row.end(),"tag45 entropy slot");
            prev=unsigned(it-row.begin()-1);state=(row[prev+1]-row[prev])*(state>>p)+slot-row[prev];
            while(state<L)state=(state<<8)|bits.le(1);
        }
        need(state==L&&bits.pos==stream.size(),"tag45 replay termination");
    std::vector<S> result;result.reserve(strides.size());
    for(unsigned stride:strides){
        const U n=(rows-1)/stride;
        S wire;put(wire,stride,4);put(wire,body.size(),4);wire.append(body);
        if(n){
            std::array<std::vector<U>,3> selected;
            for(unsigned col=0;col<(ctx>1?3u:2u);++col){
                selected[col].reserve(std::size_t(n));
                for(U j=0;j<n;++j)selected[col].push_back(cols[col].at(std::size_t((j+1)*(stride/minimum)-1)));
            }
            wire+=encode_adaptive_checkpoint_column(selected[0],L*256-1);
            wire+=encode_adaptive_checkpoint_column(selected[1],stream.size()-4);
            if(ctx>1)wire+=encode_adaptive_checkpoint_column(selected[2],ctx-1);
        }
        if(wire.size()>max_block){result.emplace_back();continue;}
        result.push_back(std::move(wire));
    }
    IndexedEntropyView::verify_multisymbol_family(result,raw.size(),expected);
    return result;
}

namespace {
bool smaller(V a,V b){
    return a.size()<b.size()||(a.size()==b.size()&&std::lexicographical_compare(
        a.begin(),a.end(),b.begin(),b.end(),[](char x,char y){return static_cast<unsigned char>(x)<static_cast<unsigned char>(y);}));
}
S pack_values(const std::vector<U>& values,unsigned width){
    S out;U acc=0;unsigned used=0;
    for(U v:values){
        need(width<=32&&v<(U(1)<<width),"packed value width");
        acc|=v<<used;used+=width;
        while(used>=8){put(out,acc&255,1);acc>>=8;used-=8;}
    }
    if(used)put(out,acc,1);return out;
}
S frequency_wire(const std::vector<U>& f,unsigned p,const std::vector<U>* previous){
    const U scale=U(1)<<p,k=f.size();U sum=0;
    need(k>=3&&k<=256,"frequency alphabet");
    for(U v:f){need(v>0&&v<scale,"frequency extent");sum+=v;}
    need(sum==scale,"frequency normalization");
    S best(1,char(0));for(std::size_t i=0;i+1<f.size();++i)put(best,f[i],2);
    auto offer=[&](S next){if(smaller(next,best))best=std::move(next);};
    std::vector<U> residual;for(std::size_t i=0;i+1<f.size();++i)residual.push_back(f[i]-1);
    auto width=std::bit_width(*std::max_element(residual.begin(),residual.end()));
    S packed(1,char(1));put(packed,width,1);packed+=pack_values(residual,width);offer(std::move(packed));
    S sparse(1,char(2));U count=0;for(U v:f)if(v!=1)++count;put(sparse,count,2);
    for(std::size_t i=0;i<f.size();++i)if(f[i]!=1){put(sparse,i,1);put(sparse,f[i]-1,2);}
    offer(std::move(sparse));
    if(previous&&*previous==f)offer(S(1,char(3)));
    bool uniform=true;for(std::size_t i=0;i<f.size();++i)uniform&=f[i]==scale/k+(i<scale%k);
    if(uniform)offer(S(1,char(4)));
    auto table=f;std::sort(table.begin(),table.end());table.erase(std::unique(table.begin(),table.end()),table.end());
    S vocabulary(1,char(5));put(vocabulary,table.size(),2);
    for(U v:table)put(vocabulary,v,2);
    std::vector<U> ids;for(U v:f)ids.push_back(U(std::lower_bound(table.begin(),table.end(),v)-table.begin()));
    vocabulary+=pack_values(ids,std::bit_width(table.size()-1));offer(std::move(vocabulary));
    return best;
}
void varint(S& out,U n){need(n<=max_block,"dictionary integer");while(n>=128){put(out,(n&127)|128,1);n>>=7;}put(out,n,1);}
S deflate9(V data){
    need(!data.empty()&&data.size()<=max_block+1024,"dictionary compression extent");
    uLongf n=compressBound(static_cast<uLong>(data.size()));S out(n,'\0');
    need(compress2(reinterpret_cast<Bytef*>(out.data()),&n,reinterpret_cast<const Bytef*>(data.data()),
                   static_cast<uLong>(data.size()),9)==Z_OK,"dictionary compression");
    out.resize(n);return out;
}
S dictionary_wire(const std::vector<V>& keys,V raw){
    S front;V previous;
    for(V key:keys){
        std::size_t n=0,limit=std::min(previous.size(),key.size());
        while(n<limit&&previous[n]==key[n])++n;
        varint(front,n);varint(front,key.size()-n);front.append(key.substr(n));previous=key;
    }
    S best;
    auto offer=[&](unsigned mode,V data){S wire;put(wire,mode,1);put(wire,raw.size(),4);put(wire,data.size(),4);wire.append(data);
        if(best.empty()||smaller(wire,best))best=std::move(wire);};
    offer(0,raw);offer(1,front);offer(2,deflate9(raw));offer(3,deflate9(front));return best;
}
}
std::pair<S,S> compact_multisymbol_metadata(V raw,V original){
    if(original.empty())return {};
    need(!raw.empty()&&raw.size()<=max_block&&original.size()>8&&original.size()<=max_block,"metadata input extent");
    const auto expected=digest(raw);
    // Verify the exact original first; both output bodies retain its
    // dictionary order, entropy stream and checkpoints, not a count shortcut.
    IndexedEntropyView source(45,S(original),raw.size());source.verify(expected);
    Cursor outer{original};auto stride=outer.le(4),n=outer.le(4);auto body=outer.take(std::size_t(n));auto index=original.substr(outer.pos);
    Cursor c{body};auto p=unsigned(c.le(1)),ctx=unsigned(c.le(1));(void)c.le(4);auto k=c.le(2);
    S header(body.substr(0,c.pos));std::vector<U> previous;
    for(unsigned m=0;m<ctx;++m){
        std::vector<U> f;f.reserve(std::size_t(k));for(U j=0;j<k;++j)f.push_back(c.le(2));
        header+=frequency_wire(f,p,m?&previous:nullptr);previous=std::move(f);
    }
    auto dict_start=c.pos;std::vector<V> keys;keys.reserve(std::size_t(k));
    for(U j=0;j<k;++j){auto length=c.le(4);keys.push_back(c.take(std::size_t(length)));}
    auto dict=body.substr(dict_start,c.pos-dict_start),stream=body.substr(c.pos);
    auto build=[&](V d){S wire;put(wire,stride,4);put(wire,header.size()+d.size()+stream.size(),4);
        wire+=header;wire.append(d);wire.append(stream);wire.append(index);if(wire.size()>max_block)wire.clear();return wire;};
    auto frequency=build(dict);
    // The upstream tag-47 representation derives from a bounded tag-46
    // parent; retain the same eligibility even if the parent is not smaller.
    if(frequency.empty())return {};
    auto dictionary=build(dictionary_wire(keys,dict));
    IndexedEntropyView f(46,frequency,raw.size());f.verify(expected);
    if(!dictionary.empty()){IndexedEntropyView d(47,dictionary,raw.size());d.verify(expected);}
    return {std::move(frequency),std::move(dictionary)};
}

namespace {
std::vector<U> normalize_higher(const std::vector<U>& counts,unsigned p){
    const U k=counts.size(),scale=U(1)<<p;
    U total=std::accumulate(counts.begin(),counts.end(),U(0));
    const bool empty=total==0;if(empty)total=k;
    std::vector<U> f(k),remainder(k);std::vector<std::size_t> order(k);
    std::iota(order.begin(),order.end(),std::size_t(0));U sum=0;
    for(std::size_t j=0;j<k;++j){
        U product=(empty?1:counts[j])*(scale-k);
        f[j]=1+product/total;remainder[j]=product%total;sum+=f[j];
    }
    need(sum<=scale&&scale-sum<=k,"higher normalization");
    std::stable_sort(order.begin(),order.end(),[&](auto a,auto b){return remainder[a]>remainder[b];});
    for(U j=0;j<scale-sum;++j)++f[order[std::size_t(j)]];
    return f;
}
struct HigherPoint {U state,offset,history;};
}
std::vector<std::vector<S>> higher_order_candidates(V raw,const std::vector<unsigned>& strides){
    need(!raw.empty()&&raw.size()<=max_block&&!strides.empty()&&strides.size()<=3,"higher source extent");
    for(std::size_t j=0;j<strides.size();++j)
        need((strides[j]==256||strides[j]==1024||strides[j]==4096)&&(!j||strides[j]>strides[j-1]),"higher stride");
    std::vector<std::vector<S>> result(strides.size());
    Cursor c{raw};std::vector<S> keys;std::map<S,unsigned> lookup;std::vector<unsigned char> ids;
    while(c.pos<raw.size()){
        S key(c.take(4));auto n=c.le(4);need(n>0&&n<=max_note,"higher note extent");key.append(c.take(std::size_t(n)));
        auto it=lookup.find(key);
        if(it==lookup.end()){
            if(keys.size()==256)return result;
            auto id=unsigned(keys.size());keys.push_back(key);it=lookup.emplace(std::move(key),id).first;
        }
        ids.push_back(static_cast<unsigned char>(it->second));
    }
    const auto k=keys.size();if(k<3)return result;
    std::vector<V> key_views;S dictionary;
    for(const auto& key:keys){key_views.emplace_back(key);put(dictionary,key.size(),4);dictionary+=key;}
    const auto packed_dict=dictionary_wire(key_views,dictionary);
    const auto expected=digest(raw);const auto minimum=strides.front();
    for(auto config:std::array<std::pair<unsigned,unsigned>,3>{{{12,2},{16,2},{12,3}}}){
        const auto [p,order]=config;const U scale=U(1)<<p;const unsigned contexts=1u<<(2*order),mask=contexts-1;
        std::vector<std::vector<U>> models(contexts,std::vector<U>(k));
        std::vector<unsigned char> histories;histories.reserve(ids.size());unsigned h=0;
        for(auto symbol:ids){histories.push_back(static_cast<unsigned char>(h));++models[h][symbol];h=((h<<2)|(symbol&3u))&mask;}
        for(auto& row:models)row=normalize_higher(row,p);
        std::vector<std::vector<U>> starts(contexts,std::vector<U>(k+1));
        for(unsigned m=0;m<contexts;++m)for(std::size_t j=0;j<k;++j)starts[m][j+1]=starts[m][j]+models[m][j];
        U x=L;S tail;
        for(std::size_t i=ids.size();i>0;){
            --i;auto m=histories[i],s=ids[i];auto f=models[m][s];
            while(x>=((L>>p)<<8)*f){tail.push_back(char(x&255));x>>=8;}
            x=(x/f)*scale+x%f+starts[m][s];
        }
        S stream;put(stream,x,4);stream.append(tail.rbegin(),tail.rend());
        S body;put(body,p,1);put(body,order,1);put(body,ids.size(),4);put(body,k,2);
        for(unsigned m=0;m<contexts;++m)body+=frequency_wire(models[m],p,m?&models[m-1]:nullptr);
        body+=packed_dict;body+=stream;
        if(body.size()>max_block){for(auto& row:result)row.emplace_back();continue;}
        // One independent generation replay, verifying every symbol against
        // the explicit input ID sequence, then subsample exact checkpoints.
        Cursor bits{stream};x=bits.le(4);h=0;std::vector<HigherPoint> points;
        need(L<=x&&x<L*256,"higher initial state");
        points.reserve((ids.size()-1)/minimum);
        for(std::size_t i=0;i<ids.size();++i){
            if(i&&i%minimum==0)points.push_back({x,bits.pos-4,h});
            auto slot=x&(scale-1);const auto& row=starts[h];
            auto it=std::upper_bound(row.begin(),row.end(),slot);
            need(it!=row.begin()&&it!=row.end(),"higher slot");
            unsigned s=unsigned(it-row.begin()-1);need(s==ids[i],"higher symbol inverse");
            x=models[h][s]*(x>>p)+slot-row[s];
            while(x<L)x=(x<<8)|bits.le(1);
            h=((h<<2)|(s&3u))&mask;
        }
        need(x==L&&bits.pos==stream.size(),"higher terminal state");
        for(std::size_t j=0;j<strides.size();++j){
            auto stride=strides[j];const auto n=(ids.size()-1)/stride;
            S wire;put(wire,stride,4);put(wire,body.size(),4);wire+=body;
            if(n){
                std::array<std::vector<U>,3> cols;
                for(auto& col:cols)col.reserve(n);
                for(std::size_t i=0;i<n;++i){
                    const auto& q=points.at((i+1)*(stride/minimum)-1);
                    cols[0].push_back(q.state);cols[1].push_back(q.offset);cols[2].push_back(q.history);
                }
                wire+=encode_adaptive_checkpoint_column(cols[0],L*256-1);
                wire+=encode_adaptive_checkpoint_column(cols[1],stream.size()-4);
                wire+=encode_adaptive_checkpoint_column(cols[2],mask);
            }
            if(wire.size()>max_block){result[j].emplace_back();continue;}
            IndexedEntropyView checked(48,wire,raw.size());checked.verify(expected);
            result[j].push_back(std::move(wire));
        }
    }
    return result;
}

std::vector<std::pair<S,S>> wide_entropy_candidates(V raw,const std::vector<unsigned>& strides){
    need(!raw.empty()&&raw.size()<=max_block&&!strides.empty()&&strides.size()<=3,"wide source extent");
    for(std::size_t j=0;j<strides.size();++j)
        need((strides[j]==256||strides[j]==1024||strides[j]==4096)&&(!j||strides[j]>strides[j-1]),"wide stride");
    std::vector<std::pair<S,S>> result(strides.size());
    Cursor c{raw};std::vector<S> keys;std::map<S,unsigned> lookup;
    std::vector<std::uint16_t> ids;std::vector<U> counts;
    while(c.pos<raw.size()){
        S key(c.take(4));auto n=c.le(4);need(n>0&&n<=max_note,"wide note extent");key.append(c.take(std::size_t(n)));
        auto it=lookup.find(key);
        if(it==lookup.end()){
            if(keys.size()==4096)return result;
            auto id=unsigned(keys.size());keys.push_back(key);counts.push_back(0);it=lookup.emplace(std::move(key),id).first;
        }
        ids.push_back(static_cast<std::uint16_t>(it->second));++counts[it->second];
    }
    const auto k=keys.size();if(k<257)return result;
    constexpr unsigned p=16;constexpr U scale=U(1)<<p;
    const auto f=normalize_higher(counts,p);
    S model;for(std::size_t j=0;j+1<k;++j)put(model,f[j],2);
    unsigned fm=0,dm=0;
    auto compressed_model=deflate9(model);
    if(compressed_model.size()<model.size()){fm=1;model=std::move(compressed_model);}
    bool uniform=true;for(std::size_t j=0;j<k;++j)uniform&=f[j]==scale/k+(j<scale%k);
    if(uniform){fm=2;model.clear();}
    S dictionary;for(const auto& key:keys){put(dictionary,key.size(),4);dictionary+=key;}
    const auto raw_dictionary_size=dictionary.size();auto z=deflate9(dictionary);
    if(z.size()<dictionary.size()){dm=1;dictionary=std::move(z);}
    std::vector<U> starts(k+1);
    for(std::size_t j=0;j<k;++j)starts[j+1]=starts[j]+f[j];
    U x=L;S tail;
    for(auto it=ids.rbegin();it!=ids.rend();++it){
        const auto symbol=*it;const auto freq=f[symbol];
        while(x>=((L>>p)<<8)*freq){tail.push_back(char(x&255));x>>=8;}
        x=(x/freq)*scale+x%freq+starts[symbol];
    }
    S stream;put(stream,x,4);stream.append(tail.rbegin(),tail.rend());
    const auto minimum=strides.front();std::vector<std::pair<U,U>> points;
    points.reserve((ids.size()-1)/minimum);
    Cursor bits{stream};x=bits.le(4);need(L<=x&&x<L*256,"wide initial state");
    // Generation replay is independent of the reverse encoder and checks
    // every input symbol, preserving exact first-use record identity.
    for(std::size_t i=0;i<ids.size();++i){
        if(i&&i%minimum==0)points.emplace_back(x,bits.pos);
        const auto slot=x&(scale-1);
        auto it=std::upper_bound(starts.begin(),starts.end(),slot);
        need(it!=starts.begin()&&it!=starts.end(),"wide slot");
        auto symbol=std::size_t(it-starts.begin()-1);need(symbol==ids[i],"wide symbol inverse");
        x=f[symbol]*(x>>p)+slot-starts[symbol];
        while(x<L)x=(x<<8)|bits.le(1);
    }
    need(x==L&&bits.pos==stream.size(),"wide terminal state");
    const auto expected=digest(raw);
    for(std::size_t j=0;j<strides.size();++j){
        const auto stride=strides[j];const auto n=(ids.size()-1)/stride;
        S prefix;put(prefix,stride,4);put(prefix,ids.size(),4);put(prefix,k,2);put(prefix,fm,1);put(prefix,dm,1);
        put(prefix,model.size(),4);put(prefix,dictionary.size(),4);put(prefix,raw_dictionary_size,4);put(prefix,stream.size(),4);
        prefix+=model;prefix+=dictionary;prefix+=stream;
        // Match upstream tag50 derivation: a valid tag49 parent must fit.
        if(prefix.size()+8*n>max_block)continue;
        S wide=prefix,compact=prefix;
        std::vector<U> states,offsets;states.reserve(n);offsets.reserve(n);
        for(std::size_t i=0;i<n;++i){
            const auto& q=points.at((i+1)*(stride/minimum)-1);
            put(wide,q.first,4);put(wide,q.second,4);states.push_back(q.first);offsets.push_back(q.second-4);
        }
        if(n){
            compact+=encode_adaptive_checkpoint_column(states,L*256-1);
            compact+=encode_adaptive_checkpoint_column(offsets,stream.size()-4);
        }
        IndexedEntropyView checked(49,wide,raw.size());checked.verify(expected);
        if(compact.size()>max_block)compact.clear();
        else {IndexedEntropyView verified(50,compact,raw.size());verified.verify(expected);}
        result[j]={std::move(wide),std::move(compact)};
    }
    return result;
}

namespace {
std::vector<U> normalize_sparse(const std::vector<U>& counts){
    const U scale=U(1)<<16,total=std::accumulate(counts.begin(),counts.end(),U(0));
    std::vector<U> f(counts.size()),remainder(counts.size());std::vector<std::size_t> active;
    if(!total)return f;
    for(std::size_t j=0;j<counts.size();++j)if(counts[j])active.push_back(j);
    U sum=0;for(auto j:active){auto x=counts[j]*(scale-active.size());f[j]=1+x/total;remainder[j]=x%total;sum+=f[j];}
    need(sum<=scale&&scale-sum<=active.size(),"sparse normalization");
    std::stable_sort(active.begin(),active.end(),[&](auto a,auto b){return remainder[a]>remainder[b];});
    for(U j=0;j<scale-sum;++j)++f[active[std::size_t(j)]];
    return f;
}
}
namespace {
std::vector<S> sparse_table_options(const std::vector<std::vector<U>>& models,std::size_t context,bool small){
    const auto& f=models[context];const auto k=f.size();constexpr U scale=U(1)<<16;
    std::vector<U> ids,values;for(std::size_t j=0;j<k;++j)if(f[j])ids.push_back(j);
    if(ids.empty())return {S(1,char(4))};
    const auto n=ids.size();
    for(std::size_t j=0;j+1<n;++j)values.push_back(f[ids[j]]-1);
    const unsigned width=values.empty()?0:unsigned(std::bit_width(*std::max_element(values.begin(),values.end())));
    S residual(1,char(width));residual+=pack_values(values,width);
    S raw(1,char(0));put(raw,n,2);for(auto id:ids){put(raw,id,2);put(raw,f[id]-1,2);}
    S bitmap((k+7)/8,'\0');for(auto id:ids)bitmap[id/8]=char(static_cast<unsigned char>(bitmap[id/8])|(1u<<(id%8)));
    S by_bitmap(1,char(1));by_bitmap+=bitmap;by_bitmap+=residual;
    S by_ids(1,char(2));put(by_ids,n,2);by_ids+=pack_values(ids,unsigned(std::bit_width(k-1)));by_ids+=residual;
    std::vector<S> options{std::move(raw),std::move(by_bitmap),std::move(by_ids)};
    if(small&&n==1){S singleton(1,char(7));put(singleton,ids[0],1);options.push_back(std::move(singleton));}
    for(std::size_t j=0;j<context;++j){
        const auto& previous=models[j];
        if(f==previous){S ref(1,char(3));put(ref,j,1);options.push_back(std::move(ref));}
        bool same=true;for(std::size_t s=0;s<k;++s)if(bool(f[s])!=bool(previous[s])){same=false;break;}
        if(same){S support(1,char(6));put(support,j,1);support+=residual;options.push_back(std::move(support));}
    }
    bool uniform=true;for(std::size_t j=0;j<n;++j)uniform&=f[ids[j]]==scale/n+U(j<scale%n);
    if(uniform)options.push_back(S(1,char(5))+bitmap);
    return options;
}
struct StoredModel {unsigned mode=0;S data,raw;};
StoredModel compact_sparse_models(const std::vector<std::vector<U>>& models,bool small){
    std::vector<std::vector<S>> choices;
    for(std::size_t j=0;j<models.size();++j)choices.push_back(sparse_table_options(models,j,small));
    StoredModel best;bool have=false;
    for(int preferred:{-1,0,1,2}){
        S raw;
        for(const auto& options:choices){
            const S* chosen=nullptr;
            if(preferred>=0)for(const auto& option:options)
                if(static_cast<unsigned char>(option[0])==unsigned(preferred)&&(!chosen||smaller(option,*chosen)))chosen=&option;
            if(!chosen)for(const auto& option:options)if(!chosen||smaller(option,*chosen))chosen=&option;
            raw+=*chosen;
        }
        auto z=deflate9(raw);unsigned mode=z.size()<raw.size()?1:0;S data=mode?std::move(z):raw;
        auto lex=[](V a,V b){return std::lexicographical_compare(a.begin(),a.end(),b.begin(),b.end(),
            [](char x,char y){return static_cast<unsigned char>(x)<static_cast<unsigned char>(y);});};
        bool better=!have||data.size()<best.data.size()||
            (data.size()==best.data.size()&&(mode<best.mode||
             (mode==best.mode&&(lex(data,best.data)||(data==best.data&&lex(raw,best.raw))))));
        if(better){best={mode,std::move(data),std::move(raw)};have=true;}
    }
    return best;
}
}
namespace {
S small_checkpoint_column(const std::vector<U>& values){
    need(!values.empty(),"empty small checkpoint column");
    S best;
    for(U minimum:{U(0),*std::min_element(values.begin(),values.end())}){
        std::vector<U> residual;residual.reserve(values.size());
        for(U v:values)residual.push_back(v-minimum);
        const unsigned width=unsigned(std::bit_width(*std::max_element(residual.begin(),residual.end())));
        need(width<=32,"small checkpoint width");
        S wire(1,char(width|(minimum?128u:0u)));
        if(minimum)put(wire,minimum,4);
        wire+=pack_values(residual,width);
        if(best.empty()||smaller(wire,best))best=std::move(wire);
    }
    return best;
}
}
std::vector<std::vector<std::pair<unsigned,S>>> sparse_entropy_family(V raw,const std::vector<unsigned>& strides){
    need(!raw.empty()&&raw.size()<=max_block&&!strides.empty()&&strides.size()<=3,"sparse source extent");
    for(std::size_t j=0;j<strides.size();++j)
        need((strides[j]==256||strides[j]==1024||strides[j]==4096)&&(!j||strides[j]>strides[j-1]),"sparse stride");
    std::vector<std::vector<std::pair<unsigned,S>>> result(strides.size());
    Cursor c{raw};std::vector<S> keys;std::map<S,unsigned> lookup;std::vector<std::uint16_t> ids;
    while(c.pos<raw.size()){
        S key(c.take(4));auto n=c.le(4);need(n>0&&n<=max_note,"sparse note extent");key.append(c.take(std::size_t(n)));
        auto it=lookup.find(key);
        if(it==lookup.end()){
            if(keys.size()==4096)return result;
            auto id=unsigned(keys.size());keys.push_back(key);it=lookup.emplace(std::move(key),id).first;
        }
        ids.push_back(static_cast<std::uint16_t>(it->second));
    }
    const auto k=keys.size();if(k<2)return result;const bool small=k<=256;
    constexpr unsigned p=16;constexpr U scale=U(1)<<p;
    S dictionary;for(const auto& key:keys){put(dictionary,key.size(),4);dictionary+=key;}
    const auto dr=dictionary.size();auto z=deflate9(dictionary);unsigned dm=0;
    if(z.size()<dictionary.size()){dictionary=std::move(z);dm=1;}
    const auto expected=digest(raw);const auto minimum=strides.front();
    for(unsigned order:small?std::vector<unsigned>{0,1,2,3}:std::vector<unsigned>{1,2}){
        unsigned contexts=1u<<(2*order),mask=contexts-1,h=0;
        std::vector<std::vector<U>> models(contexts,std::vector<U>(k));
        std::vector<unsigned char> histories;histories.reserve(ids.size());
        for(auto s:ids){histories.push_back(static_cast<unsigned char>(h));++models[h][s];h=((h<<2)|(s&3u))&mask;}
        S model;std::vector<std::vector<U>> starts(contexts,std::vector<U>(k+1));
        for(unsigned m=0;m<contexts;++m){
            auto& f=models[m];f=normalize_sparse(f);U active=0;for(auto v:f)if(v)++active;put(model,active,2);
            for(std::size_t j=0;j<k;++j){
                if(f[j]){put(model,j,2);put(model,f[j]-1,2);}
                starts[m][j+1]=starts[m][j]+f[j];
            }
        }
        const auto plain_size=model.size();
        auto compressed=deflate9(model);unsigned raw_mode=0;
        if(compressed.size()<model.size()){model=std::move(compressed);raw_mode=1;}
        auto packed=compact_sparse_models(models,small);
        // Keep both model encodings while sharing the entropy stream.
        // No training or generation replay is repeated for tag52.
        U x=L;S tail;
        for(std::size_t i=ids.size();i>0;){
            --i;auto m=histories[i];auto s=ids[i];auto f=models[m][s];
            need(f>0,"sparse active symbol");
            while(x>=((L>>p)<<8)*f){tail.push_back(char(x&255));x>>=8;}
            x=(x/f)*scale+x%f+starts[m][s];
        }
        S stream;put(stream,x,4);stream.append(tail.rbegin(),tail.rend());
        Cursor bits{stream};x=bits.le(4);h=0;std::vector<HigherPoint> points;
        need(L<=x&&x<L*256,"sparse initial state");points.reserve((ids.size()-1)/minimum);
        for(std::size_t i=0;i<ids.size();++i){
            if(i&&i%minimum==0)points.push_back({x,bits.pos-4,h});
            auto slot=x&(scale-1);const auto& row=starts[h];auto it=std::upper_bound(row.begin(),row.end(),slot);
            need(it!=row.begin()&&it!=row.end(),"sparse slot");
            unsigned s=unsigned(it-row.begin()-1);need(s==ids[i]&&models[h][s]>0,"sparse symbol inverse");
            x=models[h][s]*(x>>p)+slot-row[s];
            while(x<L)x=(x<<8)|bits.le(1);
            h=((h<<2)|(s&3u))&mask;
        }
        need(x==L&&bits.pos==stream.size(),"sparse terminal state");
        const unsigned offset_bits=unsigned(std::bit_width(stream.size()-4));
        for(std::size_t j=0;j<strides.size();++j){
            auto stride=strides[j];const auto n=(ids.size()-1)/stride;
            S index;
            if(small){
                if(n){
                    std::array<std::vector<U>,3> cols;
                    for(auto& col:cols)col.reserve(n);
                    for(std::size_t i=0;i<n;++i){
                        const auto& q=points.at((i+1)*(stride/minimum)-1);
                        cols[0].push_back(q.state);cols[1].push_back(q.offset);cols[2].push_back(q.history);
                    }
                    for(const auto& col:cols)index+=small_checkpoint_column(col);
                }
            }else{
                unsigned used=0,byte=0;
                auto field=[&](U v,unsigned w){
                    for(unsigned bit=0;bit<w;++bit){byte|=unsigned((v>>bit)&1)<<used;
                        if(++used==8){put(index,byte,1);used=0;byte=0;}}
                };
                for(std::size_t i=0;i<n;++i){
                    const auto& q=points.at((i+1)*(stride/minimum)-1);
                    field(q.state,31);field(q.offset,offset_bits);field(q.history,2*order);
                }
                if(used)put(index,byte,1);
            }
            auto build=[&](unsigned tag,unsigned fm,V data,std::size_t fr){
                S wire;put(wire,stride,4);put(wire,ids.size(),4);put(wire,k,2);put(wire,order,1);
                put(wire,fm,1);put(wire,dm,1);put(wire,0,1);put(wire,data.size(),4);put(wire,fr,4);
                put(wire,dictionary.size(),4);put(wire,dr,4);put(wire,stream.size(),4);
                if(wire.size()+data.size()+dictionary.size()+stream.size()+index.size()>max_block)return false;
                wire.append(data);wire+=dictionary;wire+=stream;wire+=index;
                IndexedEntropyView checked(tag,wire,raw.size());checked.verify(expected);
                result[j].emplace_back(tag,std::move(wire));return true;
            };
            if(small)build(53,packed.mode,packed.data,packed.raw.size());
            else if(build(51,raw_mode,model,plain_size))
                build(52,packed.mode,packed.data,packed.raw.size());
        }
    }
    return result;
}
std::vector<std::vector<S>> sparse_wide_candidates(V raw,const std::vector<unsigned>& strides,bool compact){
    auto family=sparse_entropy_family(raw,strides);
    std::vector<std::vector<S>> result(strides.size());
    for(std::size_t j=0;j<family.size();++j)for(auto& candidate:family[j])
        if(candidate.first==(compact?52u:51u))result[j].push_back(std::move(candidate.second));
    return result;
}
}
