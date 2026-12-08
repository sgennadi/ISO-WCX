#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <linux/fs.h>
#endif

namespace iso_wcx {
// Environment switches are for deterministic fallback coverage in QA.
inline bool image_stage_clone_disabled(const char* name) {
#ifdef _WIN32
    char* value=nullptr;
    std::size_t length=0;
    const auto status=_dupenv_s(&value,&length,name);
    const bool disabled=status==0 && value!=nullptr;
    std::free(value);
    return disabled;
#else
    return std::getenv(name)!=nullptr;
#endif
}

#ifdef _WIN32
namespace image_stage_detail {
inline constexpr std::uint64_t clone_alignment=64u*1024u;
inline bool copy_clone_tail(HANDLE source,HANDLE dest,
                            std::uint64_t prefix,std::uint64_t size) {
    if(prefix>size || size-prefix>=clone_alignment ||
       size>static_cast<std::uint64_t>(std::numeric_limits<LONGLONG>::max()))
        return false;
    if(prefix==size)return true;
    LARGE_INTEGER position{};
    position.QuadPart=static_cast<LONGLONG>(prefix);
    if(!SetFilePointerEx(source,position,nullptr,FILE_BEGIN) ||
       !SetFilePointerEx(dest,position,nullptr,FILE_BEGIN))return false;
    std::array<unsigned char,static_cast<std::size_t>(clone_alignment)> buffer{};
    const DWORD wanted=static_cast<DWORD>(size-prefix);
    DWORD received=0,written=0;
    return ReadFile(source,buffer.data(),wanted,&received,nullptr)!=0 &&
           received==wanted &&
           WriteFile(dest,buffer.data(),wanted,&written,nullptr)!=0 &&
           written==wanted;
}
}
#endif

// Only clone into a newly created private sibling. Never use hardlinks.
// Failed clones are removed before the caller's conventional copy fallback.
// A caller must still verify the source identity and validate the stage.
// Windows clones the aligned prefix and copies the exact final partial
// cluster. The source is never opened writable.
inline bool try_clone_image_stage(const std::filesystem::path& original,
                                 const std::filesystem::path& staged,
                                 std::uint64_t size) {
#ifdef __linux__
    const int source=::open(original.c_str(),O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
    if(source<0)return false;
    const int dest=::open(staged.c_str(),
                          O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC|O_NOFOLLOW,0600);
    if(dest<0) {
        ::close(source);
        return false;
    }
    struct stat st{};
    const bool source_ok=::fstat(source,&st)==0 && S_ISREG(st.st_mode) &&
                         st.st_size>=0 &&
                         static_cast<std::uint64_t>(st.st_size)==size;
    const bool cloned=source_ok && ::ioctl(dest,FICLONE,source)==0;
    const bool closed_dest=::close(dest)==0;
    ::close(source);
    if(cloned && closed_dest &&
       std::filesystem::file_size(staged)==size)return true;
    std::error_code ec;
    std::filesystem::remove(staged,ec);
    if(ec)throw std::runtime_error("cannot discard incomplete image reflink stage");
    return false;
#elif defined(_WIN32)
    // ReFS and supported NTFS block cloning require aligned offsets and
    // lengths. A conservative 64 KiB multiple covers standard cluster
    // sizes; unsupported geometry retains the conventional fallback.
    constexpr auto alignment=image_stage_detail::clone_alignment;
    constexpr std::uint64_t chunk=64u*1024u*1024u;
    if(size<alignment ||
       size>static_cast<std::uint64_t>(
           std::numeric_limits<LONGLONG>::max()))return false;
    const HANDLE source=CreateFileW(
        original.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(source==INVALID_HANDLE_VALUE)return false;
    BY_HANDLE_FILE_INFORMATION info{};
    LARGE_INTEGER source_size{};
    if(!GetFileInformationByHandle(source,&info) ||
       (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
       !GetFileSizeEx(source,&source_size) || source_size.QuadPart<0 ||
       static_cast<std::uint64_t>(source_size.QuadPart)!=size) {
        CloseHandle(source);
        return false;
    }
    const HANDLE dest=CreateFileW(
        staged.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,
        CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(dest==INVALID_HANDLE_VALUE) {
        CloseHandle(source);
        return false;
    }
    LARGE_INTEGER end{};
    end.QuadPart=static_cast<LONGLONG>(size);
    bool cloned=SetFilePointerEx(dest,end,nullptr,FILE_BEGIN)!=0 &&
                SetEndOfFile(dest)!=0;
    const auto prefix=size-size%alignment;
    for(std::uint64_t offset=0;cloned && offset<prefix;) {
        const auto length=std::min<std::uint64_t>(prefix-offset,chunk);
        DUPLICATE_EXTENTS_DATA data{};
        data.FileHandle=source;
        data.SourceFileOffset.QuadPart=static_cast<LONGLONG>(offset);
        data.TargetFileOffset.QuadPart=static_cast<LONGLONG>(offset);
        data.ByteCount.QuadPart=static_cast<LONGLONG>(length);
        DWORD returned=0;
        cloned=DeviceIoControl(dest,FSCTL_DUPLICATE_EXTENTS_TO_FILE,
                               &data,sizeof(data),nullptr,0,
                               &returned,nullptr)!=0;
        offset+=length;
    }
    if(cloned)cloned=image_stage_detail::copy_clone_tail(source,dest,prefix,size);
    const bool closed_dest=CloseHandle(dest)!=0;
    CloseHandle(source);
    std::error_code ec;
    if(cloned && closed_dest &&
       std::filesystem::file_size(staged,ec)==size && !ec)return true;
    ec.clear();
    std::filesystem::remove(staged,ec);
    if(ec)throw std::runtime_error("cannot discard incomplete image block-clone stage");
    return false;
#else
    (void)original;
    (void)staged;
    (void)size;
    return false;
#endif
}

}
