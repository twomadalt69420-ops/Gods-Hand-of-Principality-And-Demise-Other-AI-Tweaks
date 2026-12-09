#include "ghx/reader.hpp"
#include "ghx/codec.hpp"
#include <rapidjson/reader.h>
#include <rapidjson/memorystream.h>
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
std::string read(std::ifstream& f,std::size_t n) {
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
struct Handler : rapidjson::BaseReaderHandler<rapidjson::UTF8<>,Handler> {
    struct Frame { Node node; std::string key; bool has_key=false; };
    std::vector<Frame> stack;
    Node root;
    bool got_root=false;
    std::size_t nodes=0;
    bool put(Node node) {
        if(++nodes>4000000) return false;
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
    bool Bool(bool) { Node n; n.type=Node::Boolean; return put(std::move(n)); }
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
Node parse(V data) {
    check(data.find('\0')==V::npos,"embedded NUL in JSON");
    rapidjson::MemoryStream stream(data.data(),data.size());
    rapidjson::Reader reader; Handler h;
    constexpr unsigned flags=rapidjson::kParseNumbersAsStringsFlag |
        rapidjson::kParseValidateEncodingFlag | rapidjson::kParseIterativeFlag;
    check(bool(reader.Parse<flags>(stream,h)) && stream.Tell()==data.size() &&
          h.got_root && h.stack.empty(),"invalid or unsupported JSON");
    return std::move(h.root);
}
U unsigned_number(const Node& n) {
    check(n.type==Node::Number && !n.text.empty() && n.text.front()!='-', "expected unsigned integer");
    U x=0; auto r=std::from_chars(n.text.data(),n.text.data()+n.text.size(),x);
    check(r.ec==std::errc{} && r.ptr==n.text.data()+n.text.size(),"integer exceeds native uint64 range");
    return x;
}
void note_shape(V data) {
    auto n=parse(data);
    check(n.type==Node::Array && n.array.size()>=3 &&
          n.array[0].type==Node::Number && n.array[1].type==Node::Number &&
          n.array[1].text.find_first_of(".eE")==std::string::npos &&
          n.array[2].type==Node::Number,"invalid note fields");
}
}
void validate_note_json(V data) { note_shape(data); }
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
Reader::Reader(const std::filesystem::path& path):file_(path,std::ios::binary) {
    check(bool(file_),"cannot open GHX");
    file_.seekg(0,std::ios::end);
    auto end=file_.tellg(); check(end>=std::streampos(60),"truncated GHX");
    U size=static_cast<U>(static_cast<std::streamoff>(end));
    seek(file_,0); auto header=read(file_,8);
    auto revision=le(header,4,4);
    check(V(header).substr(0,4)=="GHX1" && (revision==1 || revision==2),"unsupported GHX header");
    revision_=static_cast<unsigned>(revision);
    seek(file_,size-52); auto footer=read(file_,52);
    auto tag=V(footer).substr(0,4);
    check(tag=="GHXE" || tag=="GHXZ","invalid GHX footer");
    manifest_offset_=le(footer,4,8); U length=le(footer,12,8);
    check(manifest_offset_>=8 && manifest_offset_<=size-52 && length>0 &&
          length<=(64u<<20) && length==size-52-manifest_offset_,"invalid manifest bounds");
    seek(file_,manifest_offset_); manifest_=read(file_,static_cast<std::size_t>(length));
    hash(manifest_,V(footer).substr(20,32));
    if(tag=="GHXZ") {
        check(manifest_.size()>4,"truncated compressed manifest");
        auto n=le(manifest_,0,4);
        check(n>0 && n<=(64u<<20),"invalid expanded manifest size");
        std::string raw(std::size_t(n)+1,'\0');
        z_stream z{};
        check(inflateInit(&z)==Z_OK,"manifest zlib init failed");
        z.next_in=reinterpret_cast<Bytef*>(manifest_.data()+4);
        z.avail_in=static_cast<uInt>(manifest_.size()-4);
        z.next_out=reinterpret_cast<Bytef*>(raw.data());
        z.avail_out=static_cast<uInt>(raw.size());
        auto r=inflate(&z,Z_FINISH);
        bool ok=r==Z_STREAM_END && z.avail_in==0 && z.total_out==n;
        inflateEnd(&z);
        check(ok,"invalid compressed manifest");
        raw.resize(std::size_t(n));manifest_=std::move(raw);
    }
    auto root=parse(manifest_);
    check(root.type==Node::Object && root.object.size()==(revision_==2?4u:3u),"invalid manifest schema");
    total_=unsigned_number(root.at("notes"));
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
    const auto& sections=root.at("chart").at("song").at("notes");
    check(sections.type==Node::Array,"invalid chart sections");
    for(const auto& section:sections.array) {
        check(section.type==Node::Object,"invalid section");
        auto it=section.object.find("sectionNotes");
        bool present=it!=section.object.end();
        check(!present || (it->second.type==Node::Array && it->second.array.empty()),"invalid section skeleton");
        section_notes_.push_back(present);
    }
}
U Reader::visit_block(std::size_t index,const NoteVisitor& visitor,U budget) {
    return read_block(index,visitor,budget,nullptr);
}
VerifiedBlock Reader::read_verified_block(std::size_t index,U budget) {
    VerifiedBlock result;
    read_block(index,{},budget,&result);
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
U Reader::read_block(std::size_t index,const NoteVisitor& visitor,U budget,VerifiedBlock* result) {
    check(index<offsets_.size(),"block index out of range");
    U start=offsets_[index], end=index+1<offsets_.size()?offsets_[index+1]:manifest_offset_;
    check(end>=start && end-start>=52,"truncated block");
    seek(file_,start); auto header=read(file_,52); V h(header);
    check(h.substr(0,4)=="BLK1" && h.substr(5,3)==V("\0\0\0",3),"invalid block header");
    U count=le(h,8,4), raw=le(h,12,4), stored=le(h,16,4);
    check(raw>0 && raw<=max_block && stored>0 && stored<=max_block &&
          count>0 && count<=raw/8 && count<=budget && stored==end-start-52,"invalid block sizes or budget");
    auto packed=read(file_,static_cast<std::size_t>(stored));
    auto bytes=decode_block(static_cast<unsigned char>(h[4]),packed,static_cast<std::size_t>(raw));
    hash(bytes,h.substr(20,32));
    V data(bytes); std::size_t pos=0; U found=0,previous=0;
    while(pos<data.size()) {
        check(data.size()-pos>=8,"truncated note record");
        U section=le(data,pos,4), n=le(data,pos+4,4); pos+=8;
        check(section<section_notes_.size() && section_notes_[static_cast<std::size_t>(section)] &&
              (!found || section>=previous) && n>0 && n<=max_note && n<=data.size()-pos,
              "invalid note record");
        check(++found<=count && found<=budget,"actual note count exceeds declaration");
        auto note=data.substr(pos,static_cast<std::size_t>(n)); pos+=static_cast<std::size_t>(n);
        note_shape(note);
        if(result&&found==1)result->first_=static_cast<std::uint32_t>(section);
        if(visitor) visitor(NoteRecord{static_cast<std::uint32_t>(section),note});
        previous=section;
    }
    check(found==count,"actual block count differs from declaration");
    if(result){
        result->encoded_=std::move(header);result->encoded_+=packed;
        result->raw_=std::move(bytes);result->count_=found;
        result->last_=static_cast<std::uint32_t>(previous);
    }
    return found;
}
U Reader::visit_all(const NoteVisitor& visitor,U budget) {
    check(total_<=budget,"declared note count exceeds budget");
    U count=0,previous=0; bool first=true;
    for(std::size_t i=0;i<offsets_.size();++i) {
        visit_block(i,[&](const NoteRecord& note) {
            check((first || note.section>=previous) && count<total_ && count<budget,
                  "global note count or ordering mismatch");
            ++count; first=false; previous=note.section;
            if(visitor) visitor(note);
        },budget-count);
    }
    check(count==total_,"actual global count differs from declaration"); return count;
}
}
