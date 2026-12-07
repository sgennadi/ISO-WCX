#pragma once
// Interactive raw ISO metadata cache. Never used by edit preflight or
// staged readback. A short-lived read lease prevents modification during
// parsing/extraction; no source handle survives an idle panel.
#ifdef _WIN32
#include "iso_wcx/disc.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cwchar>
#include <mutex>
#include <optional>
#include <utility>
namespace iso_wcx {
struct OpticalPanelIdentity {
    DWORD volume{},file_high{},file_low{};
    std::uint64_t size{};
    LONGLONG change{},write{};
    bool operator==(const OpticalPanelIdentity&) const = default;
};
namespace optical_panel {
inline bool local_ntfs(const std::filesystem::path& path) {
    wchar_t volume[MAX_PATH]{},fsname[MAX_PATH]{};
    return GetVolumePathNameW(path.c_str(),volume,MAX_PATH) &&
        GetDriveTypeW(volume)==DRIVE_FIXED &&
        GetVolumeInformationW(volume,nullptr,0,nullptr,nullptr,nullptr,fsname,MAX_PATH) &&
        _wcsicmp(fsname,L"NTFS")==0;
}
class ReadLease final {
    HANDLE h_=INVALID_HANDLE_VALUE;
    std::optional<OpticalPanelIdentity> id_;
public:
    explicit ReadLease(const std::filesystem::path& path) noexcept {
        // Require read access, not merely permission to query attributes.
        h_=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
            OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        if(h_==INVALID_HANDLE_VALUE)return;
        BY_HANDLE_FILE_INFORMATION info{};
        FILE_BASIC_INFO basic{};
        if(GetFileInformationByHandle(h_,&info) &&
           GetFileInformationByHandleEx(h_,FileBasicInfo,&basic,sizeof(basic)) &&
           !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))) {
            id_=OpticalPanelIdentity{info.dwVolumeSerialNumber,
                info.nFileIndexHigh,info.nFileIndexLow,
                (std::uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow,
                basic.ChangeTime.QuadPart,basic.LastWriteTime.QuadPart};
        }
    }
    ~ReadLease(){if(h_!=INVALID_HANDLE_VALUE)CloseHandle(h_);}
    ReadLease(const ReadLease&)=delete;
    ReadLease& operator=(const ReadLease&)=delete;
    const auto& identity() const noexcept{return id_;}
};
struct Listing {
    std::filesystem::path path;
    OpticalPanelIdentity identity;
    std::string format;
    std::vector<Item> entries;
};
inline std::mutex cache_mutex;
inline std::shared_ptr<const Listing> cache;
inline std::shared_ptr<const Listing> find(const std::filesystem::path& path,
    const OpticalPanelIdentity& id) {
    std::lock_guard lock(cache_mutex);
    if(!cache || cache->path!=path)return {};
    if(cache->identity!=id){cache.reset();return {};}
    return cache;
}
inline void remember(const std::filesystem::path& path,const OpticalPanelIdentity& id,
    const std::string& format,const std::vector<Item>& entries) {
    constexpr std::uint64_t budget=32u*1024u*1024u;
    std::uint64_t estimate=0;
    for(const auto& entry:entries) {
        // Only raw single-source ISO entries may be cached. No sidecars,
        // inline compressed content, or virtual disk dependencies.
        if(!entry.direct_source.empty() || !entry.inline_data.empty() ||
           entry.chd_audio_track || entry.source_index!=0xffffffffu)return;
        estimate+=sizeof(Item)+entry.path.size()+64+
            entry.extents.size()*sizeof(Extent);
        if(estimate>budget)return;
    }
    try {
        auto listing=std::make_shared<Listing>(Listing{path,id,format,entries});
        std::lock_guard lock(cache_mutex);
        cache=std::move(listing);
    }catch(const std::bad_alloc&) { /* optional performance cache */ }
}
} // namespace optical_panel
} // namespace iso_wcx
#endif
