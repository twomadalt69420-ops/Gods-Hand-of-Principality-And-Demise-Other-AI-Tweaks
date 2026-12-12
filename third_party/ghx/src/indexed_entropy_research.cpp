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
#include <zlib.h>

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
    need(width<=58&&count<=max_block/9,"packed index bounds");
    auto n=count*width;auto data=c.take((n+7)/8);
    if(n%8)need((static_cast<unsigned char>(data.back())>>(n%8))==0,"index padding");
    return data;
}
U extract(V data,std::size_t i,unsigned width){
    if(!width)return 0;
    auto b=i*width,byte=b/8;unsigned shift=unsigned(b%8),n=(shift+width+7)/8;
    need(byte<=data.size()&&n<=data.size()-byte,"packed index extent");
    // At width 58 and bit offset 7 the field spans nine bytes.
    U value=le(data.substr(byte,std::min<unsigned>(n,8)))>>shift;
    if(n==9){need(shift>0,"packed ninth byte");value|=U(static_cast<unsigned char>(data[byte+8]))<<(64-shift);}
    return value&mask(width);
}
// Exact bounded tag-46 frequency metadata; dictionary and entropy
// bytes remain mapped, not reconstructed into a tag-45 buffer.
std::vector<U> compact_model(Cursor& c,std::size_t k,U scale,const std::vector<U>* previous){
    auto mode=c.get(1);std::vector<U> f(k,1);
    auto infer=[&](){
        U sum=0;
        for(std::size_t j=0;j+1<k;++j){need(f[j]>0&&f[j]<scale-sum,"inferred frequency extent");sum+=f[j];}
        f.back()=scale-sum;
    };
    if(mode==0){
        for(std::size_t j=0;j+1<k;++j)f[j]=c.get(2);
        infer();
    }else if(mode==1){
        auto width=unsigned(c.get(1));need(width<=16,"frequency width");
        auto data=packed(c,k-1,width);
        for(std::size_t j=0;j+1<k;++j)f[j]=1+extract(data,j,width);
        infer();
    }else if(mode==2){
        auto n=c.get(2);need(n<=k,"sparse frequency count");
        I last=-1;
        for(U j=0;j<n;++j){
            auto i=c.get(1),v=c.get(2);
            need(I(i)>last&&i<k&&v>0,"sparse frequency entry");
            f[std::size_t(i)]+=v;last=I(i);
        }
    }else if(mode==3){
        need(previous!=nullptr&&previous->size()==k,"missing previous frequency model");
        f=*previous;
    }else if(mode==4){
        for(std::size_t j=0;j<k;++j)f[j]=scale/k+U(j<scale%k);
    }else if(mode==5){
        auto n=c.get(2);need(n>=1&&n<=k,"frequency vocabulary extent");
        std::vector<U> table;table.reserve(std::size_t(n));
        for(U j=0;j<n;++j){
            auto v=c.get(2);need(v>0&&(table.empty()||v>table.back()),"frequency vocabulary order");
            table.push_back(v);
        }
        auto width=bits(n-1);auto data=packed(c,k,width);
        std::vector<bool> used(std::size_t(n),false);
        for(std::size_t j=0;j<k;++j){
            auto id=extract(data,j,width);need(id<n,"frequency vocabulary ID");
            used[std::size_t(id)]=true;f[j]=table[std::size_t(id)];
        }
        need(std::all_of(used.begin(),used.end(),[](bool v){return v;}),"unused frequency vocabulary");
    }else throw std::runtime_error("unknown frequency mode");
    U sum=0;
    for(auto v:f){need(v>0&&v<scale&&v<=scale-sum,"frequency normalization");sum+=v;}
    need(sum==scale,"frequency normalization sum");
    return f;
}
// Tag 47 dictionary-only inverse. The entropy stream and checkpoints
// remain in the original bounded payload. No whole raw record array.
std::string dictionary_inflate(V data,std::size_t cap){
    need(cap>0&&cap<=max_block&&data.size()<=max_block,"dictionary inflate budget");
    std::string out(cap+1,'\0');z_stream z{};
    need(inflateInit(&z)==Z_OK,"dictionary inflate init");
    z.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));
    z.avail_in=static_cast<uInt>(data.size());
    z.next_out=reinterpret_cast<Bytef*>(out.data());z.avail_out=static_cast<uInt>(out.size());
    auto status=inflate(&z,Z_FINISH);auto n=z.total_out;auto left=z.avail_in;inflateEnd(&z);
    need(status==Z_STREAM_END&&left==0&&n<=cap,"dictionary inflate extent");
    out.resize(n);return out;
}
U dictionary_var(Cursor& c){
    U n=0;
    for(unsigned j=0;j<4;++j){
        auto b=c.get(1);n|=(b&127)<<(7*j);
        if(b<128){need((!j||b)&&n<=max_block,"noncanonical dictionary integer");return n;}
    }
    throw std::runtime_error("oversized dictionary integer");
}
void put32(std::string& out,U value){
    for(unsigned j=0;j<4;++j)out.push_back(char((value>>(8*j))&255));
}
void read_dictionary(Cursor& body,std::vector<V>& keys,std::string& storage,std::size_t expected){
    auto mode=body.get(1),n=body.get(4),stored=body.get(4);
    need(n>=9*keys.size()&&n<=expected&&stored>0&&stored<=body.data.size()-body.pos,"compressed dictionary extent");
    auto data=body.take(std::size_t(stored));
    if(mode==2){storage=dictionary_inflate(data,std::size_t(n));data=storage;}
    else if(mode==1||mode==3){
        std::string temp;
        if(mode==3){temp=dictionary_inflate(data,std::min<std::size_t>(max_block,std::size_t(n)+4*keys.size()));data=temp;}
        Cursor front{data};storage.reserve(std::size_t(n));V previous;
        for(std::size_t j=0;j<keys.size();++j){
            auto prefix=dictionary_var(front),suffix=dictionary_var(front);
            need(prefix<=previous.size()&&suffix<=front.data.size()-front.pos
                &&prefix+suffix>4&&prefix+suffix<=max_note+4,"front-coded key extent");
            need(storage.size()<=n&&4+prefix+suffix<=n-storage.size(),"front-coded dictionary budget");
            auto tail=front.take(std::size_t(suffix));
            // Longest prefix must be used; if either string ends there,
            // no extra comparison is needed.
            if(prefix<previous.size()&&!tail.empty())need(previous[std::size_t(prefix)]!=tail.front(),"noncanonical dictionary prefix");
            auto start=storage.size()+4;
            put32(storage,prefix+suffix);
            if(prefix)storage.append(previous.data(),std::size_t(prefix));
            if(suffix)storage.append(tail.data(),std::size_t(suffix));
            previous=V(storage).substr(start,std::size_t(prefix+suffix));
        }
        need(front.pos==front.data.size(),"trailing front-coded dictionary bytes");
        data=storage;
    }else need(mode==0,"unknown dictionary mode");
    need(data.size()==n,"dictionary raw extent");
    Cursor raw{data};
    for(auto& key:keys){
        auto len=raw.get(4);need(len>4&&len<=max_note+4,"dictionary key extent");
        key=raw.take(std::size_t(len));
    }
    need(raw.pos==data.size(),"trailing dictionary bytes");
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
    std::string dictionary_storage;
    std::vector<std::vector<U>> models,starts;
    std::vector<std::vector<unsigned char>> slots;
    std::vector<std::uint16_t> wide_slots;
    std::vector<std::vector<std::uint16_t>> sparse_slots;
    V stream,index;
    std::vector<Column> columns;
    State initial{};
    bool verified=false;
    Impl(unsigned t,std::string w,std::size_t n):tag(t),owned(std::move(w)),payload(owned),expected(n){parse();}
    Impl(unsigned t,const std::filesystem::path& path,U offset,std::size_t length,std::size_t n)
        :tag(t),mapped(std::make_unique<MappedPayload>(path,offset,length)),payload(mapped->bytes()),expected(n){parse();}
    bool wide()const{return tag==49||tag==50;}
    void parse_wide(){
        Cursor c{payload};p=16;ctx=1;
        constexpr U scale=U(1)<<16;
        stride=std::size_t(c.get(4));rows=std::size_t(c.get(4));
        auto k=c.get(2),fm=c.get(1),dm=c.get(1);
        auto fn=c.get(4),dn=c.get(4),dr=c.get(4),sn=c.get(4);
        need((stride==256||stride==1024||stride==4096)&&k>=257&&k<=4096&&k<=rows&&rows<=expected/9,"wide model header");
        need(fn<=2*(k-1)&&dr>=9*k&&dr<=expected&&dn>0&&dn<=dr&&sn>=4,"wide component extent");
        auto stored_model=c.take(std::size_t(fn));
        auto stored_dictionary=c.take(std::size_t(dn));
        stream=c.take(std::size_t(sn));index=c.rest();
        std::vector<U> f,start;
        if(fm==2){
            need(fn==0,"wide uniform extent");
            for(U j=0;j<k;++j)f.push_back(scale/k+U(j<scale%k));
        }else{
            need(fm==0||fm==1,"wide model mode");
            std::string inflated;
            V model=stored_model;
            if(fm==1){inflated=dictionary_inflate(model,std::size_t(2*(k-1)));model=inflated;}
            need(model.size()==2*(k-1),"wide model extent");
            Cursor m{model};U sum=0;
            for(U j=0;j+1<k;++j){
                auto v=m.get(2);need(v>0&&v<scale-sum,"wide inferred frequency");
                f.push_back(v);sum+=v;
            }
            f.push_back(scale-sum);
        }
        U sum=0;wide_slots.reserve(std::size_t(scale));
        for(U j=0;j<k;++j){
            auto v=f[std::size_t(j)];
            need(v>0&&v<=scale-sum,"wide frequency");
            start.push_back(sum);sum+=v;
            wide_slots.insert(wide_slots.end(),std::size_t(v),static_cast<std::uint16_t>(j));
        }
        need(sum==scale,"wide frequency sum");
        models.push_back(std::move(f));starts.push_back(std::move(start));
        need(dm==0||dm==1,"wide dictionary mode");
        V dictionary=stored_dictionary;
        if(dm==1){dictionary_storage=dictionary_inflate(dictionary,std::size_t(dr));dictionary=dictionary_storage;}
        need(dictionary.size()==dr,"wide dictionary extent");
        Cursor d{dictionary};keys.resize(std::size_t(k));std::unordered_set<V> unique;
        for(auto& key:keys){
            auto n=d.get(4);need(n>4&&n<=max_note+4,"wide key extent");
            key=d.take(std::size_t(n));need(unique.insert(key).second,"duplicate wide key");
        }
        need(d.pos==dictionary.size(),"trailing wide dictionary");
        initial={le(stream.substr(0,4)),4,0};need(L<=initial.x&&initial.x<L*256,"wide initial state");
        count=(rows-1)/stride;
        if(tag==49)need(index.size()==8*count,"wide checkpoint extent");
        else{
            Cursor t{index};
            if(count){
                columns.push_back(column(t,count,L*256-1));
                columns.push_back(column(t,count,stream.size()-4));
            }
            need(t.pos==index.size(),"compact wide checkpoint extent");
        }
    }
    void parse_sparse(){
        Cursor c{payload};p=16;constexpr U scale=U(1)<<16;
        stride=std::size_t(c.get(4));rows=std::size_t(c.get(4));auto k=c.get(2),order=c.get(1);
        auto fm=c.get(1),dm=c.get(1),reserved=c.get(1);
        auto fn=c.get(4),fr=c.get(4),dn=c.get(4),dr=c.get(4),sn=c.get(4);
        need((stride==256||stride==1024||stride==4096)&&(order==1||order==2)&&reserved==0&&
             k>=257&&k<=4096&&k<=rows&&rows<=expected/9,"sparse header");
        ctx=1u<<(2*order);
        need(fm<=1&&dm<=1&&fr>=2*ctx&&fr<=ctx*(2+4*k)&&fn>0&&fn<=fr&&
             dr>=9*k&&dr<=expected&&dn>0&&dn<=dr&&sn>=4,"sparse component extent");
        V model=c.take(std::size_t(fn)),dictionary=c.take(std::size_t(dn));
        stream=c.take(std::size_t(sn));index=c.rest();
        std::string inflated_model;
        if(fm){inflated_model=dictionary_inflate(model,std::size_t(fr));model=inflated_model;}
        need(model.size()==fr,"sparse model extent");
        Cursor m{model};
        for(unsigned context=0;context<ctx;++context){
            auto n=m.get(2);need(n<=k,"sparse active count");
            std::vector<U> f(std::size_t(k),0),start;U last=0,sum=0;
            for(U j=0;j<n;++j){
                auto s=m.get(2),v=m.get(2)+1;
                need(s<k&&(!j||s>last)&&v<=scale-sum,"sparse model entry");
                f[std::size_t(s)]=v;last=s;sum+=v;
            }
            need(sum==(n?scale:0),"sparse normalization");
            std::vector<std::uint16_t> table;table.reserve(std::size_t(sum));sum=0;
            for(std::size_t s=0;s<k;++s){
                start.push_back(sum);sum+=f[s];table.insert(table.end(),std::size_t(f[s]),static_cast<std::uint16_t>(s));
            }
            models.push_back(std::move(f));starts.push_back(std::move(start));sparse_slots.push_back(std::move(table));
        }
        need(m.pos==model.size(),"sparse model tail");
        if(dm){dictionary_storage=dictionary_inflate(dictionary,std::size_t(dr));dictionary=dictionary_storage;}
        need(dictionary.size()==dr,"sparse dictionary extent");
        Cursor d{dictionary};keys.resize(std::size_t(k));std::unordered_set<V> unique;
        for(auto& key:keys){
            auto n=d.get(4);need(n>4&&n<=max_note+4,"sparse key extent");
            key=d.take(std::size_t(n));need(unique.insert(key).second,"duplicate sparse key");
        }
        need(d.pos==dictionary.size(),"sparse dictionary tail");
        initial={le(stream.substr(0,4)),4,0};need(L<=initial.x&&initial.x<L*256,"sparse initial state");
        count=(rows-1)/stride;offset_bits=bits(stream.size()-4);width=31+offset_bits+unsigned(2*order);
        Cursor t{index};packed(t,count,width);need(t.pos==index.size(),"sparse checkpoint extent");
    }
    void parse(){
        need(tag>=43&&tag<=51&&expected>0&&expected<=max_block&&payload.size()>8&&payload.size()<=max_block,"indexed frame extent");
        if(wide()){parse_wide();return;}
        if(tag==51){parse_sparse();return;}
        Cursor outer{payload};stride=std::size_t(outer.get(4));auto body_n=outer.get(4);
        need(stride==256||stride==1024||stride==4096,"index stride");
        Cursor body{outer.take(std::size_t(body_n))};index=outer.rest();
        p=unsigned(body.get(1));ctx=unsigned(body.get(1));rows=std::size_t(body.get(4));
        need((p==12||p==16)&&rows>=2&&rows<=expected/9,"entropy model");
        auto scale=U(1)<<p;
        if(multisymbol()){
            auto k=body.get(2);
            if(tag==48){
                need(ctx==2||(ctx==3&&p==12),"higher-order configuration");
                ctx=1u<<(2*ctx); // header stores order, runtime stores context count
            }else need(ctx==1||ctx==4,"multisymbol context count");
            need(k>=3&&k<=256&&k<=rows,"multisymbol model");
            keys.resize(std::size_t(k));
            for(unsigned m=0;m<ctx;++m){
                std::vector<U> f,start;
                if(tag>=46)f=compact_model(body,std::size_t(k),scale,models.empty()?nullptr:&models.back());
                else for(U j=0;j<k;++j)f.push_back(body.get(2));
                std::vector<unsigned char> table;
                U sum=0;table.reserve(std::size_t(scale));
                for(U j=0;j<k;++j){
                    auto v=f[std::size_t(j)];
                    need(v>0&&v<=scale-sum,"multisymbol frequency");
                    start.push_back(sum);sum+=v;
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
        if(tag>=47)read_dictionary(body,keys,dictionary_storage,expected);
        else for(auto& k:keys){
            auto len=body.get(4);need(len>4&&len<=max_note+4,"dictionary extent");
            k=body.take(std::size_t(len));
        }
        std::unordered_set<V> unique;
        for(auto k:keys)need(unique.insert(k).second,"duplicate dictionary key");
        stream=body.rest();need(stream.size()>=4,"short entropy stream");
        initial={le(stream.substr(0,4)),4,0};need(L<=initial.x&&initial.x<L*256,"initial state");
        count=(rows-1)/stride;Cursor c{index};
        if(tag==43){
            offset_bits=bits(stream.size()-4);width=31+offset_bits+ctx;
            packed(c,count,width);
        }else if(count){
            columns.push_back(column(c,count,L*256-1));
            columns.push_back(column(c,count,stream.size()-4));
            if(multisymbol()?ctx>1:ctx!=0)columns.push_back(column(c,count,multisymbol()?ctx-1:1));
        }
        need(c.pos==index.size(),"trailing index bytes");
    }
    State point(std::size_t i)const{
        need(i<count,"checkpoint ordinal");
        State s{};
        if(tag==49){
            s.x=le(index.substr(8*i,4));s.pos=std::size_t(le(index.substr(8*i+4,4)));
        }else if(tag==43||tag==51){
            auto v=extract(index,i,width);s.x=v&mask(31);
            s.pos=4+std::size_t((v>>31)&mask(offset_bits));
            s.prev=unsigned(v>>(31+offset_bits));
        }else{
            s.x=columns[0].at(i);s.pos=4+std::size_t(columns[1].at(i));
            s.prev=(multisymbol()?ctx>1:ctx!=0)?unsigned(columns[2].at(i)):0;
        }
        need(s.x>=L&&s.x<L*256&&s.pos>=4&&s.pos<=stream.size()&&s.prev<model_count(),"checkpoint bounds");
        return s;
    }
    bool multisymbol()const{return tag>=45&&tag<=51;}
    unsigned model_count()const{return multisymbol()?ctx:ctx+1;}
    unsigned model_for(unsigned prev)const{return prev%model_count();}
    unsigned step(State& s)const{
        auto scale=U(1)<<p,slot=s.x&(scale-1);
        unsigned b;U f,start;
        if(multisymbol()){
            auto m=model_for(s.prev);
            if(tag==51){need(!sparse_slots[m].empty(),"inactive sparse context");b=sparse_slots[m][std::size_t(slot)];}
            else b=wide()?wide_slots[std::size_t(slot)]:slots[m][std::size_t(slot)];
            f=models[m][b];start=starts[m][b];
        }else{
            auto zero=freq[model_for(s.prev)];b=unsigned(slot>=zero);
            f=b?scale-zero:zero;start=b?zero:0;
        }
        s.x=f*(s.x>>p)+slot-start;
        while(s.x<L){need(s.pos<stream.size(),"short entropy renormalization");s.x=(s.x<<8)|static_cast<unsigned char>(stream[s.pos++]);}
        s.prev=(tag==48||tag==51)?((s.prev<<2)|(b&3u))&(ctx-1):b;return b;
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
        if(multisymbol()){
            for(unsigned m=0;m<model_count();++m){
                auto weights=counts[m];U n=std::accumulate(weights.begin(),weights.end(),U(0));
                if(tag==51){
                    std::vector<U> normalized(weights.size()),remainders(weights.size());std::vector<std::size_t> active;
                    if(n){
                        for(std::size_t j=0;j<weights.size();++j)if(weights[j])active.push_back(j);
                        U sum=0;
                        for(auto j:active){auto x=weights[j]*(scale-active.size());normalized[j]=1+x/n;remainders[j]=x%n;sum+=normalized[j];}
                        std::stable_sort(active.begin(),active.end(),[&](auto a,auto b){return remainders[a]>remainders[b];});
                        need(sum<=scale&&scale-sum<=active.size(),"sparse remainder");
                        for(U j=0;j<scale-sum;++j)++normalized[active[std::size_t(j)]];
                    }
                    need(normalized==models[m],"noncanonical sparse model");continue;
                }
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
    unsigned symbol=0;
    for(std::size_t j=0;j<=local;++j)symbol=v.step(s);
    auto k=v.keys[symbol];return {std::uint32_t(le(k.substr(0,4))),k.substr(4)};
}
}
