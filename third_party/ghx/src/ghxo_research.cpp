#include "ghx/ghxo_research.hpp"
#include "ghx/writer.hpp"
#include "ghx/binary_entropy_research.hpp"
#include "ghx/indexed_multisymbol_entropy_research.hpp"
#include "ghx/multisymbol_entropy_research.hpp"
#include <openssl/evp.h>
#include <zlib.h>
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <random>
#include <system_error>
#include <tuple>
#include <bit>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <map>

namespace ghx::research {
namespace {
using U=std::uint64_t;using S=std::string;using V=std::string_view;
void need(bool x,const char* msg){if(!x)throw std::runtime_error(msg);}
U le(V s,std::size_t p,unsigned n){
    need(p<=s.size()&&n<=s.size()-p,"short GHXO integer");U v=0;
    for(unsigned i=0;i<n;++i)v|=U(static_cast<unsigned char>(s[p+i]))<<(8*i);return v;
}
U add(U a,U b){need(b<=std::numeric_limits<U>::max()-a,"GHXO integer overflow");return a+b;}
U mul(U a,U b){need(!a||b<=std::numeric_limits<U>::max()/a,"GHXO integer overflow");return a*b;}
U ceildiv(U a,U b){return a/b+(a%b!=0);}
bool stride_ok(U s){return s==256||s==1024||s==4096;}
struct Hash {
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> p{EVP_MD_CTX_new(),EVP_MD_CTX_free};
    Hash(){need(p&&EVP_DigestInit_ex(p.get(),EVP_sha256(),nullptr)==1,"hash init");}
    void update(V v){need(EVP_DigestUpdate(p.get(),v.data(),v.size())==1,"hash update");}
    S finish(){S s(32,'\0');unsigned n=0;need(EVP_DigestFinal_ex(p.get(),reinterpret_cast<unsigned char*>(s.data()),&n)==1&&n==32,"hash final");return s;}
};
std::array<unsigned char,32> frame_digest(unsigned codec,U count,U raw,V checksum,V packed){
    Hash h;S fields;
    for(U v:{U(codec),count,raw,U(packed.size())})for(unsigned j=0;j<8;++j)fields.push_back(char((v>>(8*j))&255));
    h.update(fields);h.update(checksum);h.update(packed);
    auto digest=h.finish();std::array<unsigned char,32> out{};
    std::copy(digest.begin(),digest.end(),out.begin());return out;
}
S hex(V v){S s;for(unsigned char c:v){s+="0123456789abcdef"[c>>4];s+="0123456789abcdef"[c&15];}return s;}
S record_header(std::uint32_t sec,std::size_t n){S s;for(U v:{U(sec),U(n)})for(unsigned i=0;i<4;++i)s.push_back(char((v>>(8*i))&255));return s;}
void put(S& s,U value,unsigned n){for(unsigned j=0;j<n;++j)s.push_back(char((value>>(8*j))&255));}
void write(std::ostream& out,V data){out.write(data.data(),static_cast<std::streamsize>(data.size()));need(bool(out),"GHXO write failed");}
void put_var(S& s,U v){while(v>=128){s.push_back(char((v&127)|128));v>>=7;}s.push_back(char(v));}
S compress_page(V data){
    S result(compressBound(static_cast<uLong>(data.size())),'\0');uLongf n=static_cast<uLongf>(result.size());
    need(compress2(reinterpret_cast<Bytef*>(result.data()),&n,reinterpret_cast<const Bytef*>(data.data()),static_cast<uLong>(data.size()),9)==Z_OK,"GHO2 compress failed");
    result.resize(n);return result;
}
S encode_locator_page(const std::vector<std::pair<U,U>>& rows){
    need(!rows.empty()&&rows.size()<=256,"GHO2 writer page extent");
    S raw,delta;U a=0,b=0;
    for(auto [x,y]:rows){need(x>=a&&y>=b,"GHO2 writer order");put(raw,x,8);put(raw,y,8);put_var(delta,x-a);put_var(delta,y-b);a=x;b=y;}
    S best(1,'\0');best+=raw;
    auto offer=[&](unsigned mode,V payload){
        S wire(1,char(mode));wire.append(payload);
        if(wire.size()<best.size()||(wire.size()==best.size()&&std::lexicographical_compare(wire.begin(),wire.end(),best.begin(),best.end(),
             [](char a,char b){return static_cast<unsigned char>(a)<static_cast<unsigned char>(b);})))best=std::move(wire);
    };
    offer(1,compress_page(raw));offer(2,delta);offer(3,compress_page(delta));
    auto [x,y]=rows.front();U dx=0,dy=0;
    if(rows.size()>1){dx=rows[1].first-x;dy=rows[1].second-y;}
    bool affine=true;
    for(std::size_t j=1;j<rows.size();++j)
        if(rows[j].first-rows[j-1].first!=dx||rows[j].second-rows[j-1].second!=dy){affine=false;break;}
    if(affine){S fields;for(U v:{x,y,dx,dy})put(fields,v,8);offer(4,fields);}
    return best;
}
struct Stage {
    std::filesystem::path dir;
    explicit Stage(const std::filesystem::path& destination){
        auto parent=destination.parent_path();if(parent.empty())parent=".";
        std::random_device random;
        for(unsigned j=0;j<128;++j){
            auto candidate=parent/(".ghxo-stage-"+std::to_string(random())+"-"+std::to_string(random()));
            std::error_code ec;
            if(std::filesystem::create_directory(candidate,ec)){dir=std::move(candidate);return;}
            if(ec&&ec!=std::errc::file_exists)throw std::filesystem::filesystem_error("GHXO staging",candidate,ec);
        }
        throw std::runtime_error("GHXO staging directory collision");
    }
    ~Stage(){std::error_code ec;std::filesystem::remove_all(dir,ec);}
};
void absent(const std::filesystem::path& path){
    need(!std::filesystem::exists(std::filesystem::symlink_status(path)),"GHXO destination exists");
}
S copy_prefix(const std::filesystem::path& source,const std::filesystem::path& destination,U size){
    std::ifstream in(source,std::ios::binary);std::ofstream out(destination,std::ios::binary|std::ios::trunc);
    need(bool(in)&&bool(out),"GHXO copy open");Hash h;S chunk(1u<<20,'\0');
    while(size){auto n=std::size_t(std::min<U>(size,chunk.size()));
        need(bool(in.read(chunk.data(),static_cast<std::streamsize>(n))),"GHXO copy extent");
        V data(chunk.data(),n);h.update(data);write(out,data);size-=n;}
    out.close();need(bool(out),"GHXO copy close");return h.finish();
}
S inflate_bounded(V data,std::size_t cap){
    S result(cap+1,'\0');z_stream z{};
    need(inflateInit(&z)==Z_OK,"GHO2 inflate init");
    z.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(data.data()));z.avail_in=static_cast<uInt>(data.size());
    z.next_out=reinterpret_cast<Bytef*>(result.data());z.avail_out=static_cast<uInt>(result.size());
    auto r=inflate(&z,Z_FINISH);auto n=z.total_out;bool ok=r==Z_STREAM_END&&!z.avail_in&&n<=cap;
    inflateEnd(&z);need(ok,"GHO2 compressed extent");result.resize(n);return result;
}
struct Choice {S payload;unsigned tag=0;};
std::vector<Choice> research_choices(V raw,const std::vector<unsigned>& local_strides){
    const auto binary_models=binary_entropy_stored_candidates(raw);
    const auto multi_models=multisymbol_entropy_stored_candidates(raw);
    std::vector<Choice> choices(local_strides.size());
    auto offer=[&](std::size_t j,unsigned tag,S payload){
        if(payload.empty())return;
        auto& best=choices[j];
        if(best.payload.empty()||payload.size()<best.payload.size()||(payload.size()==best.payload.size()&&tag<best.tag)){
            best.payload=std::move(payload);best.tag=tag;
        }
    };
    auto offer_multi=[&](std::size_t j,S candidate){
        if(candidate.empty())return;
        auto compact=compact_multisymbol_metadata(raw,candidate);
        offer(j,45,std::move(candidate));offer(j,46,std::move(compact.first));offer(j,47,std::move(compact.second));
    };
    // Single-stride reference retains the original independent
    // construction; only multi-stride batches share replay states.
    if(local_strides.size()==1){
        const std::size_t j=0;const auto local_stride=local_strides[j];
    for(const auto& model:binary_models){
        // Pre-budget the exact tag-43 extent before conversion.
        // If index expansion cannot fit the block limit, skip this model.
        if(model.size()>max_block-8)continue;
        S compact;
        try{compact=compact_entropy_index(model,raw.size(),local_stride);}
        catch(const std::runtime_error& e){if(V(e.what())=="compact payload budget")continue;throw;}
        auto adaptive=adaptive_entropy_index(compact,raw.size());
        offer(j,43,std::move(compact));offer(j,44,std::move(adaptive));
    }
    for(auto& candidate:indexed_multisymbol_from_models(raw,local_stride,multi_models))offer_multi(j,std::move(candidate));

    }else{
        for(const auto& model:binary_models){
            if(model.size()>max_block-8)continue;
            auto candidates=binary_checkpoint_batch(model,raw.size(),local_strides);
            for(std::size_t j=0;j<candidates.size();++j){
                offer(j,43,std::move(candidates[j].first));offer(j,44,std::move(candidates[j].second));
            }
        }
        for(const auto& model:multi_models){
            auto candidates=multisymbol_checkpoint_batch(raw,model,local_strides);
            for(std::size_t j=0;j<candidates.size();++j)offer_multi(j,std::move(candidates[j]));
        }
    }
    auto higher=higher_order_candidates(raw,local_strides);
    for(std::size_t j=0;j<higher.size();++j)for(auto& candidate:higher[j])offer(j,48,std::move(candidate));
    auto wide=wide_entropy_candidates(raw,local_strides);
    for(std::size_t j=0;j<wide.size();++j){
        offer(j,49,std::move(wide[j].first));offer(j,50,std::move(wide[j].second));
    }
    auto sparse=sparse_entropy_family(raw,local_strides);
    for(std::size_t j=0;j<sparse.size();++j)for(auto& candidate:sparse[j])
        offer(j,candidate.first,std::move(candidate.second));
    return choices;
}
U compact_frame_bytes(U count,U raw,U payload){
    auto width=[](U n){U w=1;while(n>=128){n>>=7;++w;}return w;};
    return add(add(33,width(count)+width(raw)),payload);
}
}
void GhxoReader::stable() const{
    need(std::filesystem::file_size(path_)==physical_&&std::filesystem::last_write_time(path_)==mtime_,"GHXO file changed");
}
S GhxoReader::bytes(U offset,std::size_t n){
    need(offset<=physical_&&n<=physical_-offset&&offset<=U(std::numeric_limits<std::streamoff>::max()),"GHXO file extent");
    auto& f=reader_->file_;f.clear();f.seekg(static_cast<std::streamoff>(offset));
    S s(n,'\0');need(bool(f.read(s.data(),static_cast<std::streamsize>(n))),"GHXO short read");return s;
}
U GhxoReader::page_offset(U i){
    need(i<=pages_,"GHO2 page ordinal");return le(bytes(add(directory_,mul(i,8)),8),0,8);
}
void GhxoReader::load_page(U i){
    if(i==page_id_)return;
    need(i<pages_,"GHO2 page ordinal");auto a=page_offset(i),b=page_offset(i+1);
    U count=std::min<U>(256,entries_-i*256);
    need(a>=96&&a<b&&b<=directory_-prefix_&&b-a<=1+count*16,"GHO2 page extent");
    S wire=bytes(prefix_+a,std::size_t(b-a));unsigned mode=static_cast<unsigned char>(wire[0]);
    V data(wire);data.remove_prefix(1);S expanded;
    if(mode==1||mode==3){expanded=inflate_bounded(data,std::size_t(count*(mode==1?16:20)));data=expanded;}
    std::vector<Pair> rows;rows.reserve(std::size_t(count));
    if(mode<=1){
        need(data.size()==count*16,"GHO2 raw page size");
        for(U j=0;j<count;++j)rows.emplace_back(le(data,j*16,8),le(data,j*16+8,8));
    }else if(mode==2||mode==3){
        std::size_t p=0;auto var=[&](){
            U v=0;for(unsigned j=0;j<10;++j){need(p<data.size(),"GHO2 short delta");auto c=static_cast<unsigned char>(data[p++]);
                need(j!=9||c<=1,"GHO2 delta overflow");v|=U(c&127)<<(7*j);
                if(c<128){need(!j||c,"GHO2 noncanonical delta");return v;}}
            throw std::runtime_error("GHO2 unterminated delta");
        };
        U x=0,y=0;for(U j=0;j<count;++j){x=add(x,var());y=add(y,var());rows.emplace_back(x,y);}
        need(p==data.size(),"GHO2 trailing delta");
    }else if(mode==4){
        need(data.size()==32,"GHO2 affine extent");auto x=le(data,0,8),y=le(data,8,8),dx=le(data,16,8),dy=le(data,24,8);
        need(count!=1||(!dx&&!dy),"GHO2 singleton affine");
        for(U j=0;j<count;++j)rows.emplace_back(add(x,mul(j,dx)),add(y,mul(j,dy)));
    }else throw std::runtime_error("GHO2 page mode");
    for(std::size_t j=1;j<rows.size();++j)need(rows[j].first>=rows[j-1].first&&rows[j].second>=rows[j-1].second,"GHO2 unordered page");
    page_=std::move(rows);page_id_=i;
}
GhxoReader::Pair GhxoReader::locator(U bucket){
    need(bucket<entries_,"GHO2 locator ordinal");load_page(bucket/256);return page_.at(std::size_t(bucket%256));
}
GhxoReader::GhxoReader(const std::filesystem::path& path,U budget,U authentication_budget)
    :GhxoReader(path,budget,authentication_budget,nullptr){}
GhxoReader::GhxoReader(const std::filesystem::path& path,U budget,U authentication_budget,const PrefixProof* proof,const FrameProof* frame_proof):path_(path){
    physical_=std::filesystem::file_size(path_);mtime_=std::filesystem::last_write_time(path_);
    need(physical_>=60+136+24&&physical_<=U(std::numeric_limits<std::streamoff>::max()),"GHXO physical extent");
    // Parse the fixed trailer before constructing the bounded ordinary reader.
    std::ifstream trailer(path_,std::ios::binary);trailer.seekg(static_cast<std::streamoff>(physical_-24));
    S tail(24,'\0');need(bool(trailer.read(tail.data(),24))&&V(tail).substr(0,4)=="GHXO","GHXO trailer");
    version_=unsigned(le(tail,4,4));prefix_=le(tail,8,8);index_=le(tail,16,8);
    need((version_>=1&&version_<=5)&&prefix_>=60&&index_>=136&&add(add(prefix_,index_),24)==physical_,"GHXO trailer extent");
    reader_.reset(new Reader(path_,false,prefix_));
    need(bytes(physical_-24,24)==tail,"GHXO trailer changed");
    if(version_>=2)need(reader_->revision()==4&&!reader_->indexed(),"GHXO indexed layout");
    auto header=bytes(prefix_,96);
    need(V(header).substr(0,4)=="GHO2","GHO2 header");stride_=unsigned(le(header,4,4));
    need(stride_ok(stride_)&&le(header,8,8)==notes()&&notes()<=budget&&le(header,16,8)==reader_->blocks()&&le(header,24,8)==prefix_,"GHO2 source counters");
    entries_=ceildiv(notes(),stride_);pages_=ceildiv(entries_,256);
    U table=mul(add(pages_,1),8);need(index_>=128&&table<=index_-128,"GHO2 directory extent");
    directory_=prefix_+index_-32-table;
    need(page_offset(0)==96&&page_offset(pages_)==directory_-prefix_,"GHO2 directory boundaries");
    auto hash_range=[&](U pos,U count){
        Hash h;while(count){auto n=std::size_t(std::min<U>(count,1u<<20));h.update(bytes(pos,n));pos+=n;count-=n;}return h.finish();
    };
    const auto actual_prefix_hash=hash_range(0,prefix_);
    need(actual_prefix_hash==header.substr(32,32),"GHXO prefix digest");
    need(hash_range(prefix_+96,index_-128)==bytes(prefix_+index_-32,32),"GHO2 index digest");
    need(!(proof&&frame_proof),"GHXO ambiguous verification proof");
    if(version_==2){Hash metadata;metadata.update(reader_->chart_json());metadata_hash_=hex(metadata.finish());}
    if(frame_proof){
        // Repage changes the directory/manifest extent, not the ordered
        // physical frames or chart skeleton. Bind both independently.
        need(!authentication_budget&&version_==2&&frame_proof->notes==notes()&&
             frame_proof->blocks==reader_->blocks()&&frame_proof->metadata_sha256==metadata_hash_&&
             frame_proof->record_sha256==hex(header.substr(64,32)),"GHXO frame proof metadata mismatch");
        Hash frames;U first=0,bucket=0;
        for(std::size_t block=0;block<reader_->blocks();++block){
            auto f=reader_->read_frame(block,budget-first);
            auto d=frame_digest(f.codec,f.count,f.raw_size,f.checksum,f.packed);
            frames.update(V(reinterpret_cast<const char*>(d.data()),d.size()));
            const U end=add(first,f.count);need(end<=notes(),"GHXO frame proof count");
            while(bucket<entries_&&bucket*U(stride_)<end){
                need(bucket*U(stride_)>=first&&locator(bucket)==Pair(block,first),"GHO2 frame proof locator mismatch");++bucket;
            }
            first=end;
        }
        frames_hash_=hex(frames.finish());
        need(first==notes()&&bucket==entries_&&frames_hash_==frame_proof->frames_sha256,"GHXO frame proof sequence mismatch");
        record_hash_=frame_proof->record_sha256;stable();page_.clear();page_id_=~U(0);return;
    }
    if(proof){
        // A private optimizer proof binds the whole immutable prefix,
        // including frame boundaries, compressed payloads and chart metadata.
        // Never trust a digest supplied solely by the new wrapper.
        need(!authentication_budget&&version_==2&&proof->bytes==prefix_&&proof->notes==notes()&&
             proof->blocks==reader_->blocks()&&proof->prefix_sha256==hex(actual_prefix_hash)&&
             proof->record_sha256==hex(header.substr(64,32)),"GHXO verified prefix proof mismatch");
        U first=0,bucket=0;
        for(std::size_t block=0;block<reader_->blocks();++block){
            auto frame=reader_->read_frame(block,budget-first,false);
            const U end=add(first,frame.count);need(end<=notes(),"GHXO proof note count");
            while(bucket<entries_&&bucket*U(stride_)<end){
                need(bucket*U(stride_)>=first&&locator(bucket)==Pair(block,first),"GHO2 proof locator mismatch");++bucket;
            }
            first=end;
        }
        need(first==notes()&&bucket==entries_,"GHXO proof locator coverage");
        record_hash_=proof->record_sha256;stable();page_.clear();page_id_=~U(0);return;
    }
    authenticate_=reader_->blocks()<=authentication_budget/sizeof(VerifiedFrame)&&authentication_budget!=0;
    if(authenticate_){
        verified_.reserve(reader_->blocks());
        if(authentication_bytes()>authentication_budget){std::vector<VerifiedFrame>().swap(verified_);authenticate_=false;}
    }
    Hash records,frames;U first=0,bucket=0,previous=0;bool have=false;
    reader_->validate_sections();
    for(std::size_t block=0;block<reader_->blocks();++block){
        auto frame=reader_->read_frame(block,budget-first);
        U found=0;Hash block_hash;
        auto visit=[&](const NoteRecord& note){
            need((!have||note.section>=previous)&&note.section<reader_->sections()&&reader_->section_has_notes(note.section),"GHXO section order");
            validate_note_json(note.json);auto h=record_header(note.section,note.json.size());
            records.update(h);records.update(note.json);block_hash.update(h);block_hash.update(note.json);
            ++found;previous=note.section;have=true;
        };
        if(version_>=3){
            need((frame.codec==54&&V(frame.packed).substr(0,4)=="GHE4")||
                 (version_>=4&&frame.codec==55&&V(frame.packed).substr(0,4)=="GHE5")||
                 (version_==5&&frame.codec==56&&V(frame.packed).substr(0,4)=="GHE6"),"GHXO explicit profile mismatch");
            ExplicitIdView v(frame.packed,frame.raw_size);
            need(v.rows()==frame.count,"GHXO explicit ID count");
            v.verify(frame.checksum,[&](const ExplicitIdView::Record& r){visit({r.section,r.note});});
            const auto stats=v.audit();
            need(stats.explicit_ids==found&&stats.logical_id_bits==mul(found,v.width()),"GHXO explicit ID audit");
            audit_.explicit_ids=add(audit_.explicit_ids,stats.explicit_ids);
            audit_.logical_id_bits=add(audit_.logical_id_bits,stats.logical_id_bits);
            audit_.packed_id_bytes=add(audit_.packed_id_bytes,stats.packed_id_bytes);
            audit_.verified_id_pages=add(audit_.verified_id_pages,stats.verified_pages);
            audit_.stored_page_bytes=add(audit_.stored_page_bytes,stats.stored_page_bytes);
            audit_.explicit_directory_bytes=add(audit_.explicit_directory_bytes,stats.directory_bytes);
            audit_.explicit_dictionary_bytes=add(audit_.explicit_dictionary_bytes,stats.dictionary_bytes);
            audit_.explicit_header_bytes=add(audit_.explicit_header_bytes,stats.header_bytes);
            audit_.width_counts.at(v.width())=add(audit_.width_counts.at(v.width()),found);
            unsigned stride_id=0;while(stride_id<5&&(U(256)<<(2*stride_id))!=v.stride())++stride_id;
            need(stride_id<5,"explicit audit stride");
            ++audit_.stride_counts.at(stride_id);
            const U page_bytes=ceildiv(mul(std::min<U>(v.rows(),v.stride()),v.width()),8);
            audit_.max_raw_page_bytes=std::max(audit_.max_raw_page_bytes,page_bytes);
        }else if(version_==2&&frame.codec>=45&&frame.codec<=53){
            IndexedEntropyView v(frame.codec,frame.packed,frame.raw_size);
            need(v.rows()==frame.count,"GHXO multisymbol count");
            v.verify(frame.checksum,[&](const IndexedEntropyView::Record& r){visit({r.section,r.note});});
        }else if(version_==2&&(frame.codec==43||frame.codec==44)){
            CompactEntropyView v(frame.packed,frame.raw_size,frame.codec==44);
            need(v.notes()==frame.count,"GHXO entropy count");
            v.visit_records([&](std::uint32_t s,V j){visit({s,j});});
        }else reader_->visit_block(block,visit,budget-first);
        need(found==frame.count&&block_hash.finish()==frame.checksum,"GHXO raw block digest");
        const U frame_bytes=reader_->base_revision()>=4?
            compact_frame_bytes(frame.count,frame.raw_size,frame.packed.size()):add(52,frame.packed.size());
        const U header_bytes=frame_bytes-frame.packed.size();
        auto& tag=audit_.codecs.at(frame.codec);
        ++tag.blocks;tag.notes=add(tag.notes,found);tag.raw_bytes=add(tag.raw_bytes,frame.raw_size);
        tag.payload_bytes=add(tag.payload_bytes,frame.packed.size());tag.header_bytes=add(tag.header_bytes,header_bytes);
        ++audit_.blocks;audit_.notes=add(audit_.notes,found);audit_.raw_bytes=add(audit_.raw_bytes,frame.raw_size);
        audit_.payload_bytes=add(audit_.payload_bytes,frame.packed.size());audit_.header_bytes=add(audit_.header_bytes,header_bytes);
        if(version_==2&&frame.codec>=43&&frame.codec<=53)audit_.indexed_notes=add(audit_.indexed_notes,found);
        U end=add(first,found);need(end<=notes(),"GHXO total");
        if(authenticate_||version_==2){
            auto d=frame_digest(frame.codec,frame.count,frame.raw_size,frame.checksum,frame.packed);
            if(version_==2)frames.update(V(reinterpret_cast<const char*>(d.data()),d.size()));
            if(authenticate_)verified_.push_back({first,found,d});
        }
        while(bucket<entries_&&bucket*U(stride_)<end){
            need(bucket*U(stride_)>=first&&locator(bucket)==Pair(block,first),"GHO2 locator mismatch");++bucket;
        }
        first=end;
    }
    auto hash=records.finish();need(first==notes()&&bucket==entries_&&hash==header.substr(64,32),"GHXO record digest");
    if(version_==2)frames_hash_=hex(frames.finish());
    record_hash_=hex(hash);stable();page_.clear();page_id_=~U(0);
    need(!authenticate_||verified_.size()==reader_->blocks(),"GHXO verified frame count");
    const auto frame_bytes=add(audit_.payload_bytes,audit_.header_bytes);
    need(audit_.notes==notes()&&audit_.blocks==reader_->blocks()&&frame_bytes<=prefix_&&
         frame_bytes==reader_->note_region_end()-8,"GHXO physical audit extent");
    audit_.prefix_other_bytes=prefix_-frame_bytes;audit_.index_bytes=index_;audit_.trailer_bytes=24;
    audit_.total_bytes=physical_;
    if(version_>=3){
        need(audit_.explicit_ids==notes()&&audit_.logical_id_bits>=notes()&&
             add(add(audit_.stored_page_bytes,audit_.explicit_directory_bytes),
                 add(audit_.explicit_dictionary_bytes,audit_.explicit_header_bytes))==audit_.payload_bytes,
             "GHXO explicit physical audit");
    }
    audit_.verified=true;
}
U GhxoReader::append_global_index(Reader& reader,const std::filesystem::path& candidate,
        const std::filesystem::path& spool,U size,V prefix_hash,V record_hash,unsigned stride,U budget,unsigned version){
    const U notes=reader.declared_notes(),blocks=reader.blocks();
        std::ofstream out(candidate,std::ios::binary|std::ios::app),offsets(spool,std::ios::binary|std::ios::trunc);
        need(bool(out)&&bool(offsets),"GHXO append open");
        S header="GHO2";put(header,stride,4);put(header,notes,8);put(header,blocks,8);put(header,size,8);header.append(prefix_hash);header.append(record_hash);
        write(out,header);U pos=header.size(),first=0,bucket=0,entries=ceildiv(notes,stride);
        Hash index_hash;std::vector<Pair> page;page.reserve(256);
        auto offset=[&](U x){S s;put(s,x,8);write(offsets,s);};
        auto flush=[&](){
            if(page.empty())return;
            auto wire=encode_locator_page(page);offset(pos);write(out,wire);index_hash.update(wire);pos=add(pos,wire.size());page.clear();
        };
        for(std::size_t block=0;block<reader.blocks();++block){
            auto count=reader.read_frame(block,budget-first,false).count;auto end=add(first,count);
            need(end<=notes,"GHXO writer block total");
            while(bucket<entries&&bucket*U(stride)<end){
                need(bucket*U(stride)>=first,"GHXO writer locator coverage");
                page.emplace_back(block,first);++bucket;if(page.size()==256)flush();
            }
            first=end;
        }
        need(first==notes&&bucket==entries,"GHXO writer locator count");flush();offset(pos);
        offsets.close();need(bool(offsets),"GHXO directory close");
        std::ifstream directory(spool,std::ios::binary);need(bool(directory),"GHXO directory open");
        U left=mul(add(ceildiv(entries,256),1),8);S chunk(1u<<20,'\0');
        while(left){auto n=std::size_t(std::min<U>(left,chunk.size()));
            need(bool(directory.read(chunk.data(),static_cast<std::streamsize>(n))),"GHXO directory extent");
            V data(chunk.data(),n);write(out,data);index_hash.update(data);pos=add(pos,n);left-=n;}
        need(directory.peek()==std::char_traits<char>::eof(),"GHXO trailing directory");
        write(out,index_hash.finish());U index_bytes=add(pos,32);
        S trailer="GHXO";put(trailer,version,4);put(trailer,size,8);put(trailer,index_bytes,8);write(out,trailer);
        out.close();need(bool(out),"GHXO writer close");
    return index_bytes;
}
GhxoReader::WriteReport GhxoReader::embed_v1(const std::filesystem::path& source,const std::filesystem::path& destination,
                                                unsigned stride,U budget){
    need(stride_ok(stride),"GHXO writer stride");absent(destination);
    const U size=std::filesystem::file_size(source);const auto time=std::filesystem::last_write_time(source);
    need(size>=60&&size<=U(std::numeric_limits<std::streamoff>::max()),"GHXO source extent");
    Stage stage(destination);const auto candidate=stage.dir/"candidate";const auto spool=stage.dir/"directory";
    const auto source_hash=copy_prefix(source,candidate,size);
    need(std::filesystem::file_size(source)==size&&std::filesystem::last_write_time(source)==time,"GHXO source changed");
    U notes=0,blocks=0,index_bytes=0;S record_hash;
    {
        Reader reader(candidate,false);
        notes=reader.declared_notes();blocks=reader.blocks();need(notes<=budget,"GHXO writer budget");
        Hash records;
        need(reader.visit_all([&](const NoteRecord& n){records.update(record_header(n.section,n.json.size()));records.update(n.json);},budget)==notes,"GHXO writer count");
        record_hash=records.finish();
        index_bytes=append_global_index(reader,candidate,spool,size,source_hash,record_hash,stride,budget,1);
    }
    U total=add(add(size,index_bytes),24);
    {
        GhxoReader checked(candidate,budget,0);
        need(checked.version()==1&&checked.notes()==notes&&checked.record_hash()==hex(record_hash)&&
             std::filesystem::file_size(candidate)==total,"GHXO writer final verification");
    }
    need(std::filesystem::file_size(source)==size&&std::filesystem::last_write_time(source)==time,"GHXO source changed");
    // Atomic no-replace publication on a filesystem that supports hard links.
    std::filesystem::create_hard_link(candidate,destination);
    return {notes,blocks,size,index_bytes,total,hex(record_hash)};
}
GhxoReader::WriteReport GhxoReader::embed_v3(const std::filesystem::path& source,const std::filesystem::path& destination,
        unsigned global_stride,unsigned local_stride,U budget,std::size_t raw_target,unsigned version,std::size_t max_page_bytes,unsigned partition_tiles,unsigned adaptive_max_stride){
    need(version>=3&&version<=5,"GHXO explicit writer version");
    need(stride_ok(global_stride)&&(local_stride==0||local_stride==256||local_stride==1024||local_stride==4096||
         local_stride==16384||local_stride==65536)&&(raw_target==4u*1024*1024||raw_target==7u*1024*1024)&&
         max_page_bytes>=1&&max_page_bytes<=98304&&partition_tiles>=1&&partition_tiles<=8&&
         (adaptive_max_stride==256||adaptive_max_stride==1024||adaptive_max_stride==4096||
          adaptive_max_stride==16384||adaptive_max_stride==65536),
         "GHXO v3 writer options");
    absent(destination);Stage stage(destination);const auto candidate=stage.dir/"explicit";
    const auto size=std::filesystem::file_size(source);const auto time=std::filesystem::last_write_time(source);
    U notes=0,blocks=0,logical=0,max_page_seen=0;std::array<U,5> strides{};S skeleton,expected;
    {
        Reader reader(source,false);
        need(reader.base_revision()==3||reader.base_revision()==4,"GHXO v3 untrained paged source");
        notes=reader.declared_notes();need(notes<=budget,"GHXO v3 note budget");skeleton=reader.chart_json();
        WriterOptions options;options.page_rows=reader.directory_page_rows();options.compact_blocks=true;options.max_notes=budget;
        std::ofstream out(candidate,std::ios::binary|std::ios::trunc);need(bool(out),"GHXO v3 prefix open");
        Writer writer(out,options);Hash records;U seen=0;
        // Match upstream reblocking: preserve source block boundaries and
        // split further at the selected raw target or 4096 distinct exact keys.
        // 4 MiB matches upstream; 7 MiB keeps headroom for ID/page metadata.
        for(std::size_t i=0;i<reader.blocks();++i){
            auto block=reader.read_verified_block(i,budget-seen);
            auto raw=block.raw_records();records.update(raw);
            std::size_t start=0,pos=0;U rows=0;
            std::unordered_set<V> keys;
            struct Selected {S wire;U page=0;unsigned id=0,width=0;};
            auto select=[&](V part,U count,unsigned width){
                Selected result;result.width=width;
                need(width>=1&&width<=12,"GHXO explicit ID width");
                for(unsigned id=0;id<5;++id){
                    const unsigned stride=256u<<(2*id);
                    if(local_stride?local_stride!=stride:stride>adaptive_max_stride)continue;
                    const U page=ceildiv(mul(std::min<U>(count,stride),width),8);
                    if(page>max_page_bytes)continue;
                    auto candidate=encode_explicit_ids(part,stride,version>=4);
                    if(candidate.empty())continue;
                    if(version==5)candidate=compact_explicit_header(candidate,part);
                    auto rank=std::make_tuple(candidate.size(),page,stride,candidate.at(3));
                    auto current=std::make_tuple(result.wire.size(),result.page,256u<<(2*result.id),result.wire.empty()?'0':result.wire.at(3));
                    if(result.wire.empty()||rank<current){
                        result.wire=std::move(candidate);result.page=page;result.id=id;
                    }
                }
                return result;
            };
            auto emit=[&](V part,U count,Selected chosen){
                need(!chosen.wire.empty(),"no explicit stride fits page byte budget");
                Hash h;h.update(part);auto sha=h.finish();
                max_page_seen=std::max(max_page_seen,chosen.page);++strides[chosen.id];
                logical=add(logical,mul(count,chosen.width));
                auto& wire=chosen.wire;
                writer.append_research_frame(wire.at(3)=='6'?56:wire.at(3)=='5'?55:54,count,part.size(),sha,wire);
                ++blocks;seen=add(seen,count);
            };
            auto flush=[&](){
                if(!rows)return;
                auto part=raw.substr(start,pos-start);
                const unsigned width=std::max(1u,unsigned(std::bit_width(keys.size()-1)));
                if(partition_tiles==1){
                    emit(part,rows,select(part,rows,width));
                }else{
                    // The original greedy interval remains an edge of the
                    // finite graph. At most eight tiles / 36 exact edges.
                    // Split only at original record boundaries, never alter
                    // any note. Cache costs and parent links, not payloads.
                    std::vector<std::size_t> cuts{0};
                    std::vector<U> ordinals{0};
                    const U tile=ceildiv(rows,partition_tiles);
                    U ordinal=0;std::size_t offset=0;
                    while(offset<part.size()){
                        auto n=le(part,offset+4,4);
                        need(n>0&&n<=part.size()-offset-8,"strict partition extent");
                        offset+=8+std::size_t(n);++ordinal;
                        if(ordinal%tile==0&&ordinal<rows){cuts.push_back(offset);ordinals.push_back(ordinal);}
                    }
                    need(ordinal==rows,"strict partition row count");
                    cuts.push_back(part.size());ordinals.push_back(rows);
                    const auto n=cuts.size()-1;
                    need(n>=1&&n<=partition_tiles,"strict partition grid");
                    std::vector<U> costs(n+1,std::numeric_limits<U>::max());
                    std::vector<std::size_t> parent(n+1,0),parts(n+1,n+1);
                    costs[0]=0;parts[0]=0;
                    auto width_of=[&](V data){
                        std::unordered_set<V> distinct;
                        std::size_t p=0;
                        while(p<data.size()){
                            auto len=le(data,p+4,4);
                            need(len>0&&len<=data.size()-p-8,"strict edge record extent");
                            auto end=p+8+std::size_t(len);distinct.insert(data.substr(p,end-p));p=end;
                        }
                        return std::max(1u,unsigned(std::bit_width(distinct.size()-1)));
                    };
                    for(std::size_t i=0;i<n;++i){
                        if(costs[i]==std::numeric_limits<U>::max())continue;
                        for(std::size_t j=i+1;j<=n;++j){
                            auto data=part.substr(cuts[i],cuts[j]-cuts[i]);auto count=ordinals[j]-ordinals[i];
                            auto candidate=select(data,count,width_of(data));
                            if(candidate.wire.empty())continue;
                            auto next=add(costs[i],compact_frame_bytes(count,data.size(),candidate.wire.size()));
                            if(next<costs[j]||(next==costs[j]&&parts[i]+1<parts[j])){
                                costs[j]=next;parent[j]=i;parts[j]=parts[i]+1;
                            }
                        }
                    }
                    need(costs[n]!=std::numeric_limits<U>::max(),"no strict partition fits page budget");
                    std::vector<std::pair<std::size_t,std::size_t>> edges;
                    for(std::size_t j=n;j;){auto i=parent[j];need(i<j,"strict partition path");edges.emplace_back(i,j);j=i;}
                    std::reverse(edges.begin(),edges.end());U actual_cost=0;
                    for(auto [i,j]:edges){
                        auto data=part.substr(cuts[i],cuts[j]-cuts[i]);auto count=ordinals[j]-ordinals[i];
                        auto candidate=select(data,count,width_of(data));
                        need(!candidate.wire.empty(),"strict partition replay");
                        actual_cost=add(actual_cost,compact_frame_bytes(count,data.size(),candidate.wire.size()));
                        emit(data,count,std::move(candidate));
                    }
                    need(actual_cost==costs[n],"strict partition exact replay cost");
                }
                start=pos;rows=0;keys.clear();
            };
            while(pos<raw.size()){
                auto n=le(raw,pos+4,4);need(n>0&&n<=max_note&&n<=raw.size()-pos-8,"GHXO v3 source record");
                auto end=pos+8+std::size_t(n);auto key=raw.substr(pos,end-pos);
                if(rows&&(end-start>raw_target||(!keys.contains(key)&&keys.size()==4096)))flush();
                keys.insert(key);++rows;pos=end;
            }
            flush();
        }
        need(seen==notes&&writer.finish(skeleton)==notes,"GHXO v3 prefix count");
        out.close();need(bool(out),"GHXO v3 prefix close");expected=records.finish();
    }
    const U prefix=std::filesystem::file_size(candidate);U index_bytes=0;
    {
        Reader reader(candidate,false);
        need(reader.declared_notes()==notes&&reader.blocks()==blocks&&reader.chart_json()==skeleton,"GHXO v3 prefix metadata");
        Hash hash;std::ifstream in(candidate,std::ios::binary);need(bool(in),"GHXO v3 prefix hash open");
        S chunk(1u<<20,'\0');U left=prefix;
        while(left){auto n=std::size_t(std::min<U>(left,chunk.size()));
            need(bool(in.read(chunk.data(),static_cast<std::streamsize>(n))),"GHXO v3 prefix hash extent");hash.update(V(chunk.data(),n));left-=n;}
        index_bytes=append_global_index(reader,candidate,stage.dir/"directory",prefix,hash.finish(),expected,global_stride,budget,version);
    }
    const U total=add(add(prefix,index_bytes),24);
    {
        GhxoReader verify(candidate,budget,0);const auto& a=verify.physical_audit();
        need(verify.version()==version&&verify.record_hash()==hex(expected)&&verify.reader_->chart_json()==skeleton&&
             a.notes==notes&&a.blocks==blocks&&a.explicit_ids==notes&&a.logical_id_bits==logical&&a.total_bytes==total&&
             a.stride_counts==strides&&a.max_raw_page_bytes==max_page_seen&&max_page_seen<=max_page_bytes,
             "GHXO v3 final verification");
    }
    need(std::filesystem::file_size(source)==size&&std::filesystem::last_write_time(source)==time,"GHXO v3 source changed");
    std::filesystem::create_hard_link(candidate,destination);return {notes,blocks,prefix,index_bytes,total,hex(expected)};
}
GhxoReader::StrictOptimization GhxoReader::optimize_v3(const std::filesystem::path& source,
        const std::filesystem::path& destination,unsigned max_global,unsigned max_local,U budget,unsigned version,unsigned max_partition_tiles){
    need(version>=3&&version<=5&&max_partition_tiles>=1&&max_partition_tiles<=8,"GHXO explicit optimizer version/tiles");
    need(stride_ok(max_global)&&(max_local==256||max_local==1024||max_local==4096||
         max_local==16384||max_local==65536),"GHXO v3 optimizer options");
    absent(destination);Stage stage(destination);const auto winner=stage.dir/"winner";
    const auto source_size=std::filesystem::file_size(source);const auto source_time=std::filesystem::last_write_time(source);
    StrictOptimization result{};S expected;bool have=false;U notes=0;
    std::vector<unsigned> tile_options{1},local_options{256,1024,4096,16384,65536};
    if(max_partition_tiles>1){tile_options.push_back(max_partition_tiles);local_options.push_back(0);}
    // Keep every original fixed-stride candidate. Add a bounded adaptive
    // stride and exact partition candidate without changing the old API's
    // default search. The adaptive selector honors max_local as well.
    for(std::size_t target:{4u<<20,7u<<20})for(unsigned tiles:tile_options)for(unsigned local:local_options){
        if(local>max_local)continue;
        const auto seed=stage.dir/"seed";
        auto first=embed_v3(source,seed,256,local,budget,target,version,98304,tiles,max_local);
        ++result.prefix_builds;
        if(!have){expected=first.record_sha256;notes=first.notes;}
        need(first.record_sha256==expected&&first.notes==notes,"GHXO v3 optimizer source identity");
        auto offer=[&](unsigned global,const WriteReport& report,const std::filesystem::path& path){
            need(report.record_sha256==expected&&report.notes==notes&&report.total_bytes==std::filesystem::file_size(path),
                 "GHXO v3 optimizer candidate identity");
            StrictCandidate c{target,global,local,report,tiles};result.candidates.push_back(c);
            if(!have||report.total_bytes<result.winner.report.total_bytes){
                if(have)std::filesystem::remove(winner);
                std::filesystem::create_hard_link(path,winner);result.winner=c;have=true;
            }
        };
        offer(256,first,seed);
        for(unsigned global:{1024u,4096u}){
            if(global>max_global)continue;
            const auto trial=stage.dir/"trial";
            const auto sha=copy_prefix(seed,trial,first.prefix_bytes);
            U index_bytes=0;
            {
                Reader reader(trial,false);
                need(reader.blocks()==first.blocks&&reader.declared_notes()==first.notes,"GHXO v3 reindex metadata");
                // The seed was fully verified by embed_v3. Obtain the raw
                // digest from the verified GHO2 header, not a textual parse.
                std::ifstream in(seed,std::ios::binary);in.seekg(static_cast<std::streamoff>(first.prefix_bytes+64));
                S digest(32,'\0');need(bool(in.read(digest.data(),32))&&hex(digest)==expected,"GHXO v3 seed digest");
                index_bytes=append_global_index(reader,trial,stage.dir/"directory",first.prefix_bytes,sha,digest,global,budget,version);
            }
            WriteReport report{notes,first.blocks,first.prefix_bytes,index_bytes,add(add(first.prefix_bytes,index_bytes),24),expected};
            {
                GhxoReader checked(trial,budget,0);
                need(checked.version()==version,"GHXO explicit reindex version");
                checked.verify_individual_notes(notes,expected);
            }
            ++result.index_reuses;offer(global,report,trial);std::filesystem::remove(trial);
        }
        std::filesystem::remove(seed);
    }
    need(have&&std::filesystem::file_size(source)==source_size&&std::filesystem::last_write_time(source)==source_time,
         "GHXO v3 optimizer source changed");
    {
        GhxoReader checked(winner,budget,0);
        need(checked.version()==version,"GHXO explicit optimizer final version");
        checked.verify_individual_notes(notes,expected);
    }
    std::filesystem::create_hard_link(winner,destination);return result;
}
GhxoReader::V2Report GhxoReader::embed_v2(const std::filesystem::path& source,const std::filesystem::path& destination,
                                                 unsigned global_stride,unsigned local_stride,U budget,bool force,std::size_t page_rows){
    return embed_v2_batch(source,{destination},global_stride,{local_stride},budget,force,page_rows).front();
}
std::vector<GhxoReader::V2Report> GhxoReader::embed_v2_batch(const std::filesystem::path& source,
        const std::vector<std::filesystem::path>& destinations,unsigned global_stride,
        const std::vector<unsigned>& local_strides,U budget,bool force,std::size_t page_rows){
    need(stride_ok(global_stride)&&page_rows<=4096&&!local_strides.empty()&&local_strides.size()<=3&&
         destinations.size()==local_strides.size(),"GHXO batch options");
    for(std::size_t j=0;j<local_strides.size();++j){
        need(stride_ok(local_strides[j])&&(!j||local_strides[j]>local_strides[j-1]),"GHXO batch strides");
        absent(destinations[j]);
        need(destinations[j].parent_path()==destinations.front().parent_path(),"GHXO batch destination parent");
    }
    const U original_size=std::filesystem::file_size(source);const auto time=std::filesystem::last_write_time(source);
    Stage stage(destinations.front());
    struct Output {
        std::filesystem::path path;
        std::unique_ptr<std::ofstream> stream;
        std::unique_ptr<Writer> writer;
        U indexed_blocks=0,indexed_notes=0;
    };
    std::vector<Output> outputs;outputs.reserve(local_strides.size());
    U notes=0,blocks=0;S expected,skeleton;
    {
        Reader reader(source,false);
        need(reader.base_revision()==3||reader.base_revision()==4,"GHXO v2 source requires untrained paged archive");
        notes=reader.declared_notes();blocks=reader.blocks();need(notes<=budget,"GHXO v2 writer budget");
        skeleton=reader.chart_json();
        WriterOptions options;options.page_rows=page_rows?page_rows:reader.directory_page_rows();options.compact_blocks=true;options.max_notes=budget;
        for(auto stride:local_strides){
            Output output;output.path=stage.dir/("prefix-"+std::to_string(stride));
            output.stream=std::make_unique<std::ofstream>(output.path,std::ios::binary|std::ios::trunc);
            need(bool(*output.stream),"GHXO batch prefix open");output.writer=std::make_unique<Writer>(*output.stream,options);
            outputs.push_back(std::move(output));
        }
        Hash records;U seen=0;
        for(std::size_t i=0;i<reader.blocks();++i){
            auto block=reader.read_verified_block(i,budget-seen);
            auto raw=block.raw_records();records.update(raw);
            auto frame=reader.read_frame(i,budget-seen);
            // Train and encode every eligible model once for this physical block.
            // Retain all models, not only the winning model of the first stride.
            auto choices=research_choices(raw,local_strides);
            for(std::size_t j=0;j<outputs.size();++j){
                auto& output=outputs[j];auto& best=choices[j].payload;const auto tag=choices[j].tag;
            if(!best.empty()&&(force||best.size()<frame.packed.size())){
                if(tag>=45&&tag<=53){
                    IndexedEntropyView view(tag,best,raw.size());
                    need(view.rows()==block.notes(),"GHXO v2 multisymbol count");view.verify(frame.checksum);
                }else{
                    CompactEntropyView view(best,raw.size(),tag==44);
                    Hash h;view.visit_records([&](std::uint32_t s,V j){h.update(record_header(s,j.size()));h.update(j);});
                    need(view.notes()==block.notes()&&h.finish()==frame.checksum,"GHXO v2 chosen inverse");
                }
                output.writer->append_indexed_research_block(block,tag,best);++output.indexed_blocks;output.indexed_notes=add(output.indexed_notes,block.notes());
            }else output.writer->append_verified_block(block);
            }
            seen=add(seen,block.notes());
        }
        need(seen==notes,"GHXO batch source count");expected=records.finish();
        for(auto& output:outputs){
            need(output.writer->finish(skeleton)==notes,"GHXO batch writer count");
            output.writer.reset();output.stream->close();need(bool(*output.stream),"GHXO batch prefix close");
            output.stream.reset();
        }
    }
    std::vector<V2Report> reports;reports.reserve(outputs.size());
    for(const auto& output:outputs){
        const auto& candidate=output.path;const auto spool=stage.dir/"directory";
        const U size=std::filesystem::file_size(candidate);U index_bytes=0;S prefix_digest;
        {
            Reader reader(candidate,false);
            need(reader.declared_notes()==notes&&reader.blocks()==blocks&&reader.chart_json()==skeleton,"GHXO v2 prefix metadata");
            Hash hash;std::ifstream in(candidate,std::ios::binary);need(bool(in),"GHXO v2 prefix hash open");
            S chunk(1u<<20,'\0');U left=size;
            while(left){auto n=std::size_t(std::min<U>(left,chunk.size()));
                need(bool(in.read(chunk.data(),static_cast<std::streamsize>(n))),"GHXO v2 prefix hash extent");hash.update(V(chunk.data(),n));left-=n;}
            prefix_digest=hash.finish();
            index_bytes=append_global_index(reader,candidate,spool,size,prefix_digest,expected,global_stride,budget,2);
        }
        const U total=add(add(size,index_bytes),24);
        {
            GhxoReader checked(candidate,budget,0);
            need(checked.version()==2&&checked.notes()==notes&&checked.record_hash()==hex(expected)&&
                 checked.reader_->chart_json()==skeleton&&std::filesystem::file_size(candidate)==total,"GHXO v2 final verification");
            reports.push_back({{notes,blocks,size,index_bytes,total,hex(expected)},output.indexed_blocks,
                               output.indexed_notes,hex(prefix_digest),checked.frames_hash_,checked.metadata_hash_});
        }
    }
    need(std::filesystem::file_size(source)==original_size&&std::filesystem::last_write_time(source)==time,"GHXO v2 source changed");
    // All candidates have passed before publication. Multi-output callers
    // use only private optimizer staging; public embed has one destination.
    for(std::size_t j=0;j<outputs.size();++j)std::filesystem::create_hard_link(outputs[j].path,destinations[j]);
    return reports;
}
GhxoReader::V2Report GhxoReader::repage_v2(const std::filesystem::path& source,const std::filesystem::path& destination,
        unsigned global_stride,std::size_t page_rows,U budget,const V2Report& verified){
    need(stride_ok(global_stride)&&page_rows>0&&page_rows<=4096,"GHXO repage options");absent(destination);
    Stage stage(destination);const auto candidate=stage.dir/"candidate",spool=stage.dir/"directory";
    U notes=0,blocks=0,indexed_notes=0,indexed_blocks=0;S skeleton,expected,expected_hex;
    {
        const PrefixProof proof{verified.archive.prefix_bytes,verified.archive.notes,verified.archive.blocks,
                                verified.prefix_sha256,verified.archive.record_sha256};
        GhxoReader checked(source,budget,0,&proof);need(checked.version()==2,"GHXO repage requires v2");
        auto& reader=*checked.reader_;notes=checked.notes();blocks=reader.blocks();
        skeleton=reader.chart_json();expected=checked.bytes(checked.prefix_+64,32);expected_hex=checked.record_hash();
        need(hex(expected)==expected_hex,"GHXO repage source digest");
        std::ofstream out(candidate,std::ios::binary|std::ios::trunc);need(bool(out),"GHXO repage open");
        WriterOptions options;options.page_rows=page_rows;options.compact_blocks=true;options.max_notes=budget;
        Writer writer(out,options);U seen=0;
        for(std::size_t i=0;i<reader.blocks();++i){
            auto frame=reader.read_frame(i,budget-seen);
            writer.append_research_frame(frame.codec,frame.count,frame.raw_size,frame.checksum,frame.packed);
            if(frame.codec>=43&&frame.codec<=53){++indexed_blocks;indexed_notes=add(indexed_notes,frame.count);}
            seen=add(seen,frame.count);
        }
        need(seen==notes&&writer.finish(skeleton)==notes,"GHXO repage count");
        out.close();need(bool(out),"GHXO repage close");checked.stable();
    }
    const U size=std::filesystem::file_size(candidate);U index_bytes=0;S prefix_digest;
    {
        Reader reader(candidate,false);
        need(reader.declared_notes()==notes&&reader.blocks()==blocks&&reader.chart_json()==skeleton,"GHXO repage metadata");
        Hash hash;std::ifstream in(candidate,std::ios::binary);need(bool(in),"GHXO repage hash open");
        S chunk(1u<<20,'\0');U left=size;
        while(left){auto n=std::size_t(std::min<U>(left,chunk.size()));
            need(bool(in.read(chunk.data(),static_cast<std::streamsize>(n))),"GHXO repage hash extent");hash.update(V(chunk.data(),n));left-=n;}
        prefix_digest=hash.finish();
            index_bytes=append_global_index(reader,candidate,spool,size,prefix_digest,expected,global_stride,budget,2);
    }
    const U total=add(add(size,index_bytes),24);
    {
        const FrameProof proof{notes,blocks,verified.frames_sha256,verified.metadata_sha256,verified.archive.record_sha256};
        GhxoReader checked(candidate,budget,0,nullptr,&proof);
        need(checked.version()==2&&checked.notes()==notes&&checked.record_hash()==expected_hex&&
             checked.reader_->chart_json()==skeleton&&std::filesystem::file_size(candidate)==total,"GHXO repage final identity");
    }
    std::filesystem::create_hard_link(candidate,destination);
    return {{notes,blocks,size,index_bytes,total,expected_hex},indexed_blocks,indexed_notes,hex(prefix_digest),
            verified.frames_sha256,verified.metadata_sha256};
}
GhxoReader::OptimizationReport GhxoReader::optimize_v2(const std::vector<std::filesystem::path>& sources,
        const std::filesystem::path& destination,unsigned max_global,unsigned max_local,U budget,bool force){
    need(!sources.empty()&&stride_ok(max_global)&&stride_ok(max_local),"GHXO optimization configuration");
    absent(destination);Stage stage(destination);
    auto trial=stage.dir/"trial",best=stage.dir/"best",spool=stage.dir/"directory";
    OptimizationReport result{};bool have=false;S metadata,expected;U notes=0;
    auto order=[](const Candidate& c){return std::tuple(c.source_index,c.page_rows,c.global_stride,c.local_stride);};
    for(std::size_t source_index=0;source_index<sources.size();++source_index){
        const auto& source=sources[source_index];Reader reader(source,false);
        const auto source_metadata=reader.chart_json();
        if(source_index==0){metadata=source_metadata;notes=reader.declared_notes();}
        else need(source_metadata==metadata&&reader.declared_notes()==notes,"GHXO optimization source metadata differs");
        std::vector<std::size_t> pages{16,64,reader.directory_page_rows()};
        std::sort(pages.begin(),pages.end());pages.erase(std::unique(pages.begin(),pages.end()),pages.end());
        std::vector<unsigned> locals;std::vector<std::filesystem::path> local_files;
        for(unsigned local:{256u,1024u,4096u})if(local<=max_local){
            locals.push_back(local);local_files.push_back(stage.dir/("local-"+std::to_string(local)));
        }
        const auto batch=embed_v2_batch(source,local_files,256,locals,budget,force,pages.front());
        need(batch.size()==locals.size(),"GHXO optimizer batch count");
        ++result.model_generation_passes;
        result.model_block_generations=add(result.model_block_generations,reader.blocks());
        result.model_block_reuses=add(result.model_block_reuses,mul(reader.blocks(),locals.size()-1));
        for(std::size_t j=0;j<locals.size();++j){
            const auto local=locals[j];bool first_page=true;V2Report built{};
            for(auto page:pages){
            S prefix_hash,record_digest;bool first_global=true;
            for(unsigned global:{256u,1024u,4096u}){
                if(global>max_global)continue;
                if(first_global){
                    if(first_page){
                        std::filesystem::rename(local_files[j],trial);
                        built=batch[j];
                        ++result.entropy_selection_passes;
                        first_page=false;
                    }else{
                        const auto next=stage.dir/"repage";
                        built=repage_v2(trial,next,global,page,budget,built);
                        std::filesystem::remove(trial);std::filesystem::rename(next,trial);
                        ++result.repage_passes;
                        ++result.verified_repage_reuses;
                        result.avoided_repage_record_visits=add(result.avoided_repage_record_visits,mul(built.archive.notes,2));
                        result.reused_frames=add(result.reused_frames,built.archive.blocks);
                    }
                    ++result.prefix_builds;
                    // The newly written wrapper has already passed complete
                    // native verification. Retain its exact prefix identity.
                    std::ifstream in(trial,std::ios::binary);
                    need(bool(in)&&built.archive.prefix_bytes<=U(std::numeric_limits<std::streamoff>::max())-32,
                         "GHXO reusable prefix extent");
                    in.seekg(static_cast<std::streamoff>(built.archive.prefix_bytes+32));
                    prefix_hash.resize(32);record_digest.resize(32);
                    need(bool(in.read(prefix_hash.data(),32))&&bool(in.read(record_digest.data(),32))&&
                         hex(record_digest)==built.archive.record_sha256&&
                         hex(prefix_hash)==built.prefix_sha256,"GHXO reusable prefix identity");
                    first_global=false;
                }else{
                    // Only mutate the private trial, never the independent
                    // best snapshot. All prefix bytes remain untouched.
                    const U prefix=built.archive.prefix_bytes;
                    std::filesystem::resize_file(trial,prefix);
                    {
                        Reader prefix_reader(trial,false);
                        need(prefix_reader.declared_notes()==built.archive.notes&&
                             prefix_reader.blocks()==built.archive.blocks&&
                             prefix_reader.chart_json()==metadata,"GHXO reused prefix metadata");
                        built.archive.index_bytes=append_global_index(prefix_reader,trial,spool,prefix,
                            prefix_hash,record_digest,global,budget,2);
                    }
                    built.archive.total_bytes=add(add(prefix,built.archive.index_bytes),24);
                    {
                        const PrefixProof proof{prefix,built.archive.notes,built.archive.blocks,
                                                built.prefix_sha256,built.archive.record_sha256};
                        GhxoReader checked(trial,budget,0,&proof);
                        need(checked.version()==2&&checked.stride()==global&&checked.notes()==built.archive.notes&&
                             checked.record_hash()==built.archive.record_sha256&&checked.reader_->chart_json()==metadata&&
                             std::filesystem::file_size(trial)==built.archive.total_bytes,"GHXO reused prefix verification");
                    }
                    ++result.reused_prefixes;
                    ++result.verified_prefix_reuses;
                    result.avoided_record_visits=add(result.avoided_record_visits,built.archive.notes);
                    result.avoided_prefix_bytes=add(result.avoided_prefix_bytes,prefix);
                }
                ++result.global_index_builds;
                need(built.archive.notes==notes&&built.archive.total_bytes==std::filesystem::file_size(trial),"GHXO optimization accounting");
                if(!have)expected=built.archive.record_sha256;
                else need(built.archive.record_sha256==expected,"GHXO optimization source records differ");
                Candidate candidate{source_index,page,global,local,built};
                // Preserve the original source/page/global/local tie rule
                // even though construction now groups by local stride.
                const bool wins=!have||candidate.report.archive.total_bytes<result.winner.report.archive.total_bytes||
                    (candidate.report.archive.total_bytes==result.winner.report.archive.total_bytes&&order(candidate)<order(result.winner));
                if(wins){
                    if(have)std::filesystem::remove(best);
                    need(std::filesystem::copy_file(trial,best),"GHXO optimization winner snapshot");
                    result.winner=candidate;have=true;
                }
                result.candidates.push_back(std::move(candidate));
            }
            }
            std::filesystem::remove(trial);
        }
    }
    need(result.entropy_selection_passes+result.repage_passes==result.prefix_builds&&
         result.verified_repage_reuses==result.repage_passes,"GHXO repage accounting");
    need(have&&result.global_index_builds==result.candidates.size()&&
         result.prefix_builds+result.reused_prefixes==result.global_index_builds&&
         result.verified_prefix_reuses==result.reused_prefixes,"GHXO optimization accounting");
    std::sort(result.candidates.begin(),result.candidates.end(),[&](const Candidate& a,const Candidate& b){return order(a)<order(b);});
    {
        GhxoReader check(best,budget,0);
        need(check.record_hash()==expected&&check.reader_->chart_json()==metadata&&
             check.notes()==notes&&std::filesystem::file_size(best)==result.winner.report.archive.total_bytes,
             "GHXO optimization final identity");
    }
    std::filesystem::create_hard_link(best,destination);return result;
}
GhxoReader::PartitionReport GhxoReader::repartition_source(const std::filesystem::path& source,
        const std::filesystem::path& destination,std::size_t window_bytes,unsigned tile_rows,U budget,unsigned exact_stride,bool refine){
    return repartition_impl(source,destination,window_bytes,tile_rows,budget,exact_stride,refine,nullptr,nullptr);
}
std::pair<GhxoReader::PartitionReport,GhxoReader::PartitionReport> GhxoReader::repartition_pair(
        const std::filesystem::path& source,const std::filesystem::path& coarse,const std::filesystem::path& refined,
        std::size_t window_bytes,unsigned tile_rows,U budget,unsigned exact_stride){
    // Both output paths are private until the complete pair is verified.
    absent(coarse);absent(refined);
    need(coarse!=refined&&coarse.parent_path()==refined.parent_path(),"partition pair destination");
    Stage stage(coarse);auto a=stage.dir/"coarse",b=stage.dir/"refined";
    PartitionReport first{};
    auto second=repartition_impl(source,b,window_bytes,tile_rows,budget,exact_stride,true,&a,&first);
    need(first.record_sha256==second.record_sha256&&first.notes==second.notes&&
         first.exact_frame_bytes==second.coarse_frame_bytes&&second.exact_frame_bytes<=first.exact_frame_bytes,
         "partition pair proof");
    std::filesystem::create_hard_link(a,coarse);
    try{std::filesystem::create_hard_link(b,refined);}
    catch(...){std::error_code ec;std::filesystem::remove(coarse,ec);throw;}
    return {first,second};
}
GhxoReader::PartitionReport GhxoReader::repartition_impl(const std::filesystem::path& source,
        const std::filesystem::path& destination,std::size_t window_bytes,unsigned tile_rows,U budget,unsigned exact_stride,bool refine,
        const std::filesystem::path* coarse_destination,PartitionReport* coarse_report){
    need(bool(coarse_destination)==bool(coarse_report)&&(!coarse_destination||refine),"partition pair configuration");
    need(window_bytes>0&&window_bytes<=max_block&&tile_rows>0&&tile_rows<=65536&&
         (!exact_stride||stride_ok(exact_stride))&&(!refine||(exact_stride&&tile_rows>=4&&tile_rows%4==0)),
         "adaptive partition options");
    absent(destination);Stage stage(destination);const auto candidate=stage.dir/"partition.ghx";
    const auto coarse_candidate=stage.dir/"coarse.ghx";
    if(coarse_destination)absent(*coarse_destination);
    const auto source_size=std::filesystem::file_size(source);const auto source_time=std::filesystem::last_write_time(source);
    PartitionReport report{};S skeleton;
    Hash original;
    {
        Reader reader(source,false);
        need(reader.base_revision()==3||reader.base_revision()==4,"adaptive source requires untrained paged GHX");
        need(reader.declared_notes()<=budget,"adaptive source note budget");
        skeleton=reader.chart_json();report.source_blocks=reader.blocks();
        std::ofstream out(candidate,std::ios::binary|std::ios::trunc);need(bool(out),"adaptive partition open");
        WriterOptions options;options.page_rows=reader.directory_page_rows();options.compact_blocks=true;options.max_notes=budget;
        Writer writer(out,options);
        std::unique_ptr<std::ofstream> coarse_out;std::unique_ptr<Writer> coarse_writer;
        if(coarse_report){
            coarse_report->source_blocks=report.source_blocks;
            coarse_out=std::make_unique<std::ofstream>(coarse_candidate,std::ios::binary|std::ios::trunc);
            need(bool(*coarse_out),"coarse partition open");
            coarse_writer=std::make_unique<Writer>(*coarse_out,options);
        }
        S raw;
        // A maximum of sixteen tiles per window bounds the DP search to
        // 136 intervals. The raw record bytes are retained only for this
        // window. No chart-sized list of note offsets is constructed.
        std::vector<std::size_t> cuts{0};std::vector<U> ordinals{0};U rows=0;
        std::vector<std::pair<U,std::size_t>> fine;
        auto entropy_term=[](U n){return n?double(n)*std::log2(double(n)):0.0;};
        auto flush=[&](){
            if(raw.empty())return;
            if(cuts.back()!=raw.size()){cuts.push_back(raw.size());ordinals.push_back(rows);}
            const auto tiles=cuts.size()-1;
            need(tiles>0&&tiles<=16&&ordinals.back()==rows,"adaptive window coverage");
            std::vector<double> cost(tiles+1,std::numeric_limits<double>::infinity());
            std::vector<std::size_t> parent(tiles+1),parts(tiles+1,tiles+1);
            std::vector<U> exact_cost(tiles+1,std::numeric_limits<U>::max());
            cost[0]=0;parts[0]=0;exact_cost[0]=0;
            // Keep only the selected coarse ordinary frames until refined
            // emission; total cached payload <= raw window bytes, since
            // ordinary absolute selection always has the raw fallback.
            struct Frame {unsigned codec;S packed,sha;};
            std::map<std::pair<std::size_t,std::size_t>,Frame> chosen_frames;
            auto emit=[&](Writer& target,PartitionReport& r,bool retain){
                std::vector<std::pair<std::size_t,std::size_t>> edges;
                for(std::size_t j=cuts.size()-1;j;){auto i=parent[j];need(i<j,"adaptive partition path");edges.emplace_back(i,j);j=i;}
                std::reverse(edges.begin(),edges.end());++r.windows;if(edges.size()>1)++r.split_windows;
                for(auto [i,j]:edges){
                    auto key=std::make_pair(cuts[i],cuts[j]);auto data=V(raw).substr(key.first,key.second-key.first);
                    auto count=ordinals[j]-ordinals[i];auto found=chosen_frames.find(key);
                    if(found!=chosen_frames.end()){
                        const auto& f=found->second;target.append_research_frame(f.codec,count,data.size(),f.sha,f.packed);
                    }else{
                        auto encoded=encode_block(data,CompressionProfile::absolute);
                        need(encoded.codec!=27&&!encoded.payload.empty()&&encoded.payload.size()<=max_block&&
                             decode_block(encoded.codec,encoded.payload,data.size())==data,"adaptive conventional inverse");
                        Hash h;h.update(data);auto digest=h.finish();
                        target.append_research_frame(encoded.codec,count,data.size(),digest,encoded.payload);
                        if(retain&&encoded.payload.size()<=data.size())
                            chosen_frames.emplace(key,Frame{encoded.codec,std::move(encoded.payload),std::move(digest)});
                    }
                    r.blocks=add(r.blocks,1);
                }
            };
            if(exact_stride){
                // Cache only integer costs, never the encoded payloads.
                // Keys are byte boundaries in this immutable raw window.
                std::map<std::pair<std::size_t,std::size_t>,U> cache;
                auto edge_cost=[&](std::size_t begin,std::size_t end,U count){
                    auto key=std::make_pair(begin,end);
                    auto found=cache.find(key);
                    if(found!=cache.end()){report.edge_cache_hits=add(report.edge_cache_hits,1);return found->second;}
                    auto data=V(raw).substr(begin,end-begin);
                    auto ordinary=encode_block(data,CompressionProfile::absolute);
                    need(ordinary.codec!=27&&!ordinary.payload.empty()&&ordinary.payload.size()<=max_block&&
                         decode_block(ordinary.codec,ordinary.payload,data.size())==data,"exact partition ordinary inverse");
                    auto choices=research_choices(data,{exact_stride});
                    const auto& chosen=choices.front();
                    U bytes=ordinary.payload.size();
                    if(!chosen.payload.empty())bytes=std::min<U>(bytes,chosen.payload.size());
                    const U edge=compact_frame_bytes(count,data.size(),bytes);
                    cache.emplace(key,edge);report.exact_edges=add(report.exact_edges,1);return edge;
                };
                auto solve=[&](){
                    auto n=cuts.size()-1;need(n>0&&n<=32,"refined partition grid extent");
                    exact_cost.assign(n+1,std::numeric_limits<U>::max());
                    parent.assign(n+1,0);parts.assign(n+1,n+1);
                    exact_cost[0]=0;parts[0]=0;
                    for(std::size_t i=0;i<n;++i)for(std::size_t j=i+1;j<=n;++j){
                        auto edge=edge_cost(cuts[i],cuts[j],ordinals[j]-ordinals[i]);
                        auto next=add(exact_cost[i],edge);
                        if(next<exact_cost[j]||(next==exact_cost[j]&&parts[i]+1<parts[j])){
                            exact_cost[j]=next;parent[j]=i;parts[j]=parts[i]+1;
                        }
                    }
                    return exact_cost.back();
                };
                const auto coarse=solve();report.coarse_frame_bytes=add(report.coarse_frame_bytes,coarse);
                if(coarse_report){
                    coarse_report->exact_edges=add(coarse_report->exact_edges,cache.size());
                    coarse_report->exact_frame_bytes=add(coarse_report->exact_frame_bytes,coarse);
                    coarse_report->coarse_frame_bytes=coarse_report->exact_frame_bytes;
                    emit(*coarse_writer,*coarse_report,true);
                }
                if(refine){
                    // Retain every coarse cut. Prioritize the neighboring
                    // quarter-tile cuts around chosen interior boundaries,
                    // then midpoint cuts of all coarse tiles.
                    std::map<U,std::size_t> grid;
                    for(std::size_t i=0;i<cuts.size();++i)grid.emplace(ordinals[i],cuts[i]);
                    auto insert=[&](U ordinal){
                        if(!ordinal||ordinal>=rows||grid.size()>=33)return;
                        auto it=std::lower_bound(fine.begin(),fine.end(),ordinal,
                            [](const auto& q,U value){return q.first<value;});
                        if(it!=fine.end()&&it->first==ordinal)grid.emplace(it->first,it->second);
                    };
                    const U quarter=tile_rows/4;
                    for(std::size_t j=parent[tiles];j;j=parent[j]){
                        auto at=ordinals[j];if(at>=quarter)insert(at-quarter);
                        insert(add(at,quarter));
                    }
                    for(std::size_t i=0;i<tiles;++i)insert(add(ordinals[i],tile_rows/2));
                    if(grid.size()>cuts.size()){
                        cuts.clear();ordinals.clear();
                        for(auto [ordinal,offset]:grid){ordinals.push_back(ordinal);cuts.push_back(offset);}
                        need(solve()<=coarse,"refinement lost coarse solution");
                        report.refined_windows=add(report.refined_windows,1);
                    }
                }
                report.exact_frame_bytes=add(report.exact_frame_bytes,exact_cost.back());
            }else{
            // Each edge estimates order-0 entropy plus dictionary bytes,
            // bounded by raw bytes, with a conservative frame/index penalty.
            // These are proposals, not exact codec sizes or lower bounds.
            for(std::size_t i=0;i<tiles;++i){
                std::unordered_map<V,U> histogram;histogram.reserve(4096);
                U dict=0,seen=0;double sum=0;bool capped=false;
                for(std::size_t j=i+1;j<=tiles;++j){
                    for(std::size_t p=cuts[j-1];p<cuts[j];){
                        const auto length=le(raw,p+4,4);need(length>0&&length<=max_note&&length<=cuts[j]-p-8,"adaptive record extent");
                        auto key=V(raw).substr(p,std::size_t(length)+8);p+=key.size();++seen;
                        if(!capped){
                            auto it=histogram.find(key);
                            if(it==histogram.end()){
                                if(histogram.size()==4096){capped=true;histogram.clear();}
                                else {histogram.emplace(key,1);dict=add(dict,key.size());}
                            }else{
                                const U before=it->second++;sum+=entropy_term(before+1)-entropy_term(before);
                            }
                        }
                    }
                    need(seen==ordinals[j]-ordinals[i],"adaptive interval count");
                    const auto bytes=cuts[j]-cuts[i];
                    const double proxy=capped?double(bytes):std::min(double(bytes),
                        double(dict)+std::max(0.0,entropy_term(seen)-sum)/8.0);
                    const double edge=proxy+64.0+double((seen-1)/4096)*8.0;
                    const double next=cost[i]+edge;
                    if(next<cost[j]||(next==cost[j]&&parts[i]+1<parts[j])){
                        cost[j]=next;parent[j]=i;parts[j]=parts[i]+1;
                    }
                }
            }
            }
            emit(writer,report,false);
            raw.clear();cuts.assign(1,0);ordinals.assign(1,0);fine.clear();rows=0;
        };
        report.notes=reader.visit_all([&](const NoteRecord& note){
            const auto size=8+note.json.size();need(size<=max_block,"adaptive note exceeds block extent");
            if(!raw.empty()&&(raw.size()>window_bytes||size>window_bytes-raw.size()))flush();
            auto header=record_header(note.section,note.json.size());original.update(header);original.update(note.json);
            raw+=header;raw.append(note.json);++rows;
            if(refine&&rows%(tile_rows/4)==0)fine.emplace_back(rows,raw.size());
            if(rows%tile_rows==0){cuts.push_back(raw.size());ordinals.push_back(rows);if(cuts.size()==17)flush();}
            // One oversized record may exceed the requested window target,
            // but never the actual format's per-block extent.
            if(raw.size()>window_bytes)flush();
        },budget);
        flush();need(writer.finish(skeleton)==report.notes,"adaptive writer count");
        out.close();need(bool(out),"adaptive partition close");
        if(coarse_report){
            coarse_report->notes=report.notes;
            need(coarse_writer->finish(skeleton)==report.notes,"coarse writer count");
            coarse_writer.reset();coarse_out->close();need(bool(*coarse_out),"coarse partition close");
        }
    }
    const auto expected=original.finish();
    auto verify_seed=[&](const std::filesystem::path& path,PartitionReport& r){
        Reader verify(path,false);Hash records;
        need(verify.chart_json()==skeleton&&verify.blocks()==r.blocks&&verify.declared_notes()==r.notes,"adaptive partition metadata");
        auto count=verify.visit_all([&](const NoteRecord& note){records.update(record_header(note.section,note.json.size()));records.update(note.json);},budget);
        need(count==r.notes&&records.finish()==expected,"adaptive partition ordered identity");
        r.record_sha256=hex(expected);r.bytes=std::filesystem::file_size(path);
    };
    verify_seed(candidate,report);if(coarse_report)verify_seed(coarse_candidate,*coarse_report);
    need(std::filesystem::file_size(source)==source_size&&std::filesystem::last_write_time(source)==source_time,"adaptive source changed");
    if(coarse_destination)std::filesystem::create_hard_link(coarse_candidate,*coarse_destination);
    std::filesystem::create_hard_link(candidate,destination);return report;
}
GhxoReader::AdaptiveReport GhxoReader::optimize_adaptive_v2(const std::filesystem::path& source,
        const std::filesystem::path& destination,std::size_t window_bytes,unsigned tile_rows,
        unsigned max_global,unsigned max_local,U budget,bool force,bool exact_partition,bool refine_partition){
    need((!exact_partition||!force)&&(!refine_partition||exact_partition),"exact adaptive partition requires minimum policy");
    absent(destination);Stage stage(destination);auto partition=stage.dir/"adaptive.ghx";
    AdaptiveReport report;
    report.partition=repartition_source(source,partition,window_bytes,tile_rows,budget);
    std::vector<std::filesystem::path> sources{source,partition};
    if(exact_partition){
        auto exact=stage.dir/"exact.ghx";
        if(refine_partition){
            auto refined=stage.dir/"refined.ghx";
            auto pair=repartition_pair(source,exact,refined,window_bytes,tile_rows,budget,max_local);
            need(pair.first.record_sha256==report.partition.record_sha256,"exact partition identity");
            report.partition=pair.second;sources.push_back(exact);sources.push_back(refined);
        }else{
            auto proposal=repartition_source(source,exact,window_bytes,tile_rows,budget,max_local);
            need(proposal.record_sha256==report.partition.record_sha256,"exact partition identity");
            report.partition=proposal;sources.push_back(exact);
        }
    }
    const auto winner=stage.dir/"winner.ghxo";
    report.optimization=optimize_v2(sources,winner,max_global,max_local,budget,force);
    need(report.optimization.winner.report.archive.record_sha256==report.partition.record_sha256&&
         report.optimization.winner.report.archive.notes==report.partition.notes,"adaptive optimization identity");
    // The existing optimizer validates the complete winner, and this outer
    // transaction publishes only after checking against the repartition proof.
    std::filesystem::create_hard_link(winner,destination);return report;
}
void GhxoReader::extract_v1(const std::filesystem::path& source,const std::filesystem::path& destination,U budget){
    absent(destination);Stage stage(destination);auto candidate=stage.dir/"prefix";
    GhxoReader checked(source,budget,0);need(checked.version()==1,"GHXO exact extraction requires v1");
    auto expected=checked.bytes(checked.prefix_+32,32);
    need(copy_prefix(source,candidate,checked.prefix_)==expected,"GHXO extracted prefix digest");
    Reader reader(candidate,false);Hash records;
    need(reader.visit_all([&](const NoteRecord& n){records.update(record_header(n.section,n.json.size()));records.update(n.json);},budget)==checked.notes(),"GHXO extracted count");
    need(hex(records.finish())==checked.record_hash(),"GHXO extracted record digest");
    checked.stable();std::filesystem::create_hard_link(candidate,destination);
}
const GhxoReader::PhysicalAudit& GhxoReader::physical_audit() const{
    stable();need(audit_.verified,"GHXO audit requires full verification");return audit_;
}
const GhxoReader::PhysicalAudit& GhxoReader::verify_individual_notes(U expected_notes,V expected_record_sha256) const{
    const auto& a=physical_audit();
    need(version_>=3&&version_<=5&&expected_notes==notes()&&expected_notes==a.explicit_ids&&
         expected_record_sha256.size()==64&&expected_record_sha256==record_hash_,"strict source identity");
    U counted=0,bits=0,blocks=0,notes_by_codec=0;
    for(unsigned w=1;w<a.width_counts.size();++w){
        counted=add(counted,a.width_counts[w]);bits=add(bits,mul(w,a.width_counts[w]));
    }
    for(unsigned tag=0;tag<a.codecs.size();++tag){
        const auto& c=a.codecs[tag];
        if(!c.blocks)continue;
        need(tag>=54&&tag<=unsigned(51+version_),"strict note grammar");
        blocks=add(blocks,c.blocks);notes_by_codec=add(notes_by_codec,c.notes);
    }
    need(counted==expected_notes&&notes_by_codec==expected_notes&&bits==a.logical_id_bits&&
         bits>=expected_notes&&a.packed_id_bytes>=ceildiv(bits,8)&&blocks==a.blocks&&
         a.verified_id_pages>=a.blocks,"strict measured ID coverage");
    stable();return a;
}
U GhxoReader::notes() const{return reader_->declared_notes();}
GhxoReader::Location GhxoReader::locate(U i){
    stable();if(i>=notes())throw std::out_of_range("GHXO note ordinal");
    auto [block,first]=locator(i/stride_);
    const U bucket_start=(i/stride_)*U(stride_);
    need(block<reader_->blocks()&&first<=bucket_start,"GHXO locator extent");
    for(U steps=1;steps<=stride_;++steps){
        need(block<reader_->blocks()&&first<=i,"GHXO block ordinal");
        U count;
        if(authenticate_){
            const auto& proof=verified_.at(std::size_t(block));
            need(proof.first==first,"GHXO locator differs from verified frame");
            count=proof.count;
        }else count=reader_->read_frame(std::size_t(block),notes()-first,false).count;
        if(steps==1)need(bucket_start-first<count,"GHXO locator bucket mismatch");
        if(i-first<count){stable();return {block,first,count,steps};}
        first+=count;++block;
    }
    throw std::runtime_error("GHXO header bound");
}
std::pair<std::uint32_t,S> GhxoReader::record_at(U i){
    stable();if(i>=notes())throw std::out_of_range("GHXO note ordinal");
    if(!cache_count_||i<cache_first_||i-cache_first_>=cache_count_){
        auto loc=locate(i);auto frame=reader_->read_frame(std::size_t(loc.block),loc.count);
        cache_count_=0;entropy_.reset();multisymbol_.reset();explicit_.reset();raw_.clear();offsets_.clear();
        need(frame.count==loc.count,"GHXO cold frame count");
        if(authenticate_){
            const auto& proof=verified_.at(std::size_t(loc.block));
            need(proof.first==loc.first&&proof.count==loc.count&&
                 proof.digest==frame_digest(frame.codec,frame.count,frame.raw_size,frame.checksum,frame.packed),
                 "GHXO cold frame differs from verified bytes");
        }
        if(version_>=3){
            need((frame.codec==54&&V(frame.packed).substr(0,4)=="GHE4")||
                 (version_>=4&&frame.codec==55&&V(frame.packed).substr(0,4)=="GHE5")||
                 (version_==5&&frame.codec==56&&V(frame.packed).substr(0,4)=="GHE6"),"GHXO cold explicit profile");
            auto view=std::make_unique<ExplicitIdView>(std::move(frame.packed),frame.raw_size);
            need(view->rows()==loc.count,"GHXO cold explicit count");
            // Retain full verification on every cold explicit block until
            // an independently tested authenticated view path is added.
            view->verify(frame.checksum);++replayed_loads_;explicit_=std::move(view);
        }else if(version_==2&&frame.codec>=45&&frame.codec<=53){
            auto view=std::make_unique<IndexedEntropyView>(frame.codec,std::move(frame.packed),frame.raw_size);
            need(view->rows()==loc.count,"GHXO cold multisymbol count");
            if(authenticate_){view->accept_authenticated_frame();++authenticated_loads_;}
            else{view->verify(frame.checksum);++replayed_loads_;}
            multisymbol_=std::move(view);
        }else if(version_==2&&(frame.codec==43||frame.codec==44)){
            std::unique_ptr<CompactEntropyView> view;
            if(authenticate_){
                view.reset(new CompactEntropyView(frame.packed,frame.raw_size,frame.codec==44,true));
                ++authenticated_loads_;
            }else{
                view=std::make_unique<CompactEntropyView>(frame.packed,frame.raw_size,frame.codec==44);
                Hash h;view->visit_records([&](std::uint32_t s,V j){h.update(record_header(s,j.size()));h.update(j);});
                need(h.finish()==frame.checksum,"GHXO cold entropy digest");++replayed_loads_;
            }
            need(view->notes()==loc.count,"GHXO cold entropy count");entropy_=std::move(view);
        }else{
            if(authenticate_){
                raw_=frame.codec==27?decode_trained(frame.packed,frame.raw_size,reader_->model_bank()):
                    decode_block(frame.codec,frame.packed,frame.raw_size);
                Hash h;h.update(raw_);need(raw_.size()==frame.raw_size&&h.finish()==frame.checksum,"GHXO ordinary raw digest");
            }else raw_=reader_->read_verified_raw_block(std::size_t(loc.block),loc.count);
            std::size_t p=0;while(p<raw_.size()){offsets_.push_back(p);p+=8+std::size_t(le(raw_,p+4,4));}
            need(p==raw_.size()&&offsets_.size()==loc.count,"GHXO raw offsets");
        }
        cache_first_=loc.first;cache_count_=loc.count;
    }
    const auto local=std::size_t(i-cache_first_);std::pair<std::uint32_t,S> result;
    if(explicit_){auto r=explicit_->record_at(local);result={r.section,S(r.note)};}
    else if(multisymbol_){auto r=multisymbol_->record_at(local);result={r.section,S(r.note)};}
    else if(entropy_)result=entropy_->record_at(local);
    else{auto p=offsets_.at(local);result={std::uint32_t(le(raw_,p,4)),raw_.substr(p+8,std::size_t(le(raw_,p+4,4)))};}
    stable();return result;
}
}
