#include "iso_wcx/discutils_bridge.hpp"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mutex>
#include <type_traits>

namespace iso_wcx::discutils {
namespace fs=std::filesystem;
namespace {
template<class T> T resolve(HMODULE module,const char* name) noexcept {
    static_assert(std::is_pointer_v<T>);
    return reinterpret_cast<T>(GetProcAddress(module,name));
}
std::mutex loader_mutex;
std::optional<Api> loaded;
bool native_module_loaded=false;
fs::path loaded_path;
bool valid_path(const std::wstring& text) noexcept {
    return !text.empty() && text.size()<=32767 &&
        text.find(L'\0')==std::wstring::npos;
}
const uint16_t* u16(const std::wstring& text) noexcept {
    static_assert(sizeof(wchar_t)==sizeof(uint16_t));
    return reinterpret_cast<const uint16_t*>(text.data());
}
uint32_t units(const std::wstring& text) noexcept {
    return static_cast<uint32_t>(text.size());
}
}

std::optional<Api> load(const fs::path& directory) {
    if(!directory.is_absolute()) return std::nullopt;
    std::error_code error;
    const auto path=fs::canonical(directory/L"DiscUtilsNative.dll",error);
    if(error || !fs::is_regular_file(path,error) || error) return std::nullopt;
    std::lock_guard<std::mutex> lock(loader_mutex);
    if(loaded) {
        // Do not attempt a live upgrade or a second copy of Native AOT.
        return path==loaded_path ? loaded : std::nullopt;
    }
    if(native_module_loaded) return std::nullopt;
    // No implicit search of current directory/PATH. Dependencies are limited
    // to the trusted DLL directory and System32.
    HMODULE module=LoadLibraryExW(path.c_str(),nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!module) return std::nullopt;
    native_module_loaded=true;
    // Never unload a Native AOT module, even when export/ABI validation fails.
    // If pinning fails, retain the LoadLibrary reference but refuse the module.
    HMODULE pinned=nullptr;
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN|GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(module),&pinned) || pinned!=module) return std::nullopt;
    Api api{};
#define DU_BIND(member,type,name) api.member=resolve<type>(module,name); if(!api.member) return std::nullopt
    DU_BIND(version,du_abi_version_fn,"du_abi_version");
    DU_BIND(open,du_open_read_fn,"du_open_read");
    DU_BIND(geometry,du_geometry_fn,"du_geometry");
    DU_BIND(read,du_read_fn,"du_read");
    DU_BIND(close,du_close_fn,"du_close");
    DU_BIND(count,du_partition_count_fn,"du_partition_count");
    DU_BIND(mount,du_fs_mount_fn,"du_fs_mount");
    DU_BIND(unmount,du_fs_unmount_fn,"du_fs_unmount");
    DU_BIND(list,du_fs_list_fn,"du_fs_list");
    DU_BIND(size,du_fs_file_size_fn,"du_fs_file_size");
    DU_BIND(file_read,du_fs_file_read_fn,"du_fs_file_read");
    DU_BIND(edit_copy,du_edit_copy_fn,"du_edit_copy");
    DU_BIND(edit_file,du_edit_copy_file_fn,"du_edit_copy_file");
    DU_BIND(edit_batch,du_edit_batch_fn,"du_edit_batch");
#undef DU_BIND
    if(api.version()!=required_abi) return std::nullopt;
    loaded_path=path;
    loaded=api;
    return loaded;
}

int32_t Session::open(const fs::path& path) {
    if(id_) return DU_BUSY;
    const auto text=path.wstring();
    if(!api_.open || !api_.close || !path.is_absolute() || !valid_path(text)) return DU_INVALID;
    uint64_t handle=0;
    const auto status=api_.open(u16(text),units(text),&handle);
    if(status==DU_OK && handle) { id_=handle; return DU_OK; }
    if(handle) (void)api_.close(handle);
    return status==DU_OK ? DU_IO : status;
}
int32_t Session::close() noexcept {
    if(!id_) return DU_OK;
    const auto handle=id_;
    id_=0;
    return api_.close(handle);
}

int32_t edit_batch(const Api& api,const fs::path& source,const fs::path& destination,
    uint32_t partition,uint32_t filesystem,const std::vector<Operation>& operations,
    du_batch_progress_fn callback,intptr_t context,uint32_t& failed_index) {
    failed_index=UINT32_MAX;
    const auto src=source.wstring(),dst=destination.wstring();
    if(!api.edit_batch || !source.is_absolute() || !destination.is_absolute() ||
        !valid_path(src) || !valid_path(dst) || operations.empty() || operations.size()>1024)
        return DU_INVALID;
    std::vector<std::wstring> payloads(operations.size());
    std::vector<du_batch_operation> batch(operations.size());
    for(size_t i=0;i<operations.size();++i) {
        const auto& op=operations[i];
        if(op.code<1 || op.code>4 || !valid_path(op.guest_path) ||
            (op.code==1 ? !op.payload.is_absolute() : !op.payload.empty())) {
            failed_index=static_cast<uint32_t>(i); return DU_INVALID;
        }
        auto& payload=payloads[i];
        if(op.code==1) {
            payload=op.payload.wstring();
            if(!valid_path(payload)) { failed_index=static_cast<uint32_t>(i); return DU_INVALID; }
        }
        batch[i]={op.code,units(op.guest_path),units(payload),0,u16(op.guest_path),
            payload.empty()?nullptr:u16(payload)};
    }
    return api.edit_batch(u16(src),units(src),u16(dst),units(dst),partition,filesystem,
        batch.data(),static_cast<uint32_t>(batch.size()),callback,context,&failed_index);
}
}
#endif
