#include "ghx/strict_envelope.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace ghx::research {
namespace {
using U=std::uint64_t;
using V=std::string_view;
using S=std::string;
constexpr U block=8ull<<20, filtered=block+41+(64ull<<10);
constexpr std::array<U,5> strides={256,1024,4096,16384,65536};
void need(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
unsigned byte(char c){return static_cast<unsigned char>(c);}
void append(S& s,V v,std::size_t limit){
    need(s.size()<=limit&&v.size()<=limit-s.size(),"metadata expansion budget");
    s.append(v);
}
const std::vector<unsigned>& codes(){
    static const auto list=[]{
        std::vector<unsigned> r;
        for(unsigned i=1;i<32;++i)if(i!=9&&i!=10&&i!=13)r.push_back(i);
        return r;
    }();
    return list;
}
const std::vector<S>& syntax(){
    static const auto list=[]{
        std::vector<S> r={"{\x01{","{\x04true","{\x04" "false",",\x04true",",\x04" "false",
            ",\x03[]","{\x03[]",",\x02[","{\x02[","]}}","\x01\"",
            ",\x17[]",",\x17[","},","[]"," \":["," \":"};
        // The last two tokens have no leading space.
        r[15]="\":[";r[16]="\":";
        for(auto c:codes())for(char p:{',','{'}){S s(1,p);s.push_back(char(c));r.push_back(s);}
        return r;
    }();
    return list;
}
const std::vector<S>& keys(){
    static const auto list=[]{
        std::vector<S> r;
        for(auto name:{"song","notes","sectionNotes","mustHitSection","bpm","keyCount","lengthInSteps",
            "sectionBeats","typeOfSection","changeBPM","altAnim","gfSection","player1","player2",
            "gfVersion","speed","stage","validScore","needsVoices","events","arrowSkin","splashSkin",
            "offset","mania","length","artist","difficulty","format"})
            r.push_back(S("\"")+name+"\":");
        return r;
    }();
    return list;
}
// Compare canonical re-encoding incrementally: no second expanded buffer.
void expect(V wire,std::size_t& pos,V part){
    need(pos<=wire.size()&&part.size()<=wire.size()-pos&&wire.substr(pos,part.size())==part,
         "noncanonical metadata encoding");pos+=part.size();
}
void expect_byte(V wire,std::size_t& pos,unsigned c){
    need(pos<wire.size()&&byte(wire[pos])==c,"noncanonical metadata encoding");++pos;
}
// The Python regex uses first matching alternative, not longest match.
// A byte trie preserves the table's precedence while ordinary bytes
// require one failed edge lookup, rather than a scan of all 73 tokens.
struct SyntaxNode {
    std::array<std::uint16_t,256> next{};
    std::size_t token=std::numeric_limits<std::size_t>::max();
};
const std::vector<SyntaxNode>& syntax_trie(){
    static const auto trie=[]{
        std::vector<SyntaxNode> nodes(1);
        const auto& table=syntax();
        for(std::size_t i=0;i<table.size();++i){
            std::uint16_t node=0;
            for(char c:table[i]){
                auto edge=nodes[node].next[byte(c)];
                if(!edge){
                    need(nodes.size()<=std::numeric_limits<std::uint16_t>::max(),"syntax trie extent");
                    edge=static_cast<std::uint16_t>(nodes.size());
                    nodes[node].next[byte(c)]=edge;
                    nodes.emplace_back();
                }
                node=edge;
            }
            nodes[node].token=std::min(nodes[node].token,i);
        }
        return nodes;
    }();
    return trie;
}
void verify_syntax(V plain,V wire){
    const auto& table=syntax();
    const auto& trie=syntax_trie();
    std::size_t at=0,pos=0;
    while(at<plain.size()){
        std::size_t best=table.size();
        std::uint16_t node=0;
        for(std::size_t j=at;j<plain.size();++j){
            node=trie[node].next[byte(plain[j])];
            if(!node)break;
            best=std::min(best,trie[node].token);
        }
        if(best<table.size()){
            expect_byte(wire,pos,unsigned(128+best));at+=table[best].size();continue;
        }
        unsigned c=byte(plain[at++]);need(c!=0,"NUL in tokenized metadata");
        if(c>=128)expect_byte(wire,pos,0);
        expect_byte(wire,pos,c);
    }
    need(pos==wire.size(),"trailing metadata syntax");
}
void verify_keys(V plain,V wire){
    std::size_t at=0,pos=0;
    while(at<plain.size()){
        bool found=false;
        if(plain[at]=='"'&&(at==0||plain[at-1]!='\\')){
            for(std::size_t i=0;i<keys().size();++i){
                const auto& key=keys()[i];
                if(plain.substr(at,key.size())==key){
                    expect_byte(wire,pos,codes()[i]);at+=key.size();found=true;break;
                }
            }
        }
        if(!found){expect(wire,pos,plain.substr(at,1));++at;}
    }
    need(pos==wire.size(),"trailing metadata key bytes");
}
U var(V s,std::size_t& p){
    U n=0;
    for(unsigned i=0;i<10;++i){
        need(p<s.size(),"truncated frame varint");unsigned b=byte(s[p++]);
        need(i!=9||b<=1,"frame varint overflow");n|=U(b&127)<<(7*i);
        if(!(b&128)){need(!i||b,"nonminimal frame varint");return n;}
    }
    throw std::runtime_error("frame varint overflow");
}
void put(S& s,U n){while(n>=128){s.push_back(char((n&127)|128));n>>=7;}s.push_back(char(n));}
}
V10TransportHeader parse_v10_transport_header(V header){
    need(header.size()==38&&header.substr(0,5)==V("GHXS\x0a",5),"GHXS v10 header extent or magic");
    const unsigned flags=byte(header[5]);
    const unsigned stride=flags&3, mode=(flags>>5)&6;
    const bool paired=(flags&32)!=0, layered=(flags&8)!=0, decimal=(flags&16)!=0;
    need(stride<3&&(!paired||decimal),"GHXS v10 header flags");
    const unsigned projection=paired?(layered?10:9):(decimal?(layered?8:7):(layered?5:4));
    return {unsigned(strides[stride]),mode,projection,(flags&4)!=0,paired,layered,S(header.substr(6,32))};
}
S expand_v10_syntax(V wire,std::size_t limit){
    need(!wire.empty()&&wire.size()/2+wire.size()%2<=limit,"compact metadata extent");
    S plain;plain.reserve(std::min(limit,wire.size()));
    for(std::size_t i=0;i<wire.size();){
        unsigned c=byte(wire[i++]);
        if(c>=128){
            need(c-128<syntax().size(),"unknown metadata syntax");append(plain,syntax()[c-128],limit);
        }else{
            if(!c){need(i<wire.size()&&byte(wire[i])>=128,"metadata UTF-8 escape");c=byte(wire[i++]);}
            need(plain.size()<limit,"expanded metadata syntax");plain.push_back(char(c));
        }
    }
    verify_syntax(plain,wire);return plain;
}
S expand_v10_metadata(V wire,std::size_t limit){
    S tokenized=expand_v10_syntax(wire,limit);
    S chart;chart.reserve(tokenized.size());
    for(char raw:tokenized){
        unsigned c=byte(raw);
        if(c<32&&c!=9&&c!=10&&c!=13){
            auto it=std::find(codes().begin(),codes().end(),c);
            need(it!=codes().end(),"unknown metadata token");
            append(chart,keys()[std::size_t(it-codes().begin())],limit);
        }else{
            need(chart.size()<limit,"expanded metadata extent");chart.push_back(raw);
        }
    }
    verify_keys(chart,tokenized);return chart;
}
S expand_v10_frame(V wire,bool paired){
    need(!wire.empty()&&wire.size()<=filtered-32,"compact GHE6 projection");
    unsigned flags=byte(wire[0]);
    if(flags==54||flags==55)return S(wire);
    unsigned step=flags&7;
    need(flags<128&&step<strides.size()&&(!(flags&64)||(paired&&!(flags&32))),"compact GHE6 flags");
    std::size_t pos=1;U rows=var(wire,pos),raw=var(wire,pos),k=rows,dr=raw;
    if(!(flags&8)){k=var(wire,pos);dr=var(wire,pos);need(k!=rows||dr!=raw,"redundant compact dictionary fields");}
    need(rows>0&&rows<=raw/9&&raw<=block&&k>0&&k<=std::min<U>(rows,4096)&&9*k<=dr&&dr<=raw,"compact GHE6 extent");
    unsigned mode=0;U dn=dr;
    if(flags&32){need(pos<wire.size(),"compact dictionary mode");mode=byte(wire[pos++]);need(mode!=0,"compact dictionary mode");dn=var(wire,pos);}
    unsigned width=1;for(U n=(k-1)>>1;n;n>>=1)++width;
    U literal=(rows+strides[step]-1)/strides[step]+(rows*width+7)/8;
    U sn=literal;
    if(!(flags&16)){sn=var(wire,pos);need(sn!=literal,"redundant compact page size");}
    need(dn>0&&dn<=dr&&sn>=2&&sn<=block,"compact GHE6 extent");
    S out(1,char(56));put(out,rows);put(out,raw);out+="GHE6";
    out.push_back(char(mode));out.push_back(char(step));
    for(U n:{k,rows,dr,dn,sn})put(out,n);
    need(sn<wire.size()-pos&&out.size()<=filtered-32&&wire.size()-pos<=filtered-32-out.size(),"compact GHE6 payload");
    out.append(wire.substr(pos));return out;
}
}
