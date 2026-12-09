#include "ghx/temporal.hpp"
#include "ghx/codec.hpp"
#include <algorithm>
#include <charconv>
#include <limits>
#include <future>
#include <list>
#include <numeric>
#include <stdexcept>
#include <utility>
#include <vector>

namespace ghx {
namespace {
using U=std::uint64_t;
using V=std::string_view;
void check(bool b,const char* msg) { if(!b) throw std::runtime_error(msg); }
bool digit(char c) { return c>='0' && c<='9'; }
bool space(char c) { return c==' ' || c=='\t' || c=='\r' || c=='\n'; }
// Normalized finite decimal: sign, significant digits, decimal point position.
// Compare exactly, without expanding an exponent or converting to float.
struct Time {
    int sign=0;
    std::int64_t point=0;
    std::string digits;
    static Time parse(V s) {
        check(!s.empty() && s.size()<=max_note,"invalid timestamp length");
        Time t; std::size_t p=0; bool neg=s[p]=='-';
        if(neg) ++p;
        check(p<s.size() && digit(s[p]),"invalid timestamp");
        auto start=p;
        while(p<s.size() && digit(s[p])) ++p;
        check(p-start==1 || s[start]!='0',"invalid leading zero");
        t.point=static_cast<std::int64_t>(p-start);
        t.digits.assign(s.substr(start,p-start));
        if(p<s.size() && s[p]=='.') {
            start=++p; while(p<s.size() && digit(s[p])) ++p;
            check(p>start,"empty decimal fraction");
            t.digits.append(s.substr(start,p-start));
        }
        if(p<s.size() && (s[p]=='e'||s[p]=='E')) {
            ++p; bool negative=false;
            if(p<s.size() && (s[p]=='-'||s[p]=='+')) negative=s[p++]=='-';
            check(p<s.size() && digit(s[p]),"invalid decimal exponent");
            std::int64_t exponent=0;
            while(p<s.size() && digit(s[p])) {
                exponent=exponent*10+(s[p++]-'0');
                check(exponent<=1000000000,"timestamp exponent exceeds index limit");
            }
            t.point+=negative?-exponent:exponent;
        }
        check(p==s.size(),"invalid timestamp suffix");
        auto first=t.digits.find_first_not_of('0');
        if(first==std::string::npos) return {};
        t.point-=static_cast<std::int64_t>(first);
        t.digits.erase(0,first);
        while(t.digits.back()=='0') t.digits.pop_back();
        t.sign=neg?-1:1;
        return t;
    }
    friend bool operator<(const Time& a,const Time& b) {
        if(a.sign!=b.sign) return a.sign<b.sign;
        if(!a.sign) return false;
        int cmp=0;
        if(a.point!=b.point) cmp=a.point<b.point?-1:1;
        else {
            // With trailing zeroes removed, lexicographic order is numeric
            // order for equal decimal-point positions.
            cmp=a.digits.compare(b.digits);
        }
        return a.sign>0?cmp<0:cmp>0;
    }
};
// Exact bounded decimal addition. Exponents are not expanded until the
// significant-digit span has been checked; no floating point is involved.
Time endpoint(const Time& a,const Time& b) {
    if(b.sign<=0) return a;
    if(!a.sign) return b;
    auto low=std::min(a.point-static_cast<std::int64_t>(a.digits.size()),
                      b.point-static_cast<std::int64_t>(b.digits.size()));
    auto width=std::max(a.point,b.point)-low;
    check(width>0 && width<=4096,"sustain endpoint exceeds exact arithmetic span");
    auto align=[&](const Time& x) {
        auto result=std::string(static_cast<std::size_t>(std::max(a.point,b.point)-x.point),'0')+x.digits;
        result.resize(static_cast<std::size_t>(width),'0');
        return result;
    };
    auto x=align(a),y=align(b);
    std::string result(static_cast<std::size_t>(width),'0');
    int sign=1;
    if(a.sign>0) {
        int carry=0;
        for(std::size_t i=x.size();i--;) {
            int v=(x[i]-'0')+(y[i]-'0')+carry;
            result[i]=char('0'+v%10); carry=v/10;
        }
        if(carry) result.insert(result.begin(),char('0'+carry));
    } else {
        if(x>y) { std::swap(x,y); sign=-1; }
        int borrow=0;
        for(std::size_t i=x.size();i--;) {
            int v=(y[i]-'0')-(x[i]-'0')-borrow;
            borrow=v<0; if(borrow) v+=10;
            result[i]=char('0'+v);
        }
    }
    auto first=result.find_first_not_of('0');
    if(first==std::string::npos) return {};
    Time t; t.sign=sign;
    t.point=low+static_cast<std::int64_t>(result.size()-first);
    t.digits=result.substr(first);
    while(t.digits.back()=='0') t.digits.pop_back();
    return t;
}
struct Interval { Time start,end; };
std::array<V,2> time_tokens(V json) {
    std::size_t p=0;
    while(p<json.size() && space(json[p])) ++p;
    check(p<json.size() && json[p++]=='[',"invalid note array");
    auto token=[&]() {
        while(p<json.size() && space(json[p])) ++p;
        auto first=p;
        while(p<json.size() && json[p]!=',' && json[p]!=']' && !space(json[p])) ++p;
        auto value=json.substr(first,p-first);
        while(p<json.size() && space(json[p])) ++p;
        return value;
    };
    auto start=token();
    check(p<json.size() && json[p++]==',',"invalid note separator");
    token(); // lane already structurally validated
    check(p<json.size() && json[p++]==',',"invalid note separator");
    return {start,token()};
}
Interval interval(const std::array<V,2>& tokens){
    auto t=Time::parse(tokens[0]);
    auto sustain=Time::parse(tokens[1]);
    return {t,endpoint(t,sustain)};
}
Interval interval(V json){return interval(time_tokens(json));}
// Only canonical signed integer tokens within int64 enter this path.
// Overflow, decimal/exponent spellings and noncanonical tokens fall back
// to the original exact decimal parser (including its validation).
bool plain_integer(V token,std::int64_t& value){
    if(token.empty())return false;
    auto digits=token.front()=='-'?token.substr(1):token;
    if(digits.empty()||digits.size()>19||(digits.size()>1&&digits.front()=='0'))return false;
    auto result=std::from_chars(token.data(),token.data()+token.size(),value);
    return result.ec==std::errc{}&&result.ptr==token.data()+token.size();
}
bool equal(const Time& a,const Time& b) { return !(a<b) && !(b<a); }
U get32(V s,std::size_t p) {
    check(p<=s.size() && 4<=s.size()-p,"invalid cached record");
    U n=0; for(unsigned i=0;i<4;++i) n|=U(static_cast<unsigned char>(s[p+i]))<<(8*i);
    return n;
}
using Block=std::shared_ptr<const std::string>;
Block read_block(Reader& reader,std::size_t id,U budget) {
    // Move the original decoded buffer directly into cache ownership.
    // The reader has already validated framing, records, hashes and bounds.
    return std::make_shared<const std::string>(reader.read_verified_raw_block(id,budget));
}
}
struct TemporalBoundsAccumulator::Impl {
    Time lo,hi,end;
    std::int64_t ilo=0,ihi=0,iend=0;
    bool empty=true,integer=true;
};
TemporalBoundsAccumulator::TemporalBoundsAccumulator():impl_(std::make_unique<Impl>()){}
TemporalBoundsAccumulator::~TemporalBoundsAccumulator()=default;
void TemporalBoundsAccumulator::add(V note){
    auto& p=*impl_;
    auto tokens=time_tokens(note);
    if(p.integer){
        std::int64_t start=0,sustain=0;
        if(plain_integer(tokens[0],start)&&plain_integer(tokens[1],sustain)&&
            (sustain<=0||start<=std::numeric_limits<std::int64_t>::max()-sustain)){
            auto end=sustain<=0?start:start+sustain;
            if(p.empty||start<p.ilo)p.ilo=start;
            if(p.empty||start>p.ihi)p.ihi=start;
            if(p.empty||end>p.iend)p.iend=end;
            p.empty=false;return;
        }
        // Promote the exact extrema once. No replay or approximation.
        if(!p.empty){
            p.lo=Time::parse(std::to_string(p.ilo));
            p.hi=Time::parse(std::to_string(p.ihi));
            p.end=Time::parse(std::to_string(p.iend));
        }
        p.integer=false;
    }
    auto t=interval(tokens);
    if(p.empty||t.start<p.lo)p.lo=t.start;
    if(p.empty||p.hi<t.start)p.hi=t.start;
    if(p.empty||p.end<t.end)p.end=std::move(t.end);
    p.empty=false;
}
std::array<std::string,3> TemporalBoundsAccumulator::finish() const {
    const auto& p=*impl_;check(!p.empty,"empty block");
    auto spelling=[](const Time& t) {
        if(!t.sign) return std::string("0");
        auto exponent=t.point-static_cast<std::int64_t>(t.digits.size());
        check(exponent>=-1000000000 && exponent<=1000000000,"index exponent exceeds limit");
        return (t.sign<0?std::string("-"):std::string())+t.digits+"e"+std::to_string(exponent);
    };
    if(p.integer)return {spelling(Time::parse(std::to_string(p.ilo))),
        spelling(Time::parse(std::to_string(p.ihi))),spelling(Time::parse(std::to_string(p.iend)))};
    return {spelling(p.lo),spelling(p.hi),spelling(p.end)};
}
std::array<std::string,3> temporal_bounds(V raw) {
    TemporalBoundsAccumulator bounds;std::size_t p=0;
    while(p<raw.size()) {
        auto n=get32(raw,p+4);p+=8;
        check(n>0 && n<=max_note && n<=raw.size()-p,"invalid record for temporal bounds");
        bounds.add(raw.substr(p,static_cast<std::size_t>(n)));p+=static_cast<std::size_t>(n);
    }
    return bounds.finish();
}
void validate_temporal_bounds(const std::array<std::string,3>& b) {
    auto lo=Time::parse(b[0]),hi=Time::parse(b[1]),end=Time::parse(b[2]);
    check(!(hi<lo) && !(end<hi),"invalid embedded temporal bounds");
}
void compare_temporal_bounds(const std::array<std::string,3>& a,const std::array<std::string,3>& b) {
    for(unsigned i=0;i<3;++i)check(equal(Time::parse(a[i]),Time::parse(b[i])),"embedded temporal bounds mismatch");
}
namespace {
Time add_integer(Time a,std::int64_t delta) {
    if(!delta)return a;
    auto b=Time::parse(std::to_string(delta));
    if(b.sign<0){a.sign=-a.sign;b.sign=-b.sign;auto sum=endpoint(a,b);sum.sign=-sum.sign;return sum;}
    return endpoint(a,b);
}
std::string decimal_token(const Time& t) {
    if(!t.sign)return "0";
    auto exponent=t.point-static_cast<std::int64_t>(t.digits.size());
    check(exponent>=-1000000000&&exponent<=1000000000,"edit exponent exceeds limit");
    return (t.sign<0?std::string("-"):std::string())+t.digits+"e"+std::to_string(exponent);
}
}
std::string transform_note(V note,std::int64_t time_delta,std::int64_t lane_delta,std::int64_t sustain_delta) {
    validate_note_json(note);
    if(!time_delta&&!lane_delta&&!sustain_delta)return std::string(note);
    std::size_t p=0;while(p<note.size()&&space(note[p]))++p;
    check(p<note.size()&&note[p++]=='[',"invalid note array");
    std::array<std::pair<std::size_t,std::size_t>,3> spans{};
    for(std::size_t i=0;i<spans.size();++i){
        while(p<note.size()&&space(note[p]))++p;
        auto first=p;
        while(p<note.size()&&note[p]!=','&&note[p]!=']'&&!space(note[p]))++p;
        spans[i]={first,p};
        while(p<note.size()&&space(note[p]))++p;
        if(i<2)check(p<note.size()&&note[p++]==',',"invalid note separator");
    }
    std::array<std::string,3> replacements;
    auto token=[&](std::size_t i){return note.substr(spans[i].first,spans[i].second-spans[i].first);};
    if(time_delta)replacements[0]=decimal_token(add_integer(Time::parse(token(0)),time_delta));
    if(lane_delta){
        std::int64_t lane=0;auto s=token(1);
        auto r=std::from_chars(s.data(),s.data()+s.size(),lane);
        check(r.ec==std::errc{}&&r.ptr==s.data()+s.size(),"raw lane exceeds edit range");
        check(lane_delta>0?lane<=std::numeric_limits<std::int64_t>::max()-lane_delta:
            lane>=std::numeric_limits<std::int64_t>::min()-lane_delta,"raw lane overflow");
        lane+=lane_delta;check(lane>=0,"raw lane cannot be negative");
        replacements[1]=std::to_string(lane);
    }
    if(sustain_delta){
        auto duration=add_integer(Time::parse(token(2)),sustain_delta);
        check(duration.sign>=0,"sustain cannot be negative");
        replacements[2]=decimal_token(duration);
    }
    std::string result;std::size_t cursor=0;
    for(std::size_t i=0;i<spans.size();++i){
        if(replacements[i].empty())continue;
        result.append(note.substr(cursor,spans[i].first-cursor));result+=replacements[i];
        cursor=spans[i].second;
    }
    result.append(note.substr(cursor));
    check(result.size()<=max_note,"transformed note exceeds size limit");
    validate_note_json(result);interval(result);
    return result;
}
std::string shift_note_time(V note,std::int64_t delta_ms) {
    return transform_note(note,delta_ms,0,0);
}
bool note_matches_interval(V note,V start,V stop,QueryMode mode) {
    auto begin=Time::parse(start),end=Time::parse(stop);
    check(!(end<begin),"reversed time interval");
    auto t=interval(note);
    return begin<end && t.start<end &&
        (!(t.start<begin)||(mode==QueryMode::overlaps&&begin<t.end));
}
struct TemporalReader::Impl {
    struct Bounds { Time min,max,end; };
    struct Cached { std::size_t id,charge; Block data; };
    std::filesystem::path path;
    StreamingOptions options;
    Reader reader;
    std::vector<Bounds> bounds,page_bounds;
    std::vector<std::size_t> order,prefix_max,prefix_end;
    std::list<Cached> cache;
    StreamingStats stat;
    U total=0;
    bool verified=false,paged=false;
    Impl(const std::filesystem::path& p,StreamingOptions o,const NoteVisitor& admission,const AddressedVisitor& addressed,const ManifestVisitor& metadata,const SectionPageVisitor& sections):path(p),options(o),reader(p,o.reuse_decoded_blocks) {
        check((!admission&&!addressed&&!metadata&&!sections)||!o.trust_embedded_index,"admission visitor requires full verification");
        check(o.workers>=1 && o.workers<=4,"worker count must be 1..4");
        check(o.validation_workers>=1&&o.validation_workers<=4,"validation workers must be 1..4");
        check(o.validation_buffer_bytes>=2*max_block&&o.validation_buffer_bytes<=256u*1024u*1024u,"validation buffer must be 16..256 MiB");
        check(reader.declared_notes()<=o.max_notes,"declared note count exceeds index budget");
        if(metadata)metadata(reader.manifest_json());
        auto count=reader.blocks();
        paged=reader.revision()>=3;
        if(paged) {
            if(o.trust_embedded_index && reader.indexed())total=reader.declared_notes();
            else {
                AddressedVisitor visit=[&](std::size_t block,U row,std::size_t offset,const NoteRecord& n){
                    if(admission)admission(n);
                    if(addressed)addressed(block,row,offset,n);
                };
                total=o.validation_workers>1?reader.visit_all_addressed_parallel(visit,o.max_notes,o.validation_workers,o.validation_buffer_bytes,sections):
                    reader.visit_all_addressed(visit,o.max_notes,sections);
                verified=true;
                build_page_bounds();
            }
            return;
        }
        check(o.validation_workers==1,"parallel temporal admission requires paged GHX");
        constexpr auto entry=sizeof(Bounds)+3*sizeof(std::size_t);
        check(count<=o.index_bytes/entry,"temporal index exceeds budget");
        bounds.reserve(count); order.reserve(count); prefix_max.reserve(count); prefix_end.reserve(count);
        std::size_t charge=bounds.capacity()*sizeof(Bounds)+
            (order.capacity()+prefix_max.capacity()+prefix_end.capacity())*sizeof(std::size_t);
        check(charge<=o.index_bytes,"temporal index exceeds budget");
        bool first=true; U previous=0;
        bool fast=o.trust_embedded_index && reader.revision()==2;
        for(std::size_t i=0;i<count;++i) {
            Bounds b; bool empty=true;
            if(reader.revision()==2) {
                const auto& row=reader.temporal_index()[i];
                b={Time::parse(row[0]),Time::parse(row[1]),Time::parse(row[2])};
                check(!(b.max<b.min) && !(b.end<b.max),"invalid embedded temporal bounds");
            }
            if(!fast) {
                Bounds actual;U row=0;std::size_t offset=0;
                reader.visit_block(i,[&](const NoteRecord& n) {
                    check((first || n.section>=previous) && total<reader.declared_notes() &&
                          total<o.max_notes,"invalid global record ordering or count");
                    first=false; previous=n.section; ++total;
                    extend(actual,interval(n.json),empty);
                    if(admission)admission(n);
                    if(addressed)addressed(i,row,offset,n);
                    ++row;offset+=8+n.json.size();
                },o.max_notes-total);
                check(!empty,"empty block");
                if(reader.revision()==2) check(same(actual,b),"embedded temporal index mismatch");
                b=std::move(actual);
            }
            auto extra=b.min.digits.capacity()+b.max.digits.capacity()+b.end.digits.capacity();
            check(extra<=o.index_bytes-charge,"temporal index exceeds budget");
            charge+=extra; bounds.push_back(std::move(b));
        }
        if(fast) total=reader.declared_notes();
        else {
            check(total==reader.declared_notes(),"actual note count mismatch");
            verified=true;
        }
        order.resize(count); std::iota(order.begin(),order.end(),std::size_t(0));
        std::sort(order.begin(),order.end(),[&](auto a,auto b) {
            return bounds[a].min<bounds[b].min ||
                (!(bounds[b].min<bounds[a].min) && a<b);
        });
        for(auto id:order) {
            if(prefix_max.empty() || bounds[prefix_max.back()].max<bounds[id].max)
                prefix_max.push_back(id);
            else prefix_max.push_back(prefix_max.back());
            if(prefix_end.empty() || bounds[prefix_end.back()].end<bounds[id].end)
                prefix_end.push_back(id);
            else prefix_end.push_back(prefix_end.back());
        }
    }
    void build_page_bounds() {
        // Derived only after full validation. No new on-disk bytes.
        auto pages=reader.directory_pages(),width=reader.directory_page_rows();
        if(!reader.indexed() || !pages || pages>options.index_bytes/sizeof(Bounds))return;
        page_bounds.reserve(pages);
        if(page_bounds.capacity()>options.index_bytes/sizeof(Bounds)) {
            std::vector<Bounds>().swap(page_bounds);return;
        }
        auto used=page_bounds.capacity()*sizeof(Bounds);
        for(std::size_t page=0;page<pages;++page) {
            Bounds b;bool first=true;
            auto start=page*width,count=std::min(width,reader.blocks()-start);
            for(std::size_t j=0;j<count;++j) {
                auto row=reader.block_bounds(start+j);
                Bounds next{Time::parse(row[0]),Time::parse(row[1]),Time::parse(row[2])};
                if(first || next.min<b.min)b.min=std::move(next.min);
                if(first || b.max<next.max)b.max=std::move(next.max);
                if(first || b.end<next.end)b.end=std::move(next.end);
                first=false;
            }
            auto remaining=options.index_bytes-used;
            for(const auto* t:{&b.min,&b.max,&b.end}) {
                if(t->digits.capacity()>remaining) {
                    std::vector<Bounds>().swap(page_bounds);return;
                }
                remaining-=t->digits.capacity();
            }
            used=options.index_bytes-remaining;
            page_bounds.push_back(std::move(b));
        }
        stat.page_summaries=page_bounds.size();
    }
    template<class Visitor>
    void visit_paged_candidates(const Time& begin,const Time& end,QueryMode mode,Visitor visitor,std::size_t firstBlock=0) {
        auto width=reader.directory_page_rows();
        for(std::size_t page=firstBlock/width;page<reader.directory_pages();++page) {
            if(!page_bounds.empty()) {
                const auto& b=page_bounds[page];
                if(!(b.min<end) || (mode==QueryMode::overlaps?b.end:b.max)<begin)continue;
            }
            auto start=page*width,count=std::min(width,reader.blocks()-start);
            for(std::size_t j=0;j<count;++j)
                if(start+j>=firstBlock && paged_candidate(start+j,begin,end,mode) && !visitor(start+j))return;
        }
    }
    static void extend(Bounds& b,const Interval& n,bool& empty) {
        if(empty || n.start<b.min) b.min=n.start;
        if(empty || b.max<n.start) b.max=n.start;
        if(empty || b.end<n.end) b.end=n.end;
        empty=false;
    }
    static bool same(const Bounds& a,const Bounds& b) {
        return equal(a.min,b.min) && equal(a.max,b.max) && equal(a.end,b.end);
    }
    void check_cached(std::size_t id,V bytes) const {
        if(verified || paged) return; // Reader verifies every visited paged block's bounds
        Bounds actual; bool empty=true;
        std::size_t p=0;
        while(p<bytes.size()) {
            auto n=get32(bytes,p+4); p+=8;
            check(n<=bytes.size()-p,"invalid cached note");
            extend(actual,interval(bytes.substr(p,static_cast<std::size_t>(n))),empty);
            p+=static_cast<std::size_t>(n);
        }
        check(!empty && same(actual,bounds[id]),"embedded temporal index mismatch");
    }
    bool paged_candidate(std::size_t id,const Time& begin,const Time& end,QueryMode mode) {
        if(!reader.indexed())return true;
        auto b=reader.block_bounds(id);
        return Time::parse(b[0])<end && !(Time::parse(b[mode==QueryMode::overlaps?2:1])<begin);
    }
    std::vector<std::size_t> candidates(const Time& begin,const Time& end,QueryMode mode) const {
        check(!(end<begin),"reversed time interval");
        std::vector<std::size_t> ids;
        if(!(begin<end)) return ids;
        auto stop=std::lower_bound(order.begin(),order.end(),end,[&](auto id,const Time& t) {
            return bounds[id].min<t;
        });
        auto i=static_cast<std::size_t>(stop-order.begin());
        const auto& prefix=mode==QueryMode::overlaps?prefix_end:prefix_max;
        auto upper=[&](std::size_t id)->const Time& {return mode==QueryMode::overlaps?bounds[id].end:bounds[id].max;};
        while(i) {
            --i;
            if(upper(prefix[i])<begin) break;
            auto id=order[i];
            if(!(upper(id)<begin)) ids.push_back(id);
        }
        std::sort(ids.begin(),ids.end()); return ids;
    }
    auto find(std::size_t id) {
        return std::find_if(cache.begin(),cache.end(),[&](const Cached& e){return e.id==id;});
    }
    void insert(std::size_t id,Block data) {
        // Charge retained string capacity, cache entry and conservative
        // bookkeeping allowance; this is not a process-wide RSS bound.
        auto charge=data->capacity()+sizeof(Cached)+128;
        if(charge>options.cache_bytes) return;
        auto old=find(id);
        if(old!=cache.end()) { cache.splice(cache.begin(),cache,old); return; }
        while(stat.cached_bytes>options.cache_bytes-charge) {
            stat.cached_bytes-=cache.back().charge; cache.pop_back(); ++stat.evictions;
        }
        cache.push_front({id,charge,std::move(data)}); stat.cached_bytes+=charge;
        stat.cached_blocks=cache.size();
    }
    Block get(std::size_t id) {
        auto it=find(id);
        if(it!=cache.end()) {
            ++stat.hits; cache.splice(cache.begin(),cache,it); return cache.front().data;
        }
        ++stat.misses;
        auto data=read_block(reader,id,options.max_notes); ++stat.decoded_blocks;
        check_cached(id,*data); insert(id,data); return data;
    }
};
TemporalReader::TemporalReader(const std::filesystem::path& p,StreamingOptions o,const NoteVisitor& admission,const AddressedVisitor& addressed,const ManifestVisitor& metadata,const SectionPageVisitor& sections)
    :impl_(std::make_unique<Impl>(p,o,admission,addressed,metadata,sections)) {}
TemporalReader::~TemporalReader()=default;
DecodedWindowStats TemporalReader::decoded_window_stats() const noexcept{return impl_->reader.decoded_window_stats();}
bool TemporalReader::fully_verified() const noexcept { return impl_->verified; }
U TemporalReader::notes() const noexcept { return impl_->total; }
std::size_t TemporalReader::blocks() const noexcept { return impl_->reader.blocks(); }
unsigned TemporalReader::revision() const noexcept{return impl_->reader.revision();}
std::uint64_t TemporalReader::sections() const noexcept{return impl_->reader.sections();}
std::uint64_t TemporalReader::section_pages() const noexcept{return impl_->reader.section_pages();}
std::size_t TemporalReader::section_page_rows() const noexcept{return impl_->reader.section_page_rows();}
std::string TemporalReader::section_page_json(std::uint64_t page){return impl_->reader.section_page_json(page);}
const std::string& TemporalReader::manifest_json() const noexcept {return impl_->reader.manifest_json();}
StreamingStats TemporalReader::stats() const noexcept { return impl_->stat; }
void TemporalReader::clear_cache() noexcept {
    impl_->cache.clear(); impl_->stat.cached_bytes=0; impl_->stat.cached_blocks=0;
}
U TemporalReader::query(V start,V stop,const NoteVisitor& visitor,U budget,QueryMode mode) {
    auto begin=Time::parse(start),end=Time::parse(stop);
    U count=0;
    check(!(end<begin),"reversed time interval");
    if(!(begin<end))return 0;
    auto visit=[&](std::size_t id) {
        auto block=impl_->get(id); V bytes(*block);
        std::size_t p=0;
        while(p<bytes.size()) {
            auto section=get32(bytes,p),n=get32(bytes,p+4); p+=8;
            check(n<=bytes.size()-p,"invalid cached note");
            auto json=bytes.substr(p,static_cast<std::size_t>(n)); p+=static_cast<std::size_t>(n);
            auto t=interval(json);
            if(t.start<end && (!(t.start<begin) || (mode==QueryMode::overlaps && begin<t.end))) {
                check(count<budget,"query result exceeds note budget"); ++count;
                if(visitor) visitor(NoteRecord{static_cast<std::uint32_t>(section),json});
            }
        }
    };
    if(impl_->paged) {
        impl_->visit_paged_candidates(begin,end,mode,[&](std::size_t id){visit(id);return true;});
    } else for(auto id:impl_->candidates(begin,end,mode))visit(id);
    return count;
}
PagePosition TemporalReader::page(V start,V stop,PagePosition position,U max_records,
                                 std::size_t max_bytes,const PageVisitor& visitor,QueryMode mode) {
    check(max_records>0 && max_bytes>0,"invalid page budget");
    auto begin=Time::parse(start),end=Time::parse(stop);
    check(!(end<begin),"reversed time interval");
    if(position.done)return position;
    check(position.next.block<=impl_->reader.blocks(),"invalid page position");
    U count=0;std::size_t charge=0;
    PagePosition result{{impl_->reader.blocks(),0},true};
    if(!(begin<end))return result;
    auto visit=[&](std::size_t id){
        if(id<position.next.block)return true;
        auto block=impl_->get(id);V bytes(*block);
        std::size_t p=id==position.next.block?position.byte_offset:0;
        U row=id==position.next.block?position.next.row:0;
        check(p<=bytes.size() && row<=p/8 && (p==0)==(row==0),"invalid page continuation");
        while(p<bytes.size()) {
            auto record_start=p;
            auto section=get32(bytes,p),n=get32(bytes,p+4);p+=8;
            check(n<=bytes.size()-p,"invalid cached note");
            auto json=bytes.substr(p,static_cast<std::size_t>(n));p+=static_cast<std::size_t>(n);
            auto ordinal=row++;
            auto t=interval(json);
            if(!(t.start<end && (!(t.start<begin) || (mode==QueryMode::overlaps && begin<t.end))))continue;
            auto cost=std::size_t(n)+8;
            check(cost<=max_bytes,"individual record exceeds page byte budget");
            if(count==max_records || cost>max_bytes-charge){result={{id,ordinal},false,record_start};return false;}
            ++count;charge+=cost;
            if(visitor)visitor({id,ordinal},NoteRecord{static_cast<std::uint32_t>(section),json});
        }
        return true;
    };
    if(impl_->paged)impl_->visit_paged_candidates(begin,end,mode,visit,position.next.block);
    else for(auto id:impl_->candidates(begin,end,mode))if(!visit(id))break;
    return result;
}
void TemporalReader::prefetch(V start,V stop,std::size_t max_blocks,QueryMode mode) {
    auto begin=Time::parse(start),end=Time::parse(stop);
    check(!(end<begin),"reversed time interval");
    if(!(begin<end) || !impl_->options.cache_bytes || !max_blocks) return;
    std::vector<std::size_t> work;
    if(impl_->paged) {
        impl_->visit_paged_candidates(begin,end,mode,[&](std::size_t id){
            if(impl_->find(id)==impl_->cache.end())work.push_back(id);
            return work.size()<max_blocks;
        });
    } else for(auto id:impl_->candidates(begin,end,mode)) {
        if(impl_->find(id)==impl_->cache.end()) work.push_back(id);
        if(work.size()>=max_blocks) break;
    }
    // Paged readers validate their directory at construction. Opening one
    // per prefetched block is proportional to the entire archive's directory.
    // Reuse the already admitted reader for paged prefetch; exact validation
    // of each requested block and bounded cache insertion are unchanged.
    if(impl_->paged||impl_->options.workers==1){
        for(auto id:work){
            auto data=read_block(impl_->reader,id,impl_->options.max_notes);
            ++impl_->stat.decoded_blocks;
            impl_->check_cached(id,*data);
            impl_->insert(id,std::move(data));
        }
        return;
    }
    for(std::size_t i=0;i<work.size();) {
        auto n=std::min<std::size_t>(impl_->options.workers,work.size()-i);
        std::vector<std::future<Block>> jobs; jobs.reserve(n);
        for(std::size_t j=0;j<n;++j) {
            auto path=impl_->path; auto id=work[i+j]; auto budget=impl_->options.max_notes;
            jobs.push_back(std::async(std::launch::async,[path,id,budget,reuse=impl_->options.reuse_decoded_blocks] {
                Reader reader(path,reuse); return read_block(reader,id,budget);
            }));
        }
        for(std::size_t j=0;j<n;++j) {
            auto data=jobs[j].get(); ++impl_->stat.decoded_blocks;
            impl_->check_cached(work[i+j],*data);
            impl_->insert(work[i+j],std::move(data));
        }
        i+=n;
    }
}
}
