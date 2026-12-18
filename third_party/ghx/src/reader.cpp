#include "ghx/reader.hpp"
#include "ghx/codec.hpp"
#include "ghx/temporal.hpp"
#include <openssl/evp.h>
#include <memory>
#include <algorithm>
#include <deque>
#include <future>
#include "limits.hpp"
#include "worker_pool.hpp"
#ifndef GH_GHX_PORTABLE_READER
#include <rapidjson/reader.h>
#include <rapidjson/memorystream.h>
#endif
#include <openssl/sha.h>
#include <array>
#include <charconv>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>
#include <zlib.h>

namespace ghx {
namespace {
using U=std::uint64_t;
using V=std::string_view;
void check(bool ok,const char* msg) { if(!ok) throw std::runtime_error(msg); }
U le(V data,std::size_t offset,unsigned n) {
    check(offset<=data.size() && n<=data.size()-offset,"short integer");
    U x=0; for(unsigned i=0;i<n;++i) x|=U(static_cast<unsigned char>(data[offset+i]))<<(8*i);
    return x;
}
std::string read(std::ifstream& f,U bytes) {
    const auto n=limits::checked_read_size(bytes);
    std::string result(n,'\0');
    check(bool(f.read(result.data(),static_cast<std::streamsize>(n))),"truncated file");
    return result;
}
void seek(std::ifstream& f,U pos) {
    check(pos<=U(std::numeric_limits<std::streamoff>::max()),"file offset exceeds native range");
    f.clear(); f.seekg(static_cast<std::streamoff>(pos),std::ios::beg);
    check(bool(f),"seek failed");
}
void hash(V data,V expected) {
    std::array<unsigned char,SHA256_DIGEST_LENGTH> digest{};
    check(expected.size()==digest.size(),"invalid hash length");
    check(SHA256(reinterpret_cast<const unsigned char*>(data.data()),data.size(),digest.data())!=nullptr,
          "SHA-256 failure");
    check(V(reinterpret_cast<const char*>(digest.data()),digest.size())==expected,"SHA-256 mismatch");
}
struct Node {
    enum Type { Null, Boolean, String, Number, Array, Object } type=Null;
    std::string text;
    std::vector<Node> array;
    std::map<std::string,Node> object;
    const Node& at(const char* key) const {
        check(type==Object,"expected JSON object");
        auto it=object.find(key); check(it!=object.end(),"missing JSON key"); return it->second;
    }
};
#ifndef GH_GHX_PORTABLE_READER
struct Handler : rapidjson::BaseReaderHandler<rapidjson::UTF8<>,Handler> {
    struct Frame { Node node; std::string key; bool has_key=false; };
    std::vector<Frame> stack;
    Node root;
    bool got_root=false;
    std::size_t nodes=0,max_nodes=4000000;
    bool put(Node node) {
        if(nodes>=max_nodes || ++nodes>max_nodes) return false;
        if(stack.empty()) {
            if(got_root) return false;
            root=std::move(node); got_root=true; return true;
        }
        auto& f=stack.back();
        if(f.node.type==Node::Array) { f.node.array.push_back(std::move(node)); return true; }
        if(!f.has_key) return false;
        f.has_key=false;
        return f.node.object.emplace(std::move(f.key),std::move(node)).second;
    }
    bool Null() { return put(Node{}); }
    bool Bool(bool value) { Node n; n.type=Node::Boolean; n.text=value?"true":"false"; return put(std::move(n)); }
    bool String(const char* s,rapidjson::SizeType n,bool) {
        Node v; v.type=Node::String; v.text.assign(s,n); return put(std::move(v));
    }
    bool RawNumber(const char* s,rapidjson::SizeType n,bool) {
        Node v; v.type=Node::Number; v.text.assign(s,n); return put(std::move(v));
    }
    bool Int(int) { return false; }
    bool Uint(unsigned) { return false; }
    bool Int64(std::int64_t) { return false; }
    bool Uint64(std::uint64_t) { return false; }
    bool Double(double) { return false; }
    bool start(Node::Type type) {
        if(stack.size()>=128) return false;
        Frame f; f.node.type=type; stack.push_back(std::move(f)); return true;
    }
    bool StartObject() { return start(Node::Object); }
    bool StartArray() { return start(Node::Array); }
    bool Key(const char* s,rapidjson::SizeType n,bool) {
        if(stack.empty() || stack.back().has_key || stack.back().node.type!=Node::Object) return false;
        auto& f=stack.back(); f.key.assign(s,n); f.has_key=true;
        return f.node.object.find(f.key)==f.node.object.end();
    }
    bool end(Node::Type type) {
        if(stack.empty() || stack.back().node.type!=type || stack.back().has_key) return false;
        Node v=std::move(stack.back().node); stack.pop_back(); return put(std::move(v));
    }
    bool EndObject(rapidjson::SizeType) { return end(Node::Object); }
    bool EndArray(rapidjson::SizeType) { return end(Node::Array); }
};
#endif
class LexicalParser {
    V data;std::size_t pos=0,nodes=0,budget;
    char peek() const {return pos<data.size()?data[pos]:'\0';}
    static bool digit(char ch){return ch>='0' && ch<='9';}
    void space(){while(peek()==' ' || peek()=='\t' || peek()=='\r' || peek()=='\n')++pos;}
    void expect(char ch){space();check(peek()==ch,"invalid JSON punctuation");++pos;}
#ifdef GH_GHX_PORTABLE_READER
    // Upstream 2.8.0 strict UTF-8 and surrogate handling for builds without RapidJSON.
    unsigned hex4(){
        check(data.size()-pos>=4,"truncated JSON escape");
        unsigned v=0;
        for(int i=0;i<4;++i){
            const char ch=data[pos++];v<<=4;
            if(ch>='0' && ch<='9')v|=unsigned(ch-'0');
            else if(ch>='a' && ch<='f')v|=unsigned(ch-'a'+10);
            else if(ch>='A' && ch<='F')v|=unsigned(ch-'A'+10);
            else throw std::runtime_error("invalid JSON escape");
        }
        return v;
    }
    static void utf8(std::string& out,unsigned cp){
        if(cp<0x80)out.push_back(char(cp));
        else if(cp<0x800){out.push_back(char(0xC0|cp>>6));out.push_back(char(0x80|(cp&0x3F)));}
        else if(cp<0x10000){out.push_back(char(0xE0|cp>>12));out.push_back(char(0x80|(cp>>6&0x3F)));out.push_back(char(0x80|(cp&0x3F)));}
        else{out.push_back(char(0xF0|cp>>18));out.push_back(char(0x80|(cp>>12&0x3F)));out.push_back(char(0x80|(cp>>6&0x3F)));out.push_back(char(0x80|(cp&0x3F)));}
    }
    std::string string(){
        space();expect('"');
        std::string out;
        while(true){
            check(pos<data.size(),"unterminated JSON string");
            const auto ch=static_cast<unsigned char>(data[pos]);
            if(ch=='"'){++pos;return out;}
            check(ch>=32,"invalid JSON string control");
            if(ch=='\\'){
                ++pos;check(pos<data.size(),"truncated JSON escape");
                switch(data[pos++]){
                case '"':out.push_back('"');break;
                case '\\':out.push_back('\\');break;
                case '/':out.push_back('/');break;
                case 'b':out.push_back('\b');break;
                case 'f':out.push_back('\f');break;
                case 'n':out.push_back('\n');break;
                case 'r':out.push_back('\r');break;
                case 't':out.push_back('\t');break;
                case 'u':{
                    unsigned cp=hex4();
                    if(cp>=0xD800 && cp<=0xDBFF){
                        check(data.size()-pos>=2 && data[pos]=='\\' && data[pos+1]=='u',"invalid JSON surrogate");
                        pos+=2;const unsigned low=hex4();
                        check(low>=0xDC00 && low<=0xDFFF,"invalid JSON surrogate");
                        cp=0x10000+((cp-0xD800)<<10)+(low-0xDC00);
                    }else check(cp<0xDC00 || cp>0xDFFF,"invalid JSON surrogate");
                    utf8(out,cp);break;
                }
                default:throw std::runtime_error("invalid JSON escape");
                }
                continue;
            }
            if(ch<0x80){out.push_back(char(ch));++pos;continue;}
            // Strict UTF-8 (RFC 3629): no overlongs, surrogates or code points past U+10FFFF.
            unsigned n=0,lo=0x80,hi=0xBF;
            if(ch>=0xC2 && ch<=0xDF)n=1;
            else if(ch>=0xE0 && ch<=0xEF){n=2;if(ch==0xE0)lo=0xA0;if(ch==0xED)hi=0x9F;}
            else if(ch>=0xF0 && ch<=0xF4){n=3;if(ch==0xF0)lo=0x90;if(ch==0xF4)hi=0x8F;}
            else throw std::runtime_error("invalid JSON string encoding");
            check(data.size()-pos>n,"invalid JSON string encoding");
            for(unsigned i=1;i<=n;++i){
                const auto c=static_cast<unsigned char>(data[pos+i]);
                check(c>=(i==1?lo:0x80) && c<=(i==1?hi:0xBF),"invalid JSON string encoding");
            }
            out.append(data.substr(pos,n+1));pos+=n+1;
        }
    }
#else
    std::string string(){
        space();auto start=pos;expect('"');
        while(true){
            check(pos<data.size(),"unterminated JSON string");
            auto ch=static_cast<unsigned char>(data[pos++]);
            check(ch>=32,"invalid JSON string control");
            if(ch=='"')break;
            if(ch=='\\'){check(pos<data.size(),"truncated JSON escape");++pos;}
        }
        auto token=data.substr(start,pos-start);
        rapidjson::MemoryStream stream(token.data(),token.size());
        rapidjson::Reader reader;Handler h;h.max_nodes=1;
        check(bool(reader.Parse<rapidjson::kParseValidateEncodingFlag>(stream,h)) &&
              stream.Tell()==token.size() && h.got_root && h.root.type==Node::String,
              "invalid JSON string encoding");
        return std::move(h.root.text);
    }
#endif
    void literal(V token){
        check(data.substr(pos,token.size())==token,"invalid JSON literal");pos+=token.size();
    }
    Node value(unsigned depth){
        space();check(depth<=128 && nodes<budget,"JSON resource limit");++nodes;
        Node result;char ch=peek();
        if(ch=='[' || ch=='{'){
            check(depth<128,"JSON depth exceeds limit");
            const bool object=ch=='{';char end=object?'}':']';++pos;
            result.type=object?Node::Object:Node::Array;
            space();if(peek()==end){++pos;return result;}
            while(true){
                if(object){
                    auto key=string();expect(':');auto member=value(depth+1);
                    check(result.object.emplace(std::move(key),std::move(member)).second,"duplicate JSON key");
                }else result.array.push_back(value(depth+1));
                space();if(peek()==end){++pos;return result;}expect(',');
            }
        }
        if(ch=='"'){result.type=Node::String;result.text=string();return result;}
        if(ch=='n'){literal("null");return result;}
        if(ch=='t' || ch=='f'){result.type=Node::Boolean;result.text=ch=='t'?"true":"false";literal(result.text);return result;}
        auto start=pos;
        if(ch=='-')++pos;
        check(digit(peek()),"invalid JSON number");
        if(peek()=='0')++pos;
        else while(digit(peek()))++pos;
        if(peek()=='.'){++pos;check(digit(peek()),"empty decimal fraction");while(digit(peek()))++pos;}
        if(peek()=='e' || peek()=='E'){
            ++pos;if(peek()=='+' || peek()=='-')++pos;
            check(digit(peek()),"empty decimal exponent");while(digit(peek()))++pos;
        }
        result.type=Node::Number;result.text.assign(data.substr(start,pos-start));return result;
    }
public:
    LexicalParser(V input,std::size_t limit):data(input),budget(limit){}
    Node parse(){auto root=value(0);space();check(pos==data.size(),"trailing JSON bytes");return root;}
    std::string member(const char* name){
        expect('{');space();
        while(peek()!='}'){
            auto key=string();expect(':');space();auto start=pos;
            value(1);
            if(key==name)return std::string(data.substr(start,pos-start));
            space();if(peek()=='}')break;expect(',');
        }
        throw std::runtime_error("missing root member");
    }
};
// Some RapidJSON builds accept a low UTF-16 surrogate on its own.
// Check pairs before decoding. A quoted backslash consumes its partner,
// so the literal text "\\uDC00" remains valid JSON. The parser checks
// the four hex digits and all other JSON syntax.
void check_json_text(V data) {
    check(data.find('\0')==V::npos,"embedded NUL in JSON");
    auto surrogate=[&](std::size_t p) {
        if(data.size()-p<6 || data[p]!='\\' || data[p+1]!='u' ||
           (data[p+2]!='D' && data[p+2]!='d'))return 0;
        const char c=data[p+3];
        if(c=='8'||c=='9'||c=='A'||c=='a'||c=='B'||c=='b')return 1;
        return ((c>='C' && c<='F') || (c>='c' && c<='f'))?2:0;
    };
    for(std::size_t p=0;(p=data.find('\\',p))!=V::npos;){
        const int kind=surrogate(p);
        if(!kind){p+=2;continue;}
        check(kind==1 && surrogate(p+6)==2,"invalid JSON surrogate pair");
        p+=12;
    }
}
Node parse(V data,std::size_t node_budget=4000000) {
    check_json_text(data);
#ifdef GH_GHX_PORTABLE_READER
    return LexicalParser(data,node_budget).parse();
#else
    rapidjson::MemoryStream stream(data.data(),data.size());
    rapidjson::Reader reader; Handler h;h.max_nodes=node_budget;
    constexpr unsigned flags=rapidjson::kParseNumbersAsStringsFlag |
        rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag;
    check(bool(reader.Parse<flags>(stream,h)) && stream.Tell()==data.size() &&
          h.got_root && h.stack.empty(),"invalid or unsupported JSON");
    return std::move(h.root);
#endif
}
U unsigned_number(const Node& n) {
    check(n.type==Node::Number && !n.text.empty() && n.text.front()!='-', "expected unsigned integer");
    U x=0; auto r=std::from_chars(n.text.data(),n.text.data()+n.text.size(),x);
    check(r.ec==std::errc{} && r.ptr==n.text.data()+n.text.size(),"integer exceeds native uint64 range");
    return x;
}
#ifdef GH_GHX_PORTABLE_READER
struct NoteScratch {};
bool simple_note(V,NoteScratch&){return false;} // lexical validation after the shared numeric fast path
#else
using NoteScratch=rapidjson::Reader;
// Fast SAX path for ordinary arrays of three numeric fields and one
// optional scalar type. All other shapes go through the full existing DOM
// validator, retaining nested-object duplicate-key and depth checks.
struct SimpleNoteHandler : rapidjson::BaseReaderHandler<rapidjson::UTF8<>,SimpleNoteHandler> {
    bool started=false,ended=false;
    unsigned fields=0;
    bool StartArray(){if(started)return false;started=true;return true;}
    bool EndArray(rapidjson::SizeType n){
        if(!started||ended||n!=fields||fields<3||fields>4)return false;
        ended=true;return true;
    }
    bool StartObject(){return false;}
    bool EndObject(rapidjson::SizeType){return false;}
    bool Key(const char*,rapidjson::SizeType,bool){return false;}
    bool RawNumber(const char* s,rapidjson::SizeType n,bool){
        if(!started||ended||fields>=4)return false;
        if(fields==1&&V(s,n).find_first_of(".eE")!=V::npos)return false;
        ++fields;return true;
    }
    bool scalar(){if(!started||ended||fields!=3)return false;++fields;return true;}
    bool String(const char*,rapidjson::SizeType,bool){return scalar();}
    bool Bool(bool){return scalar();}
    bool Null(){return scalar();}
    bool Int(int){return false;}bool Uint(unsigned){return false;}
    bool Int64(std::int64_t){return false;}bool Uint64(std::uint64_t){return false;}
    bool Double(double){return false;}
};
bool simple_note(V data,rapidjson::Reader& reader){
    check_json_text(data);
    rapidjson::MemoryStream stream(data.data(),data.size());
    SimpleNoteHandler h;
    constexpr unsigned flags=rapidjson::kParseNumbersAsStringsFlag |
        rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag;
    return bool(reader.Parse<flags>(stream,h))&&stream.Tell()==data.size()&&h.ended;
}
#endif
// Adapt the original engine's allocation-free plain-note check.
// Accept an optional unescaped ASCII type after the three numbers.
// Escape sequences, Unicode and nested metadata use the JSON parsers.
bool compact_note(V d){
    std::size_t p=0;
    auto ws=[&]{while(p<d.size() && (d[p]==' ' || d[p]=='\t' || d[p]=='\r' || d[p]=='\n'))++p;};
    auto digit=[&]{return p<d.size() && d[p]>='0' && d[p]<='9';};
    ws();
    if(p==d.size() || d[p++]!='[')return false;
    for(unsigned field=0;field<3;++field){
        ws();
        if(p<d.size() && d[p]=='-')++p;
        if(!digit())return false;
        const auto start=p;
        if(d[p]=='0')++p;else while(digit())++p;
        if(p<d.size() && d[p]=='.'){
            if(field==1)return false;
            ++p;
            if(!digit())return false;
            while(digit())++p;
        }
        // Only bypass the full parser for bounded ordinary numbers. Large
        // significands and exponents keep the existing parser's semantics.
        if(p-start>15)return false;
        if(p<d.size() && (d[p]=='e'||d[p]=='E')){
            if(field==1)return false;
            ++p;if(p<d.size() && (d[p]=='+'||d[p]=='-'))++p;
            const auto exponent=p;
            if(!digit())return false;
            while(digit())++p;
            if(p-exponent>2)return false;
        }
        ws();
        if(field==2 && p<d.size() && d[p]==',' && d.size()<=128){
            ++p;ws();
            if(p==d.size() || d[p++]!='"')return false;
            while(p<d.size() && d[p]!='"'){
                const auto c=static_cast<unsigned char>(d[p++]);
                if(c<0x20 || c>0x7e || c=='\\')return false;
            }
            if(p==d.size())return false;
            ++p;ws();
        }
        if(p==d.size() || d[p++]!=(field==2?']':','))return false;
    }
    ws();return p==d.size();
}
void note_shape(V data,NoteScratch& scratch) {
    if(compact_note(data)||simple_note(data,scratch))return;
    auto n=parse(data);
    check(n.type==Node::Array && n.array.size()>=3 &&
          n.array[0].type==Node::Number && n.array[1].type==Node::Number &&
          n.array[1].text.find_first_of(".eE")==std::string::npos &&
          n.array[2].type==Node::Number,"invalid note fields");
}
}
void validate_note_json(V data) { NoteScratch scratch;note_shape(data,scratch); }
std::vector<bool> chart_section_layout(V data, std::size_t max_nodes) {
    auto root = parse(data, max_nodes);
    const auto& sections = root.at("song").at("notes");
    check(sections.type == Node::Array, "invalid projected sections");
    std::vector<bool> result;
    result.reserve(sections.array.size());
    for (const auto& section : sections.array) {
        check(section.type == Node::Object, "invalid projected section");
        const auto it = section.object.find("sectionNotes");
        const bool present = it != section.object.end();
        check(!present || (it->second.type == Node::Array && it->second.array.empty()),
              "nonempty projected notes");
        result.push_back(present);
    }
    return result;
}
void validate_json_object(V data,std::size_t max_nodes) {
    check(max_nodes && parse(data,max_nodes).type==Node::Object,"expected bounded JSON object");
}
void validate_json_value(V data) { (void)parse(data); }
namespace {
void event_shape(const Node& n) {
    check(n.type==Node::Array&&n.array.size()>=2&&n.array[0].type==Node::Number&&
          n.array[1].type==Node::Array,"invalid Psych event group");
    for(const auto& item:n.array[1].array)
        check(item.type==Node::Array&&!item.array.empty()&&item.array[0].type==Node::String,
              "invalid Psych event entry");
}
}
void validate_event_json(V data) {event_shape(parse(data));}
void validate_events_json(V data) {
    auto root=parse(data);check(root.type==Node::Array,"expected events array");
    for(const auto& n:root.array)event_shape(n);
}
Reader::Reader(const std::filesystem::path& path,bool reuse_decoded_blocks):Reader(path,reuse_decoded_blocks,0){}
Reader::Reader(const std::filesystem::path& path,bool reuse_decoded_blocks,U logical_size):file_(path,std::ios::binary),reuse_decoded_blocks_(reuse_decoded_blocks) {
    check(bool(file_),"cannot open GHX");
    file_.seekg(0,std::ios::end);
    auto end=file_.tellg(); check(end>=std::streampos(60),"truncated GHX");
    U size=static_cast<U>(static_cast<std::streamoff>(end));
    if(logical_size){check(logical_size>=60&&logical_size<=size,"invalid logical GHX extent");size=logical_size;}
    seek(file_,0); auto header=read(file_,8);
    auto revision=le(header,4,4);
    check(V(header).substr(0,4)=="GHX1" && (revision>=1 && revision<=8),"unsupported GHX header");
    wire_revision_=revision_=static_cast<unsigned>(revision);
    seek(file_,size-52); auto footer=read(file_,52);
    auto tag=V(footer).substr(0,4);
    check(revision_>=3?tag==(revision_==8?"GHP8":revision_==7?"GHP7":revision_==6?"GHP6":revision_==5?"GHP5":revision_==4?"GHP4":"GHP3"):(tag=="GHXE" || tag=="GHXZ"),"invalid GHX footer");
    manifest_offset_=le(footer,4,8); U length=le(footer,12,8);
    check(manifest_offset_>=8 && manifest_offset_<=size-52 && length>0 &&
          length<=U(limits::manifest_bytes())+(revision_>=3?9u:0u) && length==size-52-manifest_offset_,"invalid manifest bounds");
    seek(file_,manifest_offset_); manifest_=read(file_,length);
    hash(manifest_,V(footer).substr(20,32));
    bool root_compressed=false;
    if(revision_>=3) {
        check(manifest_.size()>9,"truncated root envelope");
        auto mode=static_cast<unsigned char>(manifest_[0]);auto n=le(manifest_,1,8);
        check(mode<=1 && n>0 && n<=limits::manifest_bytes() &&
              (mode?manifest_.size()-9<n:manifest_.size()-9==n),"invalid root envelope");
        root_compressed=mode==1;
        if(!root_compressed)manifest_.erase(0,9);
    }
    if(tag=="GHXZ" || root_compressed) {
        auto prefix=root_compressed?9u:4u;
        check(manifest_.size()>prefix,"truncated compressed manifest");
        auto n=le(manifest_,root_compressed?1:0,root_compressed?8:4);
        check(n>0 && n<=limits::manifest_bytes(),"invalid expanded manifest size");
        std::string raw(std::size_t(n)+1,'\0');
        z_stream z{};
        check(inflateInit(&z)==Z_OK,"manifest zlib init failed");
        // zlib's uInt and total_out may be 32-bit; use chunked accounting.
        std::size_t input=prefix,output=0;
        int r=Z_OK;
        while(r==Z_OK) {
            if(!z.avail_in && input<manifest_.size()) {
                auto k=std::min<std::size_t>(1u<<20,manifest_.size()-input);
                z.next_in=reinterpret_cast<Bytef*>(manifest_.data()+input);
                z.avail_in=static_cast<uInt>(k);input+=k;
            }
            if(output>=raw.size())break;
            auto k=std::min<std::size_t>(1u<<20,raw.size()-output);
            z.next_out=reinterpret_cast<Bytef*>(raw.data()+output);
            z.avail_out=static_cast<uInt>(k);
            auto before=z.avail_in;
            r=inflate(&z,Z_NO_FLUSH);
            auto made=k-z.avail_out;output+=made;
            if(r==Z_OK && !made && before==z.avail_in)break;
        }
        bool ok=r==Z_STREAM_END && z.avail_in==0 && input==manifest_.size() && output==n;
        inflateEnd(&z);
        check(ok,"invalid compressed manifest");
        raw.resize(std::size_t(n));manifest_=std::move(raw);
    }
    auto root=parse(manifest_,limits::manifest_nodes());
    if(wire_revision_==8){
        auto base=unsigned_number(root.at("base_revision"));auto width=unsigned_number(root.at("directory_groups"));
        check(base>=4 && base<=7 && (width==16 || width==64 || width==256),"invalid grouped layout");
        revision_=static_cast<unsigned>(base);group_width_=static_cast<std::size_t>(width);
    }
    check(root.type==Node::Object && root.object.size()==(revision_==7?14u:revision_==6?13u:revision_==5?9u:revision_>=3?8u:revision_==2?4u:3u)+(wire_revision_==8?2u:0u),"invalid manifest schema");
    total_=unsigned_number(root.at("notes"));
    if(revision_==5||revision_==7){
        const auto& bank=root.at("models");
        check(bank.type==Node::Array&&bank.array.size()==5,"invalid model bank");
        for(unsigned i=0;i<5;++i){
            const auto& model=bank.array[i];U sum=0;
            check(model.type==Node::Array&&model.array.size()==256,"invalid model table");
            for(unsigned b=0;b<256;++b){
                auto n=unsigned_number(model.array[b]);check(n>0&&n<=4096-sum,"invalid model frequency");
                sum+=n;models_[i][b]=static_cast<unsigned>(n);
            }
            check(sum==4096,"invalid model sum");
        }
    }
    if(revision_>=3) {
        auto root_pos=manifest_offset_;
        auto block_count=unsigned_number(root.at("blocks"));
        auto rows=unsigned_number(root.at("page_rows"));
        manifest_offset_=unsigned_number(root.at("block_end"));
        directory_=unsigned_number(root.at("directory"));
        const auto& indexed=root.at("indexed");
        check(indexed.type==Node::Boolean,"invalid paged index flag");
        paged_indexed_=indexed.text=="true";
        check(rows>=1 && rows<=4096 && block_count<=std::numeric_limits<std::size_t>::max() &&
              manifest_offset_>=8 && manifest_offset_<=directory_ && directory_<=root_pos &&
              block_count<=(manifest_offset_-8)/(revision_>=4?36:53) && block_count<=total_ &&
              (block_count || (manifest_offset_==8 && total_==0)),"invalid paged layout");
        paged_blocks_=static_cast<std::size_t>(block_count);page_rows_=static_cast<std::size_t>(rows);
        page_count_=paged_blocks_/page_rows_+(paged_blocks_%page_rows_!=0);
        U directory_end=revision_>=6?unsigned_number(root.at("section_start")):root_pos;
        directory_end_=directory_end;
        check(directory_<=directory_end && directory_end<=root_pos,"invalid directory extent");
        if(group_width_){
            group_count_=page_count_/group_width_+(page_count_%group_width_!=0);
            check(group_count_<= (directory_end-directory_)/48 && (group_count_ || directory_end==directory_),"invalid group table extent");
        }else check((directory_end-directory_)%56==0 && (directory_end-directory_)/56==page_count_,
              "invalid paged directory extent");
        const auto& digest=root.at("directory_sha256");
        check(digest.type==Node::String && digest.text.size()==64,"invalid directory hash");
        std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(),EVP_MD_CTX_free);
        check(ctx && EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"directory hash init failed");
        U next=manifest_offset_,previous=7;
        if(group_width_){
            U relative=U(group_count_)*48;
            for(std::size_t i=0;i<group_count_;++i){
                seek(file_,directory_+U(i)*48);auto entry=read(file_,48);
                check(EVP_DigestUpdate(ctx.get(),entry.data(),entry.size())==1,"group table hash failed");
                auto pos=le(entry,0,8),stored=le(entry,8,4),raw=le(entry,12,4);
                check(pos==relative && relative<=directory_end_-directory_ && stored>0 && stored<=raw && raw<=max_block &&
                      stored<=directory_end_-directory_-relative,"invalid group table entry");
                relative+=stored;
            }
            check(relative==directory_end_-directory_,"group table extent mismatch");
        }
        for(std::size_t i=0;i<page_count_;++i) {
            auto entry=directory_entry(i);
            if(!group_width_)check(EVP_DigestUpdate(ctx.get(),entry.data(),entry.size())==1,"directory hash failed");
            auto pos=le(entry,0,8),first=le(entry,8,8),stored=le(entry,16,4),raw=le(entry,20,4);
            check(pos==next && stored>0 && stored<=raw && raw<=max_block && next<=directory_ &&
                  stored<=directory_-next && first>previous && first<manifest_offset_ &&
                  (i || first==8),"invalid page directory entry");
            next+=stored;previous=first;
        }
        std::array<unsigned char,32> bytes{};unsigned len=0;
        check(EVP_DigestFinal_ex(ctx.get(),bytes.data(),&len)==1 && len==32,"directory hash failed");
        std::string hex;constexpr char alphabet[]="0123456789abcdef";
        for(auto b:bytes){hex+=alphabet[b>>4];hex+=alphabet[b&15];}
        check(next==directory_ && hex==digest.text,"directory hash or extent mismatch");
        if(revision_>=6){
            section_count_=unsigned_number(root.at("section_count"));
            auto section_rows=unsigned_number(root.at("section_rows"));
            section_start_=directory_end;
            section_directory_=unsigned_number(root.at("section_directory"));
            check(section_count_<=(U(1)<<32) && section_rows>=1 && section_rows<=4096 &&
                  section_start_<=section_directory_ && section_directory_<=root_pos,"invalid section bounds");
            section_rows_=static_cast<std::size_t>(section_rows);
            section_pages_=section_count_/section_rows_+(section_count_%section_rows_!=0);
            check((root_pos-section_directory_)%48==0 &&
                  (root_pos-section_directory_)/48==section_pages_,"invalid section directory extent");
            const auto& expected=root.at("section_directory_sha256");
            check(expected.type==Node::String && expected.text.size()==64,"invalid section directory hash");
            check(EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"section directory hash init failed");
            seek(file_,section_directory_);next=section_start_;
            for(U i=0;i<section_pages_;++i){
                auto entry=read(file_,48);
                check(EVP_DigestUpdate(ctx.get(),entry.data(),entry.size())==1,"section directory hash failed");
                auto pos=le(entry,0,8),stored=le(entry,8,4),raw=le(entry,12,4);
                check(pos==next && stored>0 && stored<=raw && raw<=max_block &&
                      next<=section_directory_ && stored<=section_directory_-next,"invalid section directory entry");
                next+=stored;
            }
            check(EVP_DigestFinal_ex(ctx.get(),bytes.data(),&len)==1 && len==32,"section directory hash failed");
            hex.clear();for(auto b:bytes){hex+=alphabet[b>>4];hex+=alphabet[b&15];}
            check(next==section_directory_ && hex==expected.text,"section directory hash or extent mismatch");
        }
    } else {
    const auto& blocks=root.at("blocks");
    check(blocks.type==Node::Array,"invalid block directory");
    U previous=7;
    for(const auto& item:blocks.array) {
        auto offset=unsigned_number(item);
        check(offset>previous && offset<manifest_offset_,"invalid block offset");
        offsets_.push_back(offset); previous=offset;
    }
    check((offsets_.empty()?manifest_offset_:offsets_.front())==8,"invalid first block offset");
    if(revision_==2) {
        const auto& index=root.at("temporal");
        check(index.type==Node::Array && index.array.size()==offsets_.size(),"invalid temporal index length");
        temporal_.reserve(index.array.size());
        for(const auto& item:index.array) {
            check(item.type==Node::Array && item.array.size()==3,"invalid temporal entry");
            std::array<std::string,3> row;
            for(unsigned i=0;i<3;++i) {
                check(item.array[i].type==Node::String && !item.array[i].text.empty() &&
                      item.array[i].text.size()<=max_note,"invalid temporal number");
                row[i]=item.array[i].text;
            }
            temporal_.push_back(std::move(row));
        }
    }
    }
    const auto& sections=root.at("chart").at("song").at("notes");
    check(sections.type==Node::Array && (revision_<6||sections.array.empty()),"invalid chart sections");
    for(const auto& section:sections.array) {
        check(section.type==Node::Object,"invalid section");
        auto it=section.object.find("sectionNotes");
        bool present=it!=section.object.end();
        check(!present || (it->second.type==Node::Array && it->second.array.empty()),"invalid section skeleton");
        section_notes_.push_back(present);
    }
}
void Reader::load_section_page(U page) {
    check(revision_>=6 && page<section_pages_,"section page index out of range");
    if(page==cached_section_page_)return;
    seek(file_,section_directory_+page*48);auto entry=read(file_,48);
    auto pos=le(entry,0,8),stored=le(entry,8,4),raw=le(entry,12,4);
    check(pos>=section_start_ && pos<=section_directory_ &&
          stored>0 && stored<=raw && raw<=max_block && stored<=section_directory_-pos,
          "invalid section page entry");
    seek(file_,pos);auto payload=read(file_,stored);
    hash(payload,V(entry).substr(16,32));
    auto data=stored==raw?std::move(payload):decode_block(1,payload,static_cast<std::size_t>(raw));
    auto root=parse(data,limits::manifest_nodes());
    auto count=std::min<U>(section_rows_,section_count_-page*section_rows_);
    check(root.type==Node::Array && root.array.size()==count,"invalid section page count");
    std::vector<bool> notes;notes.reserve(static_cast<std::size_t>(count));
    for(const auto& section:root.array){
        check(section.type==Node::Object,"invalid section page skeleton");
        auto it=section.object.find("sectionNotes");bool present=it!=section.object.end();
        check(!present || (it->second.type==Node::Array && it->second.array.empty()),"invalid section page notes");
        notes.push_back(present);
    }
    section_page_json_=std::move(data);section_page_notes_=std::move(notes);cached_section_page_=page;
}
bool Reader::section_has_notes(U index){
    check(index<sections(),"section index out of range");
    if(revision_<6)return section_notes_[static_cast<std::size_t>(index)];
    load_section_page(index/section_rows_);
    return section_page_notes_[static_cast<std::size_t>(index%section_rows_)];
}
std::string Reader::section_page_json(U page){
    load_section_page(page);return section_page_json_;
}
void Reader::validate_sections(const SectionPageVisitor& visitor){for(U i=0;i<section_pages_;++i){load_section_page(i);if(visitor)visitor(i,section_page_json_);}}
std::string Reader::chart_json() const {
    return LexicalParser(manifest_,limits::manifest_nodes()).member("chart");
}
Reader::StoredSectionPage Reader::stored_section_page(U page){
    check(revision_>=6 && page<section_pages_,"section page index out of range");
    load_section_page(page);
    seek(file_,section_directory_+page*48);auto entry=read(file_,48);
    auto pos=le(entry,0,8),stored=le(entry,8,4),raw=le(entry,12,4);
    check(pos>=section_start_ && pos<=section_directory_ && stored>0 &&
          stored<=raw && raw<=max_block && stored<=section_directory_-pos,"invalid stored section page");
    seek(file_,pos);auto payload=read(file_,stored);
    hash(payload,V(entry).substr(16,32));
    return {std::move(payload),static_cast<std::size_t>(raw)};
}
void Reader::load_group(std::size_t group){
    check(group_width_ && group<group_count_,"group index out of range");
    if(group==cached_group_)return;
    seek(file_,directory_+U(group)*48);auto entry=read(file_,48);
    auto pos=le(entry,0,8),stored=le(entry,8,4),raw=le(entry,12,4);
    check(pos>=U(group_count_)*48 && pos<=directory_end_-directory_ && stored>0 && stored<=raw && raw<=max_block &&
          stored<=directory_end_-directory_-pos && (group || pos==U(group_count_)*48),"invalid group extent");
    U next=directory_end_-directory_;
    if(group+1<group_count_)next=le(read(file_,8),0,8);
    check(pos+stored==next,"invalid next group extent");
    seek(file_,directory_+pos);auto payload=read(file_,stored);
    hash(payload,V(entry).substr(16,32));
    auto data=stored==raw?std::move(payload):decode_block(1,payload,static_cast<std::size_t>(raw));
    std::size_t p=0;auto var=[&](){
        U value=0;
        for(unsigned j=0;j<10;++j){
            check(p<data.size(),"truncated group integer");auto b=static_cast<unsigned char>(data[p++]);
            check(j<9 || b<=1,"group integer overflow");value|=U(b&127)<<(7*j);
            if(b<128){check(!j || b,"noncanonical group integer");return value;}
        }
        throw std::runtime_error("unterminated group integer");
    };
    U offset=var(),first=0;std::vector<std::string> rows;
    auto count=std::min(group_width_,page_count_-group*group_width_);
    auto put=[](std::string& out,U value,unsigned n){for(unsigned j=0;j<n;++j)out.push_back(char((value>>(8*j))&255));};
    for(std::size_t j=0;j<count;++j){
        auto delta=var(),size=var(),extra=var();
        check(delta && delta<=std::numeric_limits<U>::max()-first && size && size<=max_block &&
              extra<=max_block-size && size<std::numeric_limits<U>::max()-offset && data.size()-p>=32,"invalid grouped page entry");
        first+=delta;std::string row;put(row,offset,8);put(row,first,8);put(row,size,4);put(row,size+extra,4);
        row.append(data,p,32);p+=32;rows.push_back(std::move(row));offset+=size;
    }
    check(p==data.size(),"trailing group bytes");group_cache_=std::move(rows);cached_group_=group;
}
std::string Reader::directory_entry(std::size_t page){
    check(page<page_count_,"page index out of range");
    if(group_width_){load_group(page/group_width_);return group_cache_[page%group_width_];}
    seek(file_,directory_+U(page)*56);return read(file_,56);
}
void Reader::load_page(std::size_t page) {
    check(revision_>=3 && page<page_count_,"page index out of range");
    if(page==cached_page_)return;
    auto entry=directory_entry(page);
    auto pos=le(entry,0,8),first=le(entry,8,8),stored=le(entry,16,4),raw=le(entry,20,4);
    check(pos>=manifest_offset_ && pos<=directory_ && stored>0 && stored<=raw &&
          raw<=max_block && stored<=directory_-pos && first>=8 && first<manifest_offset_,"invalid page entry");
    U ceiling=manifest_offset_;
    if(page+1<page_count_) {
        auto next=directory_entry(page+1);ceiling=le(next,8,8);
        check(ceiling>first && ceiling<manifest_offset_,"invalid next page offset");
    }
    seek(file_,pos);auto payload=read(file_,stored);
    hash(payload,V(entry).substr(24,32));
    auto data=stored==raw?std::move(payload):decode_block(1,payload,static_cast<std::size_t>(raw));
    auto count=std::min(page_rows_,paged_blocks_-page*page_rows_);
    std::vector<PageRow> result(count);
    if(V(data).substr(0,4)=="PGD1") {
        std::size_t p=4;
        auto var=[&]() {
            U x=0;
            for(unsigned i=0;i<10;++i) {
                check(p<data.size(),"truncated page integer");
                auto b=static_cast<unsigned char>(data[p++]);
                check(i<9 || b<=1,"page integer overflow");
                x|=U(b&127)<<(7*i);
                if(b<128){check(!i || b,"noncanonical page integer");return x;}
            }
            throw std::runtime_error("unterminated page integer");
        };
        result[0].offset=first;
        for(std::size_t i=1;i<count;++i) {
            auto gap=var(),previous=result[i-1].offset;
            check(gap && gap<=std::numeric_limits<U>::max()-previous,"invalid page gap");
            result[i].offset=previous+gap;
        }
        if(paged_indexed_)for(unsigned c=0;c<3;++c)for(auto& row:result) {
            auto n=var();check(n>0 && n<=max_note && n<=data.size()-p,"invalid compact bound");
            row.bounds[c]=data.substr(p,static_cast<std::size_t>(n));p+=static_cast<std::size_t>(n);
        }
        check(p==data.size(),"trailing compact page bytes");
    } else {
        auto root=parse(data,1+count*6);
        check(root.type==Node::Array && root.array.size()==count,"invalid page row count");
        for(std::size_t i=0;i<count;++i) {
            const auto& row=root.array[i];
            check(row.type==Node::Array && row.array.size()==(paged_indexed_?2u:1u),"invalid page row");
            result[i].offset=unsigned_number(row.array[0]);
            if(paged_indexed_) {
                const auto& b=row.array[1];
                check(b.type==Node::Array && b.array.size()==3,"invalid page bounds");
                for(unsigned j=0;j<3;++j) {
                    check(b.array[j].type==Node::String,"invalid bound type");
                    result[i].bounds[j]=b.array[j].text;
                }
            }
        }
    }
    U previous=first-1;
    for(const auto& row:result) {
        check(row.offset>previous && row.offset<ceiling,"invalid page block offset");
        if(paged_indexed_)validate_temporal_bounds(row.bounds);
        previous=row.offset;
    }
    check(result.front().offset==first,"page first block mismatch");
    page_cache_=std::move(result);cached_page_=page;
}
U Reader::block_offset(std::size_t i) {
    check(i<blocks(),"block index out of range");
    if(revision_<3)return offsets_[i];
    load_page(i/page_rows_);return page_cache_[i%page_rows_].offset;
}
std::array<std::string,3> Reader::block_bounds(std::size_t i) {
    check(indexed() && i<blocks(),"no bounds for block");
    if(revision_==2)return temporal_[i];
    load_page(i/page_rows_);return page_cache_[i%page_rows_].bounds;
}
U Reader::visit_block(std::size_t index,const NoteVisitor& visitor,U budget) {
    return read_block(index,visitor,budget,nullptr);
}
VerifiedBlock Reader::read_verified_block(std::size_t index,U budget) {
    VerifiedBlock result;
    read_block(index,{},budget,&result);
    return result;
}
std::string Reader::read_verified_raw_block(std::size_t index,U budget){
    std::string result;
    read_block(index,{},budget,nullptr,&result);
    return result;
}
void VerifiedBlock::visit(const NoteVisitor& visitor) const {
    if(!visitor)return;
    V data(raw_);std::size_t pos=0;
    while(pos<data.size()){
        auto section=le(data,pos,4),n=le(data,pos+4,4);pos+=8;
        visitor(NoteRecord{static_cast<std::uint32_t>(section),data.substr(pos,static_cast<std::size_t>(n))});
        pos+=static_cast<std::size_t>(n);
    }
}
Reader::Frame Reader::read_frame(std::size_t index,U budget,bool load_payload) {
    check(index<blocks(),"block index out of range");
    U start=block_offset(index), end=index+1<blocks()?block_offset(index+1):manifest_offset_;
    check(end>=start&&end-start>=(revision_>=4?36u:53u),"truncated block");
    seek(file_,start);U count=0,raw=0,stored=0;
    unsigned codec=0;std::string checksum,header;
    if(revision_>=4){
        U consumed=0;
        auto byte=[&](){check(consumed<end-start-32,"truncated compact block integer");
            ++consumed;return unsigned(static_cast<unsigned char>(read(file_,1)[0]));};
        auto var=[&](){U n=0;for(unsigned i=0;i<4;++i){
            auto b=byte();n|=U(b&127)<<(7*i);
            if(b<128){check(!i||b,"noncanonical compact block integer");return n;}}
            throw std::runtime_error("oversized compact block integer");};
        codec=byte();count=var();raw=var();checksum=read(file_,32);stored=end-start-consumed-32;
    }else{
        header=read(file_,52);V h(header);
        check(h.substr(0,4)=="BLK1"&&h.substr(5,3)==V("\0\0\0",3),"invalid block header");
        codec=static_cast<unsigned char>(h[4]);count=le(h,8,4);raw=le(h,12,4);stored=le(h,16,4);
        checksum=h.substr(20,32);check(stored==end-start-52,"invalid block extent");
    }
    check(raw>0&&raw<=max_block&&stored>0&&stored<=max_block&&
          count>0&&count<=raw/8&&count<=budget,"invalid block sizes or budget");
    auto packed=load_payload?read(file_,stored):std::string{};
    check(codec!=27||revision_==5||revision_==7,"trained codec requires revision 5 or 7");
    return Frame{codec,count,static_cast<std::size_t>(raw),std::move(checksum),std::move(packed),std::move(header)};
}
U Reader::read_block(std::size_t index,const NoteVisitor& visitor,U budget,VerifiedBlock* result,std::string* raw_result) {
    auto frame=read_frame(index,budget);
    const auto codec=frame.codec;const auto count=frame.count;const auto raw=frame.raw_size;
    auto& packed=frame.packed;auto& checksum=frame.checksum;auto& header=frame.header;
    const auto stored=packed.size();
    // A hit saves only the decompressor. Each physical frame still checks
    // its own hash, count, record structure, section IDs and temporal bounds.
    // Local shared ownership protects the visitor against reentrant reads.
    std::string expanded;
    std::shared_ptr<const std::string> owned;
    const bool hit=reuse_decoded_blocks_&&decoded_window_&&codec==decoded_codec_&&
                   raw==decoded_size_&&packed==decoded_packed_;
    if(hit){owned=decoded_window_;++decoded_stats_.hits;}
    else{
        ++decoded_stats_.misses;
        expanded=codec==27?decode_trained(packed,static_cast<std::size_t>(raw),models_):decode_block(codec,packed,static_cast<std::size_t>(raw));
        if(reuse_decoded_blocks_)owned=std::make_shared<const std::string>(std::move(expanded));
    }
    V data=owned?V(*owned):V(expanded);
    hash(data,checksum);
    if(reuse_decoded_blocks_&&!hit){
        decoded_codec_=codec;decoded_size_=static_cast<size_t>(raw);
        decoded_packed_=packed;decoded_window_=owned;
    }
    std::size_t pos=0; U found=0,previous=0;
    NoteScratch noteReader;
    std::unique_ptr<TemporalBoundsAccumulator> bounds;
    if(revision_>=3&&indexed())bounds=std::make_unique<TemporalBoundsAccumulator>();
    while(pos<data.size()) {
        check(data.size()-pos>=8,"truncated note record");
        U section=le(data,pos,4), n=le(data,pos+4,4); pos+=8;
        check(section<sections() && section_has_notes(section) &&
              (!found || section>=previous) && n>0 && n<=max_note && n<=data.size()-pos,
              "invalid note record");
        check(++found<=count && found<=budget,"actual note count exceeds declaration");
        auto note=data.substr(pos,static_cast<std::size_t>(n)); pos+=static_cast<std::size_t>(n);
        note_shape(note,noteReader);
        if(bounds)bounds->add(note);
        if(result&&found==1)result->first_=static_cast<std::uint32_t>(section);
        if(visitor) visitor(NoteRecord{static_cast<std::uint32_t>(section),note});
        previous=section;
    }
    check(found==count,"actual block count differs from declaration");
    if(bounds){
        auto actual=bounds->finish();compare_temporal_bounds(block_bounds(index),actual);
        if(result){result->bounds_=std::move(actual);result->bounds_verified_=true;}
    }
    if(result){
        // All verified payloads retain exact framing. Trained archive
        // snapshots also retain the immutable bank, even for standalone
        // codecs, so exact reuse cannot silently change model selection.
        if(revision_>=4){
            header="BLK1";header.push_back(char(codec));header.append(3,'\0');
            for(std::uint64_t n:std::array<std::uint64_t,3>{count,static_cast<std::uint64_t>(raw),static_cast<std::uint64_t>(stored)})for(unsigned i=0;i<4;++i)header.push_back(char((n>>(8*i))&255));
            header+=checksum;
        }
        result->encoded_=std::move(header);result->encoded_+=packed;
        if(revision_==5||revision_==7){
            if(!snapshot_models_)snapshot_models_=std::make_shared<const ModelBank>(models_);
            result->source_models_=snapshot_models_;
        }
        result->raw_=owned?std::string(data):std::move(expanded);result->count_=found;
        result->last_=static_cast<std::uint32_t>(previous);
    }
    if(raw_result)*raw_result=owned?std::string(data):std::move(expanded);
    return found;
}
U Reader::visit_all(const NoteVisitor& visitor,U budget) {
    return visit_all_addressed([&](std::size_t,U,std::size_t,const NoteRecord& n){if(visitor)visitor(n);},budget);
}
U Reader::visit_all_addressed(const AddressedVisitor& visitor,U budget,const SectionPageVisitor& sections) {
    check(total_<=budget,"declared note count exceeds budget");
    validate_sections(sections);
    U count=0,previous=0; bool first=true;
    for(std::size_t i=0;i<blocks();++i) {
        U row=0;std::size_t offset=0;
        visit_block(i,[&](const NoteRecord& note) {
            check((first || note.section>=previous) && count<total_ && count<budget,
                  "global note count or ordering mismatch");
            ++count; first=false; previous=note.section;
            if(visitor)visitor(i,row,offset,note);
            ++row;offset+=8+note.json.size();
        },budget-count);
    }
    check(count==total_,"actual global count differs from declaration"); return count;
}
U Reader::visit_all_addressed_parallel(const AddressedVisitor& visitor,U budget,unsigned workers,
                                       std::size_t byte_budget,const SectionPageVisitor& sections_visitor) {
    check(workers>=1&&workers<=4,"validation workers must be 1..4");
    check(byte_budget>=2*max_block&&byte_budget<=256u*1024u*1024u,"validation buffer must be 16..256 MiB");
    check(total_<=budget,"declared note count exceeds budget");
    validate_sections(sections_visitor);
    struct Decoded {std::string bytes;U count;};
    struct Pending {std::size_t block,charge;std::future<Decoded> task;};
    detail::WorkerPool pool(workers);
    std::deque<Pending> pending;
    std::size_t inflight=0;
    U scheduled=0,seen=0,previous=0;bool first=true;
    auto drain=[&](){
        const auto id=pending.front().block;
        auto result=pending.front().task.get();
        inflight-=pending.front().charge;pending.pop_front();
        V raw(result.bytes);std::size_t pos=0;U row=0;
        while(pos<raw.size()){
            const auto offset=pos;
            check(raw.size()-pos>=8,"truncated parallel record");
            auto section=le(raw,pos,4),n=le(raw,pos+4,4);pos+=8;
            check(n>0&&n<=max_note&&n<=raw.size()-pos&&section<sections()&&section_has_notes(section)&&
                  (first||section>=previous)&&seen<total_&&seen<budget,"parallel global record mismatch");
            const auto note=raw.substr(pos,static_cast<std::size_t>(n));pos+=static_cast<std::size_t>(n);
            ++seen;first=false;previous=section;
            if(visitor)visitor(id,row,offset,NoteRecord{static_cast<std::uint32_t>(section),note});
            ++row;
        }
        check(row==result.count,"parallel result count mismatch");
    };
    for(std::size_t i=0;i<blocks();++i){
        while(!pending.empty()&&(pending.size()>=workers||inflight>byte_budget-2*max_block))drain();
        auto frame=read_frame(i,total_-scheduled);scheduled+=frame.count;
        auto charge=frame.raw_size+frame.packed.size();
        check(charge<=byte_budget-inflight,"validation buffer budget exceeded");
        bool has_bounds=indexed();
        auto expected=has_bounds?block_bounds(i):std::array<std::string,3>{};
        auto task=pool.submit([frame=std::move(frame),has_bounds,expected=std::move(expected),this]() -> Decoded {
            auto bytes=frame.codec==27?decode_trained(frame.packed,frame.raw_size,models_):decode_block(frame.codec,frame.packed,frame.raw_size);
            hash(bytes,frame.checksum);
            V raw(bytes);std::size_t pos=0;U count=0,previous=0;
            NoteScratch noteReader;
            std::unique_ptr<TemporalBoundsAccumulator> bounds;
            if(has_bounds)bounds=std::make_unique<TemporalBoundsAccumulator>();
            while(pos<raw.size()){
                check(raw.size()-pos>=8,"truncated parallel note");
                auto section=le(raw,pos,4),n=le(raw,pos+4,4);pos+=8;
                check(n>0&&n<=max_note&&n<=raw.size()-pos&&(!count||section>=previous)&&count<frame.count,"invalid parallel note");
                auto note=raw.substr(pos,static_cast<std::size_t>(n));
                note_shape(note,noteReader);if(bounds)bounds->add(note);
                pos+=static_cast<std::size_t>(n);++count;previous=section;
            }
            check(count==frame.count,"parallel block count mismatch");
            if(bounds)compare_temporal_bounds(expected,bounds->finish());
            return Decoded{std::move(bytes),count};
        });
        inflight+=charge;pending.push_back(Pending{i,charge,std::move(task)});
    }
    while(!pending.empty())drain();
    check(scheduled==total_&&seen==total_,"parallel global count mismatch");
    return seen;
}

}
