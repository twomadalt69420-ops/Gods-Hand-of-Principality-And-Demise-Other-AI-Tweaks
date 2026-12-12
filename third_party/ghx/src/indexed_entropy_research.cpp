#include "ghx/indexed_entropy_research.hpp"
#include "ghx/codec.hpp"
#include "ghx/mapped_payload_research.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <numeric>
#include <unordered_set>
#include <stdexcept>
#include <vector>
#include <openssl/evp.h>

namespace ghx::research {
namespace {
using U=std::uint64_t;
using I=std::int64_t;
using V=std::string_view;
constexpr U L=U(1)<<23;
void need(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
U le(V s){
    need(s.size()<=8,"integer extent");
    U v=0;for(std::size_t i=0;i<s.size();++i)v|=U(static_cast<unsigned char>(s[i]))<<(8*i);
    return v;
}
I signed64(U v){return v<=U(std::numeric_limits<I>::max())?I(v):-1-I(~v);}
I signed32(U v){return v<=0x7fffffffu?I(v):I(v)-I(U(1)<<32);}
unsigned bits(U v){unsigned n=0;while(v){++n;v>>=1;}return n;}
U mask(unsigned n){need(n<64,"bit width");return (U(1)<<n)-1;}
struct Cursor{
    V data;std::size_t pos=0;
    V take(std::size_t n){need(n<=data.size()-pos,"short indexed extent");auto s=data.substr(pos,n);pos+=n;return s;}
    U get(unsigned n){return le(take(n));}
    V rest(){return take(data.size()-pos);}
};
V packed(Cursor& c,std::size_t count,unsigned width){
    need(width<=55&&count<=max_block/9,"packed index bounds");
    auto n=count*width;auto data=c.take((n+7)/8);
    if(n%8)need((static_cast<unsigned char>(data.back())>>(n%8))==0,"index padding");
    return data;
}
U extract(V data,std::size_t i,unsigned width){
    if(!width)return 0;
    auto b=i*width,byte=b/8;unsigned shift=unsigned(b%8),n=(shift+width+7)/8;
    need(byte<=data.size()&&n<=data.size()-byte,"packed index extent");
    return (le(data.substr(byte,n))>>shift)&mask(width);
}
struct Column{
    unsigned mode=0,width=0;
    I intercept=0,slope=0;
    U limit=0;
    std::vector<U> table;
    V data;
    U at(std::size_t i)const{
        U v=extract(data,i,width);
        if(mode==3){need(v<table.size(),"index dictionary ID");v=table[std::size_t(v)];}
        else {
            // Legitimate models cannot exceed this bound: <=3640 points
            // and signed 32-bit slope, with u32 column values.
            auto value=intercept+I(i)*slope+I(v);
            need(value>=0,"negative index value");v=U(value);
        }
        need(v<=limit,"index value bound");return v;
    }
};
Column column(Cursor& c,std::size_t count,U limit){
    Column v;v.limit=limit;v.mode=unsigned(c.get(1));v.width=unsigned(c.get(1));
    need(v.mode<=3&&v.width<=32,"invalid column header");
    if(v.mode==1){v.intercept=I(c.get(4));need(U(v.intercept)<=limit,"minimum bound");}
    if(v.mode==2){
        v.intercept=signed64(c.get(8));v.slope=signed32(c.get(4));
        need(v.intercept>=-(I(1)<<48)&&v.intercept<=(I(1)<<48),"affine intercept bound");
    }
    if(v.mode==3){
        auto n=c.get(2);need(n>=1&&n<=std::min<std::size_t>(count,256)&&v.width==bits(n-1),"dictionary header");
        for(U j=0;j<n;++j){auto value=c.get(4);need(value<=limit&&(v.table.empty()||value>v.table.back()),"dictionary order");v.table.push_back(value);}
    }
    v.data=packed(c,count,v.width);return v;
}
struct State{U x;std::size_t pos;unsigned prev;};
}

struct IndexedEntropyView::Impl {
    unsigned tag,p,ctx,width=0,offset_bits=0;
    std::string owned;
    std::unique_ptr<MappedPayload> mapped;
    V payload;
    std::size_t expected,rows=0,stride=0,count=0;
    std::array<U,2> freq{};
    std::vector<V> keys;
    std::vector<std::vector<U>> models,starts;
    std::vector<std::vector<unsigned char>> slots;
    V stream,index;
    std::vector<Column> columns;
    State initial{};
    bool verified=false;
    Impl(unsigned t,std::string w,std::size_t n):tag(t),owned(std::move(w)),payload(owned),expected(n){parse();}
    Impl(unsigned t,const std::filesystem::path& path,U offset,std::size_t length,std::size_t n)
        :tag(t),mapped(std::make_unique<MappedPayload>(path,offset,length)),payload(mapped->bytes()),expected(n){parse();}
    void parse(){
        need((tag==43||tag==44||tag==45)&&expected>0&&expected<=max_block&&payload.size()>8&&payload.size()<=max_block,"indexed frame extent");
        Cursor outer{payload};stride=std::size_t(outer.get(4));auto body_n=outer.get(4);
        need(stride==256||stride==1024||stride==4096,"index stride");
        Cursor body{outer.take(std::size_t(body_n))};index=outer.rest();
        p=unsigned(body.get(1));ctx=unsigned(body.get(1));rows=std::size_t(body.get(4));
        need((p==12||p==16)&&rows>=2&&rows<=expected/9,"entropy model");
        auto scale=U(1)<<p;
        if(tag==45){
            auto k=body.get(2);
            need((ctx==1||ctx==4)&&k>=3&&k<=256&&k<=rows,"multisymbol model");
            keys.resize(std::size_t(k));
            for(unsigned m=0;m<ctx;++m){
                std::vector<U> f,start;
                std::vector<unsigned char> table;
                U sum=0;table.reserve(std::size_t(scale));
                for(U j=0;j<k;++j){
                    auto v=body.get(2);
                    need(v>0&&v<=scale-sum,"multisymbol frequency");
                    start.push_back(sum);sum+=v;f.push_back(v);
                    table.insert(table.end(),std::size_t(v),static_cast<unsigned char>(j));
                }
                need(sum==scale,"multisymbol frequency sum");
                models.push_back(std::move(f));starts.push_back(std::move(start));slots.push_back(std::move(table));
            }
        }else{
            freq={body.get(2),body.get(2)};
            need(ctx<=1&&freq[0]>0&&freq[0]<scale&&freq[1]>0&&freq[1]<scale&&(ctx||freq[0]==freq[1]),"entropy frequencies");
            keys.resize(2);
        }
        std::unordered_set<V> unique;
        for(auto& k:keys){
            auto len=body.get(4);need(len>4&&len<=max_note+4,"dictionary extent");
            k=body.take(std::size_t(len));need(unique.insert(k).second,"duplicate dictionary key");
        }
        stream=body.rest();need(stream.size()>=4,"short entropy stream");
        initial={le(stream.substr(0,4)),4,0};need(L<=initial.x&&initial.x<L*256,"initial state");
        count=(rows-1)/stride;Cursor c{index};
        if(tag==43){
            offset_bits=bits(stream.size()-4);width=31+offset_bits+ctx;
            packed(c,count,width);
        }else if(count){
            columns.push_back(column(c,count,L*256-1));
            columns.push_back(column(c,count,stream.size()-4));
            if(tag==45?ctx>1:ctx!=0)columns.push_back(column(c,count,tag==45?ctx-1:1));
        }
        need(c.pos==index.size(),"trailing index bytes");
    }
    State point(std::size_t i)const{
        need(i<count,"checkpoint ordinal");
        State s{};
        if(tag==43){
            auto v=extract(index,i,width);s.x=v&mask(31);
            s.pos=4+std::size_t((v>>31)&mask(offset_bits));
            s.prev=unsigned(v>>(31+offset_bits));
        }else{
            s.x=columns[0].at(i);s.pos=4+std::size_t(columns[1].at(i));
            s.prev=(tag==45?ctx>1:ctx!=0)?unsigned(columns[2].at(i)):0;
        }
        need(s.x>=L&&s.x<L*256&&s.pos>=4&&s.pos<=stream.size()&&s.prev<model_count(),"checkpoint bounds");
        return s;
    }
    unsigned model_count()const{return tag==45?ctx:ctx+1;}
    unsigned model_for(unsigned prev)const{return prev%model_count();}
    unsigned step(State& s)const{
        auto scale=U(1)<<p,slot=s.x&(scale-1);
        unsigned b;U f,start;
        if(tag==45){
            auto m=model_for(s.prev);b=slots[m][std::size_t(slot)];
            f=models[m][b];start=starts[m][b];
        }else{
            auto zero=freq[model_for(s.prev)];b=unsigned(slot>=zero);
            f=b?scale-zero:zero;start=b?zero:0;
        }
        s.x=f*(s.x>>p)+slot-start;
        while(s.x<L){need(s.pos<stream.size(),"short entropy renormalization");s.x=(s.x<<8)|static_cast<unsigned char>(stream[s.pos++]);}
        s.prev=b;return b;
    }
    void verify(V digest,const IndexedEntropyView::Visitor& visitor){
        verified=false;need(digest.size()==32,"expected digest extent");
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> md(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        need(bool(md)&&EVP_DigestInit_ex(md.get(),EVP_sha256(),nullptr)==1,"digest init");
        auto hash=[&](V bytes){need(EVP_DigestUpdate(md.get(),bytes.data(),bytes.size())==1,"digest update");};
        State s=initial;std::vector<std::vector<U>> counts(model_count(),std::vector<U>(keys.size()));
        std::vector<bool> seen(keys.size(),false);std::size_t distinct=0,size=0;
        for(std::size_t i=0;i<rows;++i){
            if(i&&i%stride==0){
                auto q=point(i/stride-1);
                need(q.x==s.x&&q.pos==s.pos&&q.prev==model_for(s.prev),"checkpoint mismatch");
            }
            auto model=model_for(s.prev);unsigned b=step(s);
            if(!seen[b]){need(b==distinct,"noncanonical first key");seen[b]=true;++distinct;}
            ++counts[model][b];
            auto k=keys[b];auto note=k.substr(4);
            need(size<=expected&&8+note.size()<=expected-size,"decoded budget");
            size+=8+note.size();
            std::array<char,4> length{};for(unsigned j=0;j<4;++j)length[j]=char((note.size()>>(8*j))&255);
            hash(k.substr(0,4));hash(V(length.data(),length.size()));hash(note);
            if(visitor)visitor({std::uint32_t(le(k.substr(0,4))),note});
        }
        need(s.x==L&&s.pos==stream.size()&&size==expected&&distinct==keys.size(),"entropy termination");
        auto scale=U(1)<<p;
        if(tag==45){
            for(unsigned m=0;m<model_count();++m){
                auto weights=counts[m];U n=std::accumulate(weights.begin(),weights.end(),U(0));
                if(!n){std::fill(weights.begin(),weights.end(),U(1));n=weights.size();}
                auto remaining=scale-weights.size();
                std::vector<U> normalized(weights.size()),remainders(weights.size());
                std::vector<std::size_t> order(weights.size());
                U sum=0;
                for(std::size_t j=0;j<weights.size();++j){
                    auto product=weights[j]*remaining;
                    normalized[j]=1+product/n;remainders[j]=product%n;sum+=normalized[j];order[j]=j;
                }
                std::stable_sort(order.begin(),order.end(),[&](auto a,auto b){return remainders[a]>remainders[b];});
                need(sum<=scale&&scale-sum<=order.size(),"normalization remainder");
                for(U j=0;j<scale-sum;++j)++normalized[order[std::size_t(j)]];
                need(normalized==models[m],"noncanonical multisymbol model");
            }
        }else{
            auto quant=[&](const std::vector<U>& c){U n=c[0]+c[1];return n?std::max<U>(1,std::min<U>(scale-1,(c[0]*scale+n/2)/n)):scale/2;};
            need(freq[0]==quant(counts[0])&&freq[1]==(ctx?quant(counts[1]):freq[0]),"noncanonical model");
        }
        std::array<unsigned char,EVP_MAX_MD_SIZE> result{};unsigned len=0;
        need(EVP_DigestFinal_ex(md.get(),result.data(),&len)==1&&len==32,"digest final");
        need(V(reinterpret_cast<const char*>(result.data()),len)==digest,"raw record digest mismatch");
        verified=true;
    }
};
IndexedEntropyView::IndexedEntropyView(unsigned tag,std::string payload,std::size_t expected)
    :impl_(std::make_unique<Impl>(tag,std::move(payload),expected)){}
IndexedEntropyView::IndexedEntropyView(unsigned tag,const std::filesystem::path& path,U offset,
                                      std::size_t length,std::size_t expected)
    :impl_(std::make_unique<Impl>(tag,path,offset,length,expected)){}
IndexedEntropyView::~IndexedEntropyView()=default;
void IndexedEntropyView::verify(V digest,const Visitor& visitor){impl_->verify(digest,visitor);}
void IndexedEntropyView::verify_multisymbol_family(const std::vector<std::string>& payloads,
        std::size_t expected,V digest){
    need(!payloads.empty()&&payloads.size()<=3&&expected>0&&expected<=max_block&&digest.size()==32,
         "multisymbol family extent");
    std::unique_ptr<IndexedEntropyView> reference;
    V reference_body;std::size_t previous_stride=0;
    for(const auto& payload:payloads){
        if(payload.empty())continue;
        IndexedEntropyView view(45,payload,expected);
        auto& v=*view.impl_;
        need(v.stride>previous_stride,"multisymbol family stride order");
        previous_stride=v.stride;
        Cursor c{v.payload};(void)c.get(4);auto size=c.get(4);auto body=c.take(std::size_t(size));
        if(!reference){
            view.verify(digest);
            // Keep a separately owned, fully verified reference. Moving the
            // implementation preserves the lifetime of every string view.
            reference=std::unique_ptr<IndexedEntropyView>(new IndexedEntropyView(45,payload,expected));
            reference->impl_.swap(view.impl_);
            Cursor r{reference->impl_->payload};(void)r.get(4);auto n=r.get(4);reference_body=r.take(std::size_t(n));
        }else{
            const auto& r=*reference->impl_;
            need(body==reference_body&&v.rows==r.rows&&v.stride%r.stride==0,"multisymbol family model mismatch");
            for(std::size_t j=0;j<v.count;++j){
                const auto actual=v.point(j);
                const auto wanted=r.point((j+1)*(v.stride/r.stride)-1);
                need(actual.x==wanted.x&&actual.pos==wanted.pos&&actual.prev==wanted.prev,
                     "multisymbol family checkpoint mismatch");
            }
        }
    }
}
void IndexedEntropyView::accept_authenticated_frame(){impl_->verified=true;}
std::size_t IndexedEntropyView::rows()const{return impl_->rows;}
std::size_t IndexedEntropyView::stride()const{return impl_->stride;}
IndexedEntropyView::Record IndexedEntropyView::record_at(std::size_t i)const{
    const auto& v=*impl_;need(v.verified&&i<v.rows,"unverified or invalid ordinal");
    auto page=i/v.stride,local=i%v.stride;State s=page?v.point(page-1):v.initial;
    for(std::size_t j=0;j<=local;++j)v.step(s);
    auto k=v.keys[s.prev];return {std::uint32_t(le(k.substr(0,4))),k.substr(4)};
}
}
