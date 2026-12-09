#pragma once
// Windows paired asynchronous readback. No hash substitution,
// skipped bytes, worker-thread UI callbacks or writes to either image.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "iso_wcx/archive_edit.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <utility>
#include <vector>

namespace iso_wcx::optical_async_detail {
inline bool enabled() noexcept {
    wchar_t flag[2]{};
    SetLastError(ERROR_SUCCESS);
    const DWORD count=GetEnvironmentVariableW(L"ISO_WCX_OPTICAL_ASYNC_VERIFY",flag,2);
    // Default on only when the variable is absent. Explicit 0 and invalid
    // values conservatively select the serial verifier; 1 opts in.
    if(count==0)return GetLastError()==ERROR_ENVVAR_NOT_FOUND;
    return count==1 && flag[0]==L'1';
}

// Each request owns its event and file handle. If the peer submission or
// completion fails, CancelIoEx and GetOverlappedResult drain the first
// request before its buffer or OVERLAPPED storage can be destroyed.
class Reader final {
    HANDLE file_=INVALID_HANDLE_VALUE;
    HANDLE event_=nullptr;
    OVERLAPPED request_{};
    bool pending_=false;
public:
    explicit Reader(const std::filesystem::path& path) {
        file_=CreateFileW(path.c_str(),GENERIC_READ,
            FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
        if(file_!=INVALID_HANDLE_VALUE)
            event_=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    }
    Reader(const Reader&)=delete;
    Reader& operator=(const Reader&)=delete;
    ~Reader() noexcept { close(); }
    // Idempotent cleanup on normal completion and all error paths.
    // Drain the request before releasing its event or backing buffer.
    void close() noexcept {
        if(pending_) {
            CancelIoEx(file_,&request_);
            DWORD ignored=0;
            GetOverlappedResult(file_,&request_,&ignored,TRUE);
            pending_=false;
        }
        if(event_) {
            CloseHandle(event_);
            event_=nullptr;
        }
        if(file_!=INVALID_HANDLE_VALUE) {
            CloseHandle(file_);
            file_=INVALID_HANDLE_VALUE;
        }
    }
    bool valid() const noexcept {
        return file_!=INVALID_HANDLE_VALUE && event_!=nullptr;
    }
    void submit(std::uint64_t offset,char* buffer,DWORD amount) {
        if(pending_ || !ResetEvent(event_))
            throw EditUnsupported("cannot reset optical asynchronous read");
        request_={};
        request_.hEvent=event_;
        request_.Offset=static_cast<DWORD>(offset);
        request_.OffsetHigh=static_cast<DWORD>(offset>>32);
        // Passing a null byte-count is valid for an overlapped ReadFile.
        // GetOverlappedResult supplies the exact completion length even
        // when the filesystem completed the request synchronously.
        if(!ReadFile(file_,buffer,amount,nullptr,&request_) &&
           GetLastError()!=ERROR_IO_PENDING)
            throw EditUnsupported("cannot submit optical asynchronous read");
        pending_=true;
    }
    void complete(DWORD amount) {
        DWORD received=0;
        const BOOL ok=GetOverlappedResult(file_,&request_,&received,TRUE);
        // A failed blocking completion is conservatively drained by the
        // destructor. ERROR_IO_PENDING is never interpreted as success.
        if(!ok)
            throw EditUnsupported("optical asynchronous read failed");
        pending_=false;
        if(received!=amount)
            throw EditUnsupported("optical asynchronous read was truncated");
    }
};

inline bool verify(const std::filesystem::path& original,
                   const std::filesystem::path& staged,
                   const std::vector<std::pair<std::uint64_t,std::uint64_t>>& merged,
                   const EditProgress& progress) {
    constexpr std::uint64_t max_buffer=4u*1024u*1024u;
    std::uint64_t longest=0;
    for(const auto& range:merged)longest=std::max(longest,range.second);
    const auto buffer_size=static_cast<std::size_t>(std::min(max_buffer,longest));
    // Buffers precede readers in declaration order so that pending requests
    // always drain before the backing memory is released during unwinding.
    std::vector<char> a(buffer_size),b(buffer_size);
    Reader source(original),copy(staged);
    if(!source.valid() || !copy.valid()) {
        copy.close();
        source.close();
        return false;
    }
    try {
        for(const auto& [begin,length]:merged) {
            auto offset=begin,remaining=length;
            while(remaining) {
                if(progress && !progress())throw EditCancelled();
                const DWORD amount=static_cast<DWORD>(
                    std::min<std::uint64_t>(remaining,buffer_size));
                source.submit(offset,a.data(),amount);
                copy.submit(offset,b.data(),amount);
                source.complete(amount);
                copy.complete(amount);
                if(std::memcmp(a.data(),b.data(),amount)!=0)
                    throw EditUnsupported(
                        "staged writer changed protected ISO/El Torito data");
                offset+=amount;
                remaining-=amount;
            }
        }
    } catch(...) {
        // Explicit close before rethrow: Windows ASan reproduced leaked
        // handles when relying solely on compiler-generated unwinding.
        copy.close();
        source.close();
        throw;
    }
    copy.close();
    source.close();
    return true;
}
} // namespace iso_wcx::optical_async_detail
#endif
