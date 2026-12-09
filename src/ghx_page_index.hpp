#pragma once
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <vector>
#ifndef _WIN32
#include <sys/types.h>
#endif

namespace gh {
// Session-local, fixed-width index. No persistent or untrusted index input.
// A bounded in-memory prefix spills to an anonymous temporary file once.
// The write phase is append-only; random reads are available after seal().
template<class T> class GhxPageIndex {
    static_assert(std::is_trivially_copyable_v<T>);
    std::vector<T> memory_;
    std::unique_ptr<std::FILE,decltype(&std::fclose)> file_{nullptr,std::fclose};
    uint64_t size_=0;
    size_t limit_,fenceLimit_,readRows_;
    // Fence k is the exact record at k * fenceStride_. When the
    // bounded table fills, retain even fences and double the stride.
    std::vector<T> fences_;
    uint64_t fenceStride_=256;
    mutable std::vector<T> readCache_;
    mutable uint64_t readStart_=UINT64_MAX, diskReads_=0;
    bool sealed_=false;
    static void require(bool b,const char* m){if(!b)throw std::runtime_error(m);}
    void write(const T& value){
        require(std::fwrite(&value,sizeof(T),1,file_.get())==1,"GHX gameplay index disk write failed");
    }
    void sample(uint64_t ordinal,const T& value){
        if(fenceLimit_<2 || ordinal%fenceStride_)return;
        if(fences_.empty())fences_.reserve(fenceLimit_);
        if(fences_.size()==fenceLimit_){
            // The archive offset limit is at most INT64_MAX, so a
            // stride doubling here cannot overflow uint64_t.
            for(size_t i=0;i<(fences_.size()+1)/2;++i)fences_[i]=fences_[2*i];
            fences_.resize((fences_.size()+1)/2);
            fenceStride_*=2;
            if(ordinal%fenceStride_)return;
        }
        fences_.push_back(value);
    }
    void spill(){
        file_.reset(std::tmpfile());
        require(bool(file_),"cannot create GHX gameplay index spool");
        uint64_t ordinal=0;
        for(const auto& item:memory_){sample(ordinal++,item);write(item);}
        std::vector<T>().swap(memory_);
    }
public:
    // Auxiliary caches are separately bounded; a zero resident budget
    // still forces the complete index to disk, not a resident copy.
    explicit GhxPageIndex(size_t bytes,size_t fenceBytes=65536,size_t readBytes=8192)
        :limit_(bytes/sizeof(T)),fenceLimit_(std::min<size_t>(fenceBytes,65536)/sizeof(T)),
         readRows_(std::max<size_t>(1,std::min<size_t>(readBytes,8192)/sizeof(T))){}
    uint64_t diskReadCalls()const noexcept{return diskReads_;}
    uint64_t fenceStride()const noexcept{return fenceStride_;}
    uint64_t size()const noexcept{return size_;}
    // The logical ordinal is independent of the host address space.
    static constexpr uint64_t maxEntries() noexcept {
#ifdef _WIN32
        return uint64_t(INT64_MAX)/sizeof(T);
#else
        return uint64_t(std::numeric_limits<off_t>::max())/sizeof(T);
#endif
    }
    static uint64_t byteOffset(uint64_t index){
        require(index<maxEntries(),"GHX gameplay index offset overflow");
        return index*sizeof(T);
    }
    bool diskBacked()const noexcept{return bool(file_);}
    void append(const T& value){
        require(!sealed_,"GHX gameplay index sealed");
        require(size_<maxEntries(),"GHX gameplay index offset overflow");
        if(!file_){
            if(size_>=limit_)spill();
            else if(memory_.size()==memory_.capacity()){
                auto cap=memory_.capacity();
                auto next=cap?cap+std::min(cap,limit_-cap):size_t(1);
                memory_.reserve(next);
                if(memory_.capacity()>limit_)spill();
            }
        }
        if(file_){sample(size_,value);write(value);}else memory_.push_back(value);
        ++size_;
    }
    void seal(){
        if(file_)require(std::fflush(file_.get())==0,"GHX gameplay index flush failed");
        sealed_=true;
    }
    T at(uint64_t index)const{
        require(sealed_&&index<size_,"invalid GHX gameplay index access");
        if(!file_)return memory_[static_cast<size_t>(index)];
        if(index>=readStart_ && index-readStart_<readCache_.size())
            return readCache_[static_cast<size_t>(index-readStart_)];
        const uint64_t start=index-index%readRows_;
        const auto rows=static_cast<size_t>(std::min<uint64_t>(readRows_,size_-start));
        const auto offset=byteOffset(start);
        readStart_=UINT64_MAX; // do not publish partially read cache on failure
        readCache_.resize(rows);
#ifdef _WIN32
        require(_fseeki64(file_.get(),static_cast<__int64>(offset),SEEK_SET)==0,"GHX gameplay index seek failed");
#else
        require(offset<=uint64_t(std::numeric_limits<off_t>::max())&&
                fseeko(file_.get(),static_cast<off_t>(offset),SEEK_SET)==0,"GHX gameplay index seek failed");
#endif
        require(std::fread(readCache_.data(),sizeof(T),rows,file_.get())==rows,"GHX gameplay index read failed");
        readStart_=start;
        if(diskReads_!=UINT64_MAX)++diskReads_;
        return readCache_[static_cast<size_t>(index-start)];
    }
    // Binary search over monotone fields; the predicate is true for the
    // initial prefix. This does not materialize disk-backed entries.
    template<class Predicate> uint64_t partition(Predicate before)const{
        uint64_t lo=0,hi=size_;
        require(sealed_,"GHX gameplay index not sealed");
        if(!fences_.empty()){
            // Upper/lower bounds work for any monotone prefix predicate,
            // including equal keys split across fence or block boundaries.
            const auto it=std::partition_point(fences_.begin(),fences_.end(),before);
            const auto n=uint64_t(it-fences_.begin());
            if(n)lo=(n-1)*fenceStride_+1;
            if(n<fences_.size())hi=n*fenceStride_;
        }
        while(lo<hi){auto mid=lo+(hi-lo)/2;if(before(at(mid)))lo=mid+1;else hi=mid;}
        return lo;
    }
};
}
