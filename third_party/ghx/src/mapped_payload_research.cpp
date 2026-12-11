#include "ghx/mapped_payload_research.hpp"
#include "ghx/codec.hpp"
#include <limits>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ghx::research {
namespace {
void require(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
}
struct MappedPayload::Impl {
    const char* base=nullptr;
    std::size_t extent=0,delta=0,length=0;
#ifdef _WIN32
    HANDLE file=INVALID_HANDLE_VALUE,mapping=nullptr;
#else
    int fd=-1;
#endif
    ~Impl(){
#ifdef _WIN32
        if(base)UnmapViewOfFile(base);
        if(mapping)CloseHandle(mapping);
        if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);
#else
        if(base)munmap(const_cast<char*>(base),extent);
        if(fd>=0)close(fd);
#endif
    }
    void open(const std::filesystem::path& path,std::uint64_t offset,std::size_t n){
        require(n>0&&n<=max_block,"mapping payload extent");
        std::uint64_t size=0,granularity=0;
#ifdef _WIN32
        file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL,nullptr);
        require(file!=INVALID_HANDLE_VALUE,"cannot open mapped payload");
        LARGE_INTEGER length_on_disk{};
        require(GetFileType(file)==FILE_TYPE_DISK&&GetFileSizeEx(file,&length_on_disk)&&length_on_disk.QuadPart>=0,"mapped file extent");
        size=static_cast<std::uint64_t>(length_on_disk.QuadPart);
        SYSTEM_INFO info{};GetSystemInfo(&info);granularity=info.dwAllocationGranularity;
#else
        fd=::open(path.c_str(),O_RDONLY);
        require(fd>=0,"cannot open mapped payload");
        struct stat st{};
        require(fstat(fd,&st)==0&&S_ISREG(st.st_mode)&&st.st_size>=0,"mapped file extent");
        size=static_cast<std::uint64_t>(st.st_size);
        auto page=sysconf(_SC_PAGESIZE);require(page>0,"invalid mapping page size");
        granularity=static_cast<std::uint64_t>(page);
#endif
        require(granularity>0&&offset<=size&&n<=size-offset,"mapping outside file");
        auto aligned=offset-offset%granularity;
        auto d=offset-aligned;
        require(d<=std::numeric_limits<std::size_t>::max()-n,"mapping alignment overflow");
        delta=static_cast<std::size_t>(d);extent=delta+n;length=n;
#ifdef _WIN32
        mapping=CreateFileMappingW(file,nullptr,PAGE_READONLY,0,0,nullptr);
        require(mapping!=nullptr,"cannot create file mapping");
        base=static_cast<const char*>(MapViewOfFile(mapping,FILE_MAP_READ,
            static_cast<DWORD>(aligned>>32),static_cast<DWORD>(aligned&0xffffffffu),extent));
        require(base!=nullptr,"cannot map payload");
#else
        require(aligned<=static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()),"mapping offset exceeds off_t");
        void* ptr=mmap(nullptr,extent,PROT_READ,MAP_PRIVATE,fd,static_cast<off_t>(aligned));
        require(ptr!=MAP_FAILED,"cannot map payload");
        base=static_cast<const char*>(ptr);
#endif
    }
};
MappedPayload::MappedPayload(const std::filesystem::path& path,std::uint64_t offset,std::size_t length)
    :impl_(std::make_unique<Impl>()){impl_->open(path,offset,length);}
MappedPayload::~MappedPayload()=default;
std::string_view MappedPayload::bytes()const noexcept{return {impl_->base+impl_->delta,impl_->length};}
}
