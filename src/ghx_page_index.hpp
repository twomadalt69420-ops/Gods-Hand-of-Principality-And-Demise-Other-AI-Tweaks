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
    size_t limit_;
    bool sealed_=false;
    static void require(bool b,const char* m){if(!b)throw std::runtime_error(m);}
    void write(const T& value){
        require(std::fwrite(&value,sizeof(T),1,file_.get())==1,"GHX gameplay index disk write failed");
    }
    void spill(){
        file_.reset(std::tmpfile());
        require(bool(file_),"cannot create GHX gameplay index spool");
        for(const auto& item:memory_)write(item);
        std::vector<T>().swap(memory_);
    }
public:
    explicit GhxPageIndex(size_t bytes):limit_(bytes/sizeof(T)){}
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
        if(file_)write(value);else memory_.push_back(value);
        ++size_;
    }
    void seal(){
        if(file_)require(std::fflush(file_.get())==0,"GHX gameplay index flush failed");
        sealed_=true;
    }
    T at(uint64_t index)const{
        require(sealed_&&index<size_,"invalid GHX gameplay index access");
        if(!file_)return memory_[static_cast<size_t>(index)];
        const auto offset=byteOffset(index);
#ifdef _WIN32
        require(_fseeki64(file_.get(),static_cast<__int64>(offset),SEEK_SET)==0,"GHX gameplay index seek failed");
#else
        require(offset<=uint64_t(std::numeric_limits<off_t>::max())&&
                fseeko(file_.get(),static_cast<off_t>(offset),SEEK_SET)==0,"GHX gameplay index seek failed");
#endif
        T value{};
        require(std::fread(&value,sizeof(T),1,file_.get())==1,"GHX gameplay index read failed");
        return value;
    }
    // Binary search over monotone fields; the predicate is true for the
    // initial prefix. This does not materialize disk-backed entries.
    template<class Predicate> uint64_t partition(Predicate before)const{
        uint64_t lo=0,hi=size_;
        while(lo<hi){auto mid=lo+(hi-lo)/2;if(before(at(mid)))lo=mid+1;else hi=mid;}
        return lo;
    }
};
}
