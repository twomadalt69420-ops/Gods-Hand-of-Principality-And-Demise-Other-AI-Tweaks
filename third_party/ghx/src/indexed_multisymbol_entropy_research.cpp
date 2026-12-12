#include "ghx/indexed_multisymbol_entropy_research.hpp"
#include "ghx/multisymbol_entropy_research.hpp"
#include "ghx/indexed_entropy_research.hpp"
#include "ghx/codec.hpp"
#include <openssl/evp.h>
#include <algorithm>
#include <array>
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
        IndexedEntropyView checked(45,wire,raw.size());checked.verify(expected);
        result.push_back(std::move(wire));
    }
    return result;
}
}
