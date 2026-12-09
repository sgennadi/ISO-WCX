#include "iso_wcx/wim_archive.hpp"
#include "iso_wcx/wim_parts.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <array>
#include <cstdint>
// Public Windows WIMGAPI ABI; no optional ADK wimgapi.h header required.
// This structure starts with WIN32_FIND_DATAW, followed by WIM metadata.
// The public WIMGAPI ABI inherits WIN32_FIND_DATAW. On the tested
// Windows Server 2025 native API, WIMFindFirstImageFile writes 16 bytes
// beyond the published layout on both Win32 and x64. Reserve that exact
// observed extension inside the object, then guard against future overruns.
// No external ADK DLL/header is needed in the distributed WCX binaries.
struct WimFindData : WIN32_FIND_DATAW {
    BYTE hash[20];
    SECURITY_DESCRIPTOR* security_descriptor;
    wchar_t** alternate_names;
    BYTE* reparse_data;
    DWORD reparse_length;
    ULARGE_INTEGER resource_size;
    std::array<std::uint8_t,16> observed_wimgapi_tail{};
};
static_assert(sizeof(WimFindData)==(sizeof(void*)==4 ? 656u : 672u),
              "Unexpected Windows WIM_FIND_DATA ABI layout");


#include <algorithm>
#include <optional>
#include <cctype>
#include <cwctype>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace iso_wcx {
namespace {
void require(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}
[[noreturn]] void fail_windows(const char* what) {
    throw std::runtime_error(std::string(what) + " (Win32 " +
                             std::to_string(GetLastError()) + ")");
}
template<typename T> T get_api(HMODULE module, const char* name) {
    const auto address = GetProcAddress(module, name);
    require(address != nullptr, "required Windows WIMGAPI export is unavailable");
    return reinterpret_cast<T>(address);
}
bool is_valid(HANDLE h) noexcept {
    return h != nullptr && h != INVALID_HANDLE_VALUE;
}

std::string utf8(const std::wstring& text) {
    require(!text.empty() && text.size() < 2048,
            "WIM filename is too long");
    const int required = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    require(required > 0 && required <= 8192, "invalid Unicode in WIM filename");
    std::string result(static_cast<std::size_t>(required), '\0');
    require(WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
        static_cast<int>(text.size()), result.data(), required, nullptr, nullptr)
            == required, "could not encode WIM filename");
    return result;
}

bool safe_name(const std::wstring& name) {
    if (name.empty() || name == L"." || name == L".." ||
        name.size() > 255 || name.back() == L'.' || name.back() == L' ')
        return false;
    for (const wchar_t c : name) {
        if (c < 32 || c == L'/' || c == L'\\' || c == L':' ||
            c == L'*' || c == L'?' || c == L'\"' || c == L'<' ||
            c == L'>' || c == L'|' || c == 0x7f) return false;
    }
    auto base = name.substr(0, name.find(L'.'));
    std::transform(base.begin(), base.end(), base.begin(),
                   [](wchar_t c) { return std::towupper(c); });
    if (base == L"CON" || base == L"PRN" || base == L"AUX" ||
        base == L"NUL" || base == L"CLOCK$") return false;
    if (base.size() == 4 && (base.substr(0,3) == L"COM" ||
                             base.substr(0,3) == L"LPT") &&
        base[3] >= L'1' && base[3] <= L'9') return false;
    // Windows recognizes COM¹, COM², COM³ and LPT¹ etc. as device names.
    if (base.size() == 4 && (base.substr(0,3) == L"COM" ||
                             base.substr(0,3) == L"LPT") &&
        (base[3] == 0x00b9 || base[3] == 0x00b2 || base[3] == 0x00b3))
        return false;
    return true;
}

std::uint32_t dos_time(const FILETIME& utc) noexcept {
    FILETIME local{};
    WORD date = 0, time = 0;
    if (!FileTimeToLocalFileTime(&utc, &local) ||
        !FileTimeToDosDateTime(&local, &date, &time)) return 0;
    return (std::uint32_t(date) << 16) | time;
}

bool end_of_find(DWORD code) noexcept {
    // WIMGAPI enumeration uses ERROR_NO_MORE_ITEMS (259), not just the
    // Win32 FindFirstFile/FindNextFile ERROR_NO_MORE_FILES (18).
    return code == ERROR_FILE_NOT_FOUND ||
           code == ERROR_PATH_NOT_FOUND ||
           code == ERROR_NO_MORE_FILES ||
           code == ERROR_NO_MORE_ITEMS;
}
// File identity is checked before reopening an idle panel reader. Otherwise
// F5 could atomically replace a WIM while the old panel still has cached
// index paths; a subsequent extract could silently read the wrong version.
struct WimSourceIdentity {
    DWORD volume{}, index_high{}, index_low{};
    std::uint64_t size{};
    LONGLONG change_time{},write_time{};
    bool operator==(const WimSourceIdentity&) const = default;
};
struct NativeReadHandle {
    HANDLE h=INVALID_HANDLE_VALUE;
    ~NativeReadHandle(){if(is_valid(h))CloseHandle(h);}
    NativeReadHandle(const NativeReadHandle&)=delete;
    explicit NativeReadHandle(HANDLE value):h(value){}
};
WimSourceIdentity wim_identity_from_handle(HANDLE raw) {
    BY_HANDLE_FILE_INFORMATION info{};
    FILE_BASIC_INFO basic{};
    if(!GetFileInformationByHandle(raw,&info) ||
       !GetFileInformationByHandleEx(raw,FileBasicInfo,&basic,sizeof(basic)))
        fail_windows("read WIM listing source identity");
    require(!(info.dwFileAttributes&
              (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)),
            "WIM source changed to a directory or reparse point");
    return {info.dwVolumeSerialNumber,info.nFileIndexHigh,info.nFileIndexLow,
        (std::uint64_t(info.nFileSizeHigh)<<32)|
        std::uint64_t(info.nFileSizeLow),basic.ChangeTime.QuadPart,basic.LastWriteTime.QuadPart};
}
WimSourceIdentity snapshot_wim_source(const std::filesystem::path& source) {
    NativeReadHandle guard(CreateFileW(source.c_str(),FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!is_valid(guard.h))fail_windows("inspect WIM listing source identity");
    return wim_identity_from_handle(guard.h);
}
bool process_identity_only() {
    HANDLE token=nullptr;
    if(OpenThreadToken(GetCurrentThread(),TOKEN_QUERY,TRUE,&token)) {
        CloseHandle(token);
        return false;
    }
    return GetLastError()==ERROR_NO_TOKEN;
}
std::wstring current_wim_temp_directory() {
    std::array<wchar_t,MAX_PATH+1> temporary{};
    const DWORD length=GetTempPathW(static_cast<DWORD>(temporary.size()),
                                    temporary.data());
    require(length>0 && length<temporary.size(),
            "Windows temporary directory is unavailable");
    return temporary.data();
}
} // namespace

struct WimArchive::Impl {
    using CreateFileFn = HANDLE (WINAPI*)(PCWSTR,DWORD,DWORD,DWORD,DWORD,PDWORD);
    using CloseFn = BOOL (WINAPI*)(HANDLE);
    using ReferenceFn = BOOL (WINAPI*)(HANDLE,PCWSTR,DWORD);
    using SetTempFn = BOOL (WINAPI*)(HANDLE,PCWSTR);
    using CountFn = DWORD (WINAPI*)(HANDLE);
    using LoadFn = HANDLE (WINAPI*)(HANDLE,DWORD);
    using FirstFn = HANDLE (WINAPI*)(HANDLE,PCWSTR,WimFindData*);
    using NextFn = BOOL (WINAPI*)(HANDLE,WimFindData*);
    using CreateImageFileFn = HANDLE (WINAPI*)(HANDLE,PCWSTR,DWORD,DWORD,DWORD);
    using ReadImageFileFn = BOOL (WINAPI*)(HANDLE,BYTE*,DWORD,DWORD*,OVERLAPPED*);

    HMODULE module = nullptr;
    HANDLE archive = nullptr;
    std::vector<HANDLE> images;
    std::vector<std::filesystem::path> source_parts;
    std::vector<WimSourceIdentity> source_identities;
    CloseFn close = nullptr;
    CreateFileFn create = nullptr;
    SetTempFn set_temp = nullptr;
    ReferenceFn reference = nullptr;
    CountFn count = nullptr;
    LoadFn load = nullptr;
    FirstFn first = nullptr;
    NextFn next = nullptr;
    CreateImageFileFn create_file = nullptr;
    ReadImageFileFn read_file = nullptr;

    Impl() {
        module = LoadLibraryExW(L"wimgapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        require(module != nullptr, "Windows WIMGAPI is unavailable");
        try {
            close = get_api<CloseFn>(module, "WIMCloseHandle");
            create = get_api<CreateFileFn>(module, "WIMCreateFile");
            set_temp = get_api<SetTempFn>(module, "WIMSetTemporaryPath");
            reference = get_api<ReferenceFn>(module, "WIMSetReferenceFile");
            count = get_api<CountFn>(module, "WIMGetImageCount");
            load = get_api<LoadFn>(module, "WIMLoadImage");
            first = get_api<FirstFn>(module, "WIMFindFirstImageFile");
            next = get_api<NextFn>(module, "WIMFindNextImageFile");
            create_file = get_api<CreateImageFileFn>(module, "WIMCreateImageFile");
            read_file = get_api<ReadImageFileFn>(module, "WIMReadImageFile");
        } catch (...) {
            FreeLibrary(module);
            module = nullptr;
            throw;
        }
    }
    void close_idle_handles() noexcept {
        if (!close) return;
        // Image handles first: they hold references to the archive.
        for (auto& image : images) {
            if(is_valid(image))close(image);
            image=nullptr;
        }
        if(is_valid(archive))close(archive);
        archive=nullptr;
    }
    ~Impl() noexcept {
        close_idle_handles();
        if (module) FreeLibrary(module);
    }
    struct CloseHandle {
        Impl* api = nullptr;
        HANDLE value = nullptr;
        CloseHandle(Impl* impl, HANDLE handle) : api(impl), value(handle) {}
        CloseHandle(const CloseHandle&) = delete;
        CloseHandle& operator=(const CloseHandle&) = delete;
        ~CloseHandle() { if (api && is_valid(value)) api->close(value); }
    };
};

WimArchive::WimArchive(const std::filesystem::path& image,
                       std::uint32_t selected_index,
                       ArchiveOpenProgress open_progress,bool use_panel_cache)
    : api_(std::make_unique<Impl>()) {
    using Phase = ArchiveOpenStatus::Phase;
    const auto report=[&](Phase phase,DWORD index,DWORD total) {
        if(open_progress && !open_progress(ArchiveOpenStatus{
            phase,index,total,static_cast<std::uint64_t>(entries_.size())}))
            throw ArchiveOpenCancelled{};
    };
    report(Phase::opening,0,0);
    require(std::filesystem::is_regular_file(image) &&
            !std::filesystem::is_symlink(image),
            "WIM input must be a regular non-symlink file");
    const auto parts = resolve_wim_parts(image);
    api_->source_parts=parts;
    // Cache only ordinary single-part WIM/ESD on a local NTFS volume.
    // Remote/unknown filesystems and SWM sets continue to scan natively.
    // One bounded snapshot per process avoids unbounded resident memory.
    struct Listing {
        std::filesystem::path path;
        WimSourceIdentity identity;
        std::vector<Item> entries;
        std::vector<Location> locations;
        std::string format;
        DWORD count{};
    };
    static std::mutex listing_mutex;
    static std::shared_ptr<const Listing> listing;
    bool cacheable=false;
    if(use_panel_cache && !selected_index && parts.size()==1 &&
       process_identity_only()) {
        wchar_t volume[MAX_PATH]{},fsname[MAX_PATH]{};
        cacheable=GetVolumePathNameW(parts.front().c_str(),volume,MAX_PATH) &&
            GetDriveTypeW(volume)==DRIVE_FIXED &&
            GetVolumeInformationW(volume,nullptr,0,nullptr,nullptr,nullptr,fsname,MAX_PATH) &&
            _wcsicmp(fsname,L"NTFS")==0;
    }
    // Capture identity BEFORE enumeration, not just after it. A listing
    // observed across an external modification must never be published.
    for(const auto& part:parts)api_->source_identities.push_back(snapshot_wim_source(part));
    if(cacheable) {
        std::shared_ptr<const Listing> hit;
        {
            std::lock_guard lock(listing_mutex);
            if(listing && listing->path==parts.front()) {
                if(listing->identity==api_->source_identities.front())hit=listing;
                else listing.reset();
            }
        }
        if(hit) {
            // Cached names are not accessible merely with READ_ATTRIBUTES.
            // Require actual file read access, and exclude concurrent writes
            // and replacement while the cached metadata is copied.
            NativeReadHandle lease(CreateFileW(parts.front().c_str(),GENERIC_READ,
                FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            if(is_valid(lease.h)) {
                require(wim_identity_from_handle(lease.h)==hit->identity,
                        "WIM changed during cached listing; reopen the archive");
                bool copied=false;
                try {
                    entries_=hit->entries;
                    locations_=hit->locations;
                    format_=hit->format;
                    api_->images.resize(hit->count,nullptr);
                    copied=true;
                }catch(const std::bad_alloc&) {
                    entries_.clear();locations_.clear();format_.clear();
                    api_->images.clear();
                }
                if(copied) {
                    report(Phase::complete,hit->count,hit->count);
                    return;
                }
            }
            // Native open retains its normal access/sharing semantics.
        }
    }
    report(Phase::opening,0,0);
    const auto input = parts.front().wstring();
    require(!input.empty(), "invalid WIM archive path");

    DWORD opened = 0;
    api_->archive = api_->create(input.c_str(), GENERIC_READ, OPEN_EXISTING,
                                   0, 0u, &opened);
    if (!is_valid(api_->archive)) fail_windows("cannot open WIM archive");

    // WIMGAPI expands internal image metadata in Windows' temporary directory
    // as part of WIMLoadImage. No WIM is mounted and no helper is executed.
    const auto temporary=current_wim_temp_directory();
    if (!api_->set_temp(api_->archive, temporary.c_str()))
        fail_windows("WIMSetTemporaryPath failed");

    for (std::size_t i = 1; i < parts.size(); ++i) {
        // WIM_REFERENCE_APPEND, register exact validated paths before loading metadata.
        if (!api_->reference(api_->archive, parts[i].c_str(), 0x00010000u))
            fail_windows("WIMSetReferenceFile failed for SWM part");
    }

    const DWORD count = api_->count(api_->archive);
    require(count > 0 && count <= 256,
            "WIM has no image indexes or too many images");
    require(selected_index == 0 || selected_index <= count,
            "selected WIM verification index is not in the archive");
    report(Phase::loading_index,0,count);
    format_ = "WIM / Windows Imaging API / " + std::to_string(count) +
              " image(s) / " + std::to_string(parts.size()) + " part(s) / read-only";
    constexpr std::size_t max_items = 1'000'000;
    constexpr std::uint64_t max_path_bytes = 128u * 1024u * 1024u;
    std::uint64_t path_bytes = 0;

    // Every WIM image index is represented under a separate top-level folder.
    // Iterate rather than recurse: malformed WIMs cannot exhaust the stack.
    for (DWORD index = 1; index <= count; ++index) {
        // Keep the index-to-handle mapping stable while skipping the costly
        // metadata enumeration for indexes untouched by this transaction.
        if (selected_index && selected_index != index) {
            api_->images.push_back(nullptr);
            continue;
        }
        // WIMLoadImage may spend a long time expanding index metadata;
        // its native API has no truthful per-file percentage. The separate
        // opening UI stays indeterminate until this blocking call returns.
        report(Phase::loading_index,index,count);
        HANDLE himage = api_->load(api_->archive, index);
        if (!is_valid(himage)) fail_windows("WIMLoadImage failed");
        api_->images.push_back(himage);
        report(Phase::enumerating,index,count);
        std::string prefix = "image" + std::to_string(index);
        Item top;
        top.path = prefix;
        top.directory = true;
        top.attributes = FILE_ATTRIBUTE_DIRECTORY;
        entries_.push_back(std::move(top));
        locations_.push_back({});
        struct Pending { std::wstring path; std::string relative; unsigned depth; };
        std::vector<Pending> stack;
        stack.push_back({L"", prefix, 0});
        while (!stack.empty()) {
            // Check cancellation even for many empty directories.
            if((entries_.size()&63u)==0u)
                report(Phase::enumerating,index,count);
            auto current = std::move(stack.back());
            stack.pop_back();
            require(current.depth <= 128,
                    "WIM directory depth exceeds safe limit");
            const auto pattern = current.path + L"\\*.*";
            struct BufferedFind {
                WimFindData data{};
                std::array<std::uint32_t,64> boundary{};
                BufferedFind(){boundary.fill(0xa55a5aa5u);}
                void check_boundary() const {
                    for(const auto word:boundary)
                        require(word==0xa55a5aa5u,
                                "WIMGAPI wrote beyond extended WIM_FIND_DATA");
                }
            } result;
            auto& data=result.data;
            HANDLE found = api_->first(himage, pattern.c_str(), &data);
            result.check_boundary();
            if (!is_valid(found)) {
                if (end_of_find(GetLastError())) continue;
                fail_windows("WIMFindFirstImageFile failed");
            }
            Impl::CloseHandle find_guard(api_.get(), found);
            for (;;) {
                const std::wstring name(data.cFileName);
                if (name != L"." && name != L"..") {
                    require(safe_name(name),
                            "WIM contains unsafe Windows filename");
                    const bool directory =
                        (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                    // Do not expose junctions/reparse points as regular files
                    // or follow them into a different path tree.
                    if (!(data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                        const auto relative = current.relative + "/" + utf8(name);
                        const auto source = current.path + L"\\" + name;
                        require(relative.size() <= 2048 && source.size() <= 2048,
                                "WIM archive path exceeds WCX safety bounds");
                        require(entries_.size() < max_items &&
                                path_bytes <= max_path_bytes - relative.size(),
                                "WIM directory listing exceeds safety limits");
                        path_bytes += relative.size();
                        Item item;
                        item.path = relative;
                        item.directory = directory;
                        item.size = directory ? 0 :
                           (std::uint64_t(data.nFileSizeHigh) << 32) |
                            std::uint64_t(data.nFileSizeLow);
                        item.dos_time = dos_time(data.ftLastWriteTime);
                        item.attributes = data.dwFileAttributes;
                        entries_.push_back(std::move(item));
                        locations_.push_back({index, source});
                        // Update counts and honor Cancel during very large
                        // single directories (e.g. install.wim WinSxS).
                        if((entries_.size()&127u)==0u)
                            report(Phase::enumerating,index,count);
                        if (directory)
                            stack.push_back({source, relative, current.depth + 1});
                    }
                }
                const BOOL more=api_->next(found, &data);
                const DWORD error=more ? ERROR_SUCCESS : GetLastError();
                result.check_boundary();
                if (!more) {
                    if (!end_of_find(error))
                        fail_windows("WIMFindNextImageFile failed");
                    break;
                }
            }
        }
        report(Phase::enumerating,index,count);
    }
    report(Phase::complete,count,count);
    for(std::size_t i=0;i<parts.size();++i)
        require(snapshot_wim_source(parts[i])==api_->source_identities[i],
                "WIM changed during metadata enumeration; reopen the archive");
    // Do not retain WIMGAPI handles after OpenArchive/metadata listing.
    // Idle Total Commander panels must not prevent F5 from replacing WIM.
    api_->close_idle_handles();
    // Budget covers vector objects plus the variable UTF-8 and UTF-16
    // strings; WIM entries have no payload or extent allocations here.
    // Cache allocation failure must not fail an otherwise valid open.
    if(cacheable) {
        constexpr std::uint64_t budget=64u*1024u*1024u;
        std::uint64_t bytes=0;
        for(std::size_t i=0;i<entries_.size() && bytes<=budget;++i) {
            bytes+=sizeof(Item)+sizeof(Location)+entries_[i].path.size()+
                locations_[i].image_path.size()*sizeof(wchar_t)+64;
        }
        if(bytes<=budget) {
            try {
                auto snapshot=std::make_shared<Listing>();
                snapshot->path=parts.front();
                snapshot->identity=api_->source_identities.front();
                snapshot->entries=entries_;
                snapshot->locations=locations_;
                snapshot->format=format_;
                snapshot->count=count;
                std::lock_guard lock(listing_mutex);
                listing=std::move(snapshot);
            }catch(const std::bad_alloc&) { /* cache is optional */ }
        }
    }
}

WimArchive::~WimArchive() = default;

void WimArchive::release_handles_for_edit() {
    std::lock_guard<std::mutex> lock(read_mutex_);
    api_->close_idle_handles();
}

bool WimArchive::read(
    std::size_t item_index,
    const std::function<bool(const std::uint8_t*, std::size_t)>& consumer) {
    require(item_index < entries_.size() &&
            !entries_[item_index].directory,
            "invalid WIM file index");
    std::lock_guard<std::mutex> lock(read_mutex_);
    const auto& file = entries_[item_index];
    const auto& location = locations_[item_index];
    require(location.image_index != 0 &&
            location.image_index <= api_->images.size(),
            "invalid WIM image index");

    if (!is_valid(api_->archive)) {
        // F5 may have changed the image while the user kept an old panel
        // open. Never read cached paths from a different source inode.
        require(api_->source_parts.size()==api_->source_identities.size() &&
                !api_->source_parts.empty(),
                "WIM listing source metadata missing");
        for(std::size_t i=0;i<api_->source_parts.size();++i) {
            if(!(snapshot_wim_source(api_->source_parts[i])==
                 api_->source_identities[i]))
                throw std::runtime_error(
                    "WIM changed after panel listing; reopen the archive");
        }
        try {
            DWORD opened=0;
            api_->archive=api_->create(api_->source_parts.front().c_str(),
                GENERIC_READ,OPEN_EXISTING,0,0u,&opened);
            if(!is_valid(api_->archive))
                fail_windows("reopen WIM image for extraction");
            // Resolve temporary storage in the current execution context;
            // never reuse a path from a prior cached user/session.
            const auto temporary=current_wim_temp_directory();
            if(!api_->set_temp(api_->archive,temporary.c_str()))
                fail_windows("set WIM extraction temporary directory");
            for(std::size_t i=1;i<api_->source_parts.size();++i)
                if(!api_->reference(api_->archive,
                    api_->source_parts[i].c_str(),0x00010000u))
                    fail_windows("restore WIM split reference for extraction");
            require(api_->count(api_->archive)==api_->images.size(),
                    "WIM image count changed since panel listing");
            for(std::size_t i=0;i<api_->source_parts.size();++i)
                require(snapshot_wim_source(api_->source_parts[i])==
                        api_->source_identities[i],
                        "WIM changed during extraction open; reopen the archive");
        }catch(...) {
            // A failed set_temp/reference/count must not leave a partially
            // initialized archive which the next extraction would trust.
            api_->close_idle_handles();
            throw;
        }
    }
    // Loading the image only on the first actual read avoids repeated
    // WIMLoadImage for every F5 extraction. The next pack/delete suspends
    // these cached handles again under read_mutex_.
    HANDLE& loaded=api_->images[location.image_index-1u];
    if(!is_valid(loaded)) {
        loaded=api_->load(api_->archive,location.image_index);
        if(!is_valid(loaded))
            fail_windows("reload WIM index for extraction");
    }
    // Empty WIM file resources may have no backing stream.
    if (file.size == 0) return true;
    HANDLE stream = api_->create_file(loaded, location.image_path.c_str(),
                                      GENERIC_READ, OPEN_EXISTING, 0);
    if (!is_valid(stream))
        fail_windows("WIMCreateImageFile failed");
    Impl::CloseHandle file_guard(api_.get(), stream);
    std::vector<std::uint8_t> buffer(1024u * 1024u);
    std::uint64_t offset = 0;
    while (offset < file.size) {
        const DWORD wanted = static_cast<DWORD>(
            std::min<std::uint64_t>(buffer.size(), file.size - offset));
        OVERLAPPED overlapped{};
        overlapped.Offset = static_cast<DWORD>(offset);
        overlapped.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD received = 0;
        if (!api_->read_file(stream, buffer.data(), wanted,
                             &received, &overlapped))
            fail_windows("WIMReadImageFile failed");
        require(received > 0 && received <= wanted,
                "WIM file returned incomplete or invalid data");
        if (!consumer(buffer.data(), received)) return false;
        offset += received;
    }
    return true;
}

} // namespace iso_wcx
#endif // _WIN32

