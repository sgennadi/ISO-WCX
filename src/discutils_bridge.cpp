#include "iso_wcx/discutils_bridge.hpp"
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <mutex>
#include <type_traits>
#include <cstddef>
#include <cstring>
#include <algorithm>
#include <limits>
#ifdef ISO_WCX_DISCUTILS_STAGE
#include "iso_wcx/discutils_wcx_plan.hpp"
#include "iso_wcx/virtual_disk.hpp"
#include "iso_wcx/vhdx_reader.hpp"
#include <memory>
#include <stdexcept>
#include <random>
#endif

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
    DU_BIND(partition_geometry,du_partition_geometry_fn,"du_partition_geometry");
    DU_BIND(mount,du_fs_mount_fn,"du_fs_mount");
    DU_BIND(unmount,du_fs_unmount_fn,"du_fs_unmount");
    DU_BIND(list,du_fs_list_fn,"du_fs_list");
    DU_BIND(size,du_fs_file_size_fn,"du_fs_file_size");
    DU_BIND(file_read,du_fs_file_read_fn,"du_fs_file_read");
    DU_BIND(edit_copy,du_edit_copy_fn,"du_edit_copy");
    DU_BIND(edit_file,du_edit_copy_file_fn,"du_edit_copy_file");
    DU_BIND(edit_batch,du_edit_batch_fn,"du_edit_batch");
    DU_BIND(edit_batch_checked,du_edit_batch_checked_fn,"du_edit_batch_checked");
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
    du_batch_progress_fn callback,intptr_t context,uint32_t& failed_index,const PartitionProof* proof) {
    failed_index=UINT32_MAX;
    const auto src=source.wstring(),dst=destination.wstring();
    if(!api.edit_batch || !source.is_absolute() || !destination.is_absolute() ||
        !valid_path(src) || !valid_path(dst) || operations.empty() || operations.size()>1024)
        return DU_INVALID;
    if(proof && (!api.edit_batch_checked || proof->ranges.empty() || proof->ranges.size()>4096 ||
        partition>=proof->ranges.size())) return DU_INVALID;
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
    if(proof) return api.edit_batch_checked(u16(src),units(src),u16(dst),units(dst),
        proof->capacity,proof->sector,proof->ranges.data(),static_cast<uint32_t>(proof->ranges.size()),
        partition,filesystem,batch.data(),static_cast<uint32_t>(batch.size()),callback,context,&failed_index);
    return api.edit_batch(u16(src),units(src),u16(dst),units(dst),partition,filesystem,
        batch.data(),static_cast<uint32_t>(batch.size()),callback,context,&failed_index);
}
namespace {
class FileGuard {
public:
    HANDLE handle=INVALID_HANDLE_VALUE;
    FileGuard(const fs::path& path,DWORD access) noexcept {
        handle=CreateFileW(path.c_str(),access,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    }
    ~FileGuard(){ if(handle!=INVALID_HANDLE_VALUE) CloseHandle(handle); }
    FileGuard(const FileGuard&)=delete;
    FileGuard& operator=(const FileGuard&)=delete;
#ifdef ISO_WCX_DISCUTILS_STAGE
    std::unique_ptr<VhdxReader> reader() {
        LARGE_INTEGER size{};
        if(!GetFileSizeEx(handle,&size)||size.QuadPart<0)
            throw std::runtime_error("cannot size guarded VHDX");
        // Use the already-locked handle. Reopening by pathname may conflict
        // with DELETE access and cannot prove identity of the verified file.
        return std::make_unique<VhdxReader>(static_cast<std::uint64_t>(size.QuadPart),
            [this](std::uint64_t offset,std::size_t count) {
                if(offset>INT64_MAX||count>4u*1024u*1024u)
                    throw std::runtime_error("guarded read out of bounds");
                LARGE_INTEGER pos{};
                pos.QuadPart=static_cast<LONGLONG>(offset);
                std::vector<std::uint8_t> bytes(count);
                DWORD read=0;
                if(!SetFilePointerEx(handle,pos,nullptr,FILE_BEGIN)||
                   !ReadFile(handle,bytes.data(),static_cast<DWORD>(count),&read,nullptr)||
                   read!=count) throw std::runtime_error("guarded VHDX read failed");
                return bytes;
            });
    }
#endif
    bool ordinary_payload() const noexcept {
        if(handle==INVALID_HANDLE_VALUE || GetFileType(handle)!=FILE_TYPE_DISK) return false;
        BY_HANDLE_FILE_INFORMATION info{};
        return GetFileInformationByHandle(handle,&info) &&
            !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE));
    }
    bool plain() const noexcept {
        if(handle==INVALID_HANDLE_VALUE) return false;
        BY_HANDLE_FILE_INFORMATION info{};
        if(!GetFileInformationByHandle(handle,&info) || info.nNumberOfLinks!=1) return false;
        constexpr DWORD allowed=FILE_ATTRIBUTE_NORMAL|FILE_ATTRIBUTE_ARCHIVE|FILE_ATTRIBUTE_SPARSE_FILE;
        if(info.dwFileAttributes & ~allowed) return false;
        alignas(FILE_STREAM_INFO) BYTE streams[4096]{};
        if(!GetFileInformationByHandleEx(handle,FileStreamInfo,streams,sizeof(streams))) return false;
        auto p=reinterpret_cast<const FILE_STREAM_INFO*>(streams);
        constexpr wchar_t default_stream[]=L"::$DATA";
        return p->NextEntryOffset==0 &&
            p->StreamNameLength==sizeof(default_stream)-sizeof(wchar_t) &&
            std::memcmp(p->StreamName,default_stream,p->StreamNameLength)==0;
    }
};
bool same_name(const fs::path& a,const fs::path& b) {
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}
bool simple_vhdx(const fs::path& path) {
    auto root=path.root_name().native();
    const auto& name=path.native();
    return path.is_absolute() && root.size()==2 && root[1]==L':' &&
        valid_path(name) && name.find(L':',2)==std::wstring::npos &&
        path==path.lexically_normal() && same_name(path.extension(),L".vhdx") &&
        GetDriveTypeW(path.root_path().c_str())==DRIVE_FIXED;
}
bool absent(const fs::path& path) noexcept {
    return GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES &&
        GetLastError()==ERROR_FILE_NOT_FOUND;
}
bool copy_dacl(HANDLE original,HANDLE stage) noexcept {
    PSECURITY_DESCRIPTOR sd=nullptr;
    PACL dacl=nullptr;
    if(GetSecurityInfo(original,SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,
           nullptr,nullptr,&dacl,nullptr,&sd)!=ERROR_SUCCESS) return false;
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision=0;
    BOOL present=FALSE, defaulted=FALSE;
    PACL checked=nullptr;
    bool ok=GetSecurityDescriptorControl(sd,&control,&revision) &&
        GetSecurityDescriptorDacl(sd,&present,&checked,&defaulted) && present;
    if(ok) {
        const SECURITY_INFORMATION flags=DACL_SECURITY_INFORMATION |
            ((control&SE_DACL_PROTECTED)?PROTECTED_DACL_SECURITY_INFORMATION:UNPROTECTED_DACL_SECURITY_INFORMATION);
        ok=SetSecurityInfo(stage,SE_FILE_OBJECT,flags,nullptr,nullptr,dacl,nullptr)==ERROR_SUCCESS;
    }
    LocalFree(sd);
    return ok;
}
struct Rename {
    std::vector<BYTE> bytes;
    explicit Rename(const fs::path& destination) {
        auto name=destination.native();
        const auto count=name.size()*sizeof(wchar_t);
        bytes.resize(offsetof(FILE_RENAME_INFO,FileName)+count+sizeof(wchar_t));
        auto p=reinterpret_cast<FILE_RENAME_INFO*>(bytes.data());
        p->ReplaceIfExists=FALSE;
        p->RootDirectory=nullptr;
        p->FileNameLength=static_cast<DWORD>(count);
        std::memcpy(p->FileName,name.data(),count);
    }
    bool apply(HANDLE file) noexcept {
        return SetFileInformationByHandle(file,FileRenameInfo,bytes.data(),
            static_cast<DWORD>(bytes.size()))!=FALSE;
    }
};
}
#ifdef ISO_WCX_DISCUTILS_STAGE
namespace {
StageResult stage_locked(const Api& api,const fs::path& source,
    const fs::path& destination,const std::vector<ArchiveChange>& changes,
    du_batch_progress_fn callback,intptr_t context,FileGuard& original,
    DWORD stage_access,std::unique_ptr<FileGuard>& staged,bool infer_delete_type=false) {
    StageResult result;
    try {
        if(!simple_vhdx(source)||!simple_vhdx(destination)||
           !same_name(source.parent_path(),destination.parent_path())||
           same_name(source,destination)||!absent(destination)||
           changes.empty()||changes.size()>1024||!api.edit_batch_checked) {
            result.status=DU_INVALID; return result;
        }
        if(!original.plain()) return result;
        std::vector<std::unique_ptr<FileGuard>> payload_locks;
        // Freeze each payload's size and contents across both readers. The
        // DLL independently opens all payloads read-only before its clone.
        auto frozen=changes;
        for(auto& change:frozen) {
            if(change.remove||change.directory) continue;
            if(change.source.empty()) { result.status=DU_INVALID; return result; }
            const auto payload=fs::absolute(change.source);
            const auto name=payload.native();
            if(!valid_path(name)||name.find(L':',2)!=std::wstring::npos) {
                result.status=DU_INVALID; return result;
            }
            auto lock=std::make_unique<FileGuard>(payload,GENERIC_READ);
            if(!lock->ordinary_payload()) return result;
            payload_locks.push_back(std::move(lock));
            change.source=payload;
        }
        VirtualDiskReader source_disk(original.reader());
        const auto plan=plan_vhdx_wcx_edit(source_disk,frozen,infer_delete_type);
        PartitionProof proof;
        proof.capacity=plan.capacity; proof.sector=plan.sector;
        for(const auto& range:plan.ranges) proof.ranges.push_back({range.offset,range.length});
        std::vector<Operation> operations;
        for(const auto& op:plan.operations) {
            if(op.guest_path.empty() ||
               op.guest_path.size()>static_cast<std::size_t>((std::numeric_limits<int>::max)()))
                throw EditUnsupported("invalid UTF-8 guest path");
            const auto input_length=static_cast<int>(op.guest_path.size());
            const auto wide_length=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,
                op.guest_path.data(),input_length,nullptr,0);
            if(wide_length<=0 || wide_length>32767)
                throw EditUnsupported("invalid UTF-8 guest path");
            std::wstring path(static_cast<std::size_t>(wide_length),L'\0');
            if(MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,
                   op.guest_path.data(),input_length,path.data(),wide_length)!=wide_length)
                throw EditUnsupported("invalid UTF-8 guest path");
            std::replace(path.begin(),path.end(),L'/',L'\\');
            if(!valid_path(path)) throw EditUnsupported("invalid UTF-8 guest path");
            operations.push_back({op.code,std::move(path),op.payload});
        }
        result.status=edit_batch(api,source,destination,plan.partition,plan.filesystem,
            operations,callback,context,result.failed_index,&proof);
        if(result.status!=DU_OK) return result;
        result.staged_retained=true;
        result.status=DU_IO;
        staged=std::make_unique<FileGuard>(destination,stage_access);
        if(!staged->plain()) return result;
        VirtualDiskReader stage_disk(staged->reader());
        if(!verify_vhdx_wcx_stage(source_disk,stage_disk,plan,
            [&](std::uint64_t done,std::uint64_t total) {
                return !callback || callback(3,UINT32_MAX,static_cast<uint32_t>(operations.size()),
                    done,total,context)==0;
            })) return result;
        result.verified=true;
        result.status=DU_OK;
        return result;
    } catch(const EditCancelled&) {
        // Cancellation during independent verification leaves the original
        // untouched and preserves the unpublished stage for recovery.
        result.status=DU_CANCELLED;
        return result;
    } catch(const EditUnsupported&) {
        // Never delete or replace either name on exception.
        result.status=result.staged_retained?DU_IO:DU_UNSUPPORTED;
        return result;
    } catch(const std::exception&) { result.status=DU_IO; return result; }
}

bool replacement_paths(const fs::path& source,const fs::path& stage,const fs::path& backup) {
    return simple_vhdx(source)&&simple_vhdx(stage)&&simple_vhdx(backup)&&
        same_name(source.parent_path(),stage.parent_path())&&
        same_name(source.parent_path(),backup.parent_path())&&
        !same_name(source,stage)&&!same_name(source,backup)&&!same_name(stage,backup)&&
        absent(stage)&&absent(backup);
}
}
StageResult stage_wcx_batch(const Api& api,const fs::path& source,
    const fs::path& destination,const std::vector<ArchiveChange>& changes,
    du_batch_progress_fn callback,intptr_t context) {
    StageResult result;
    try {
        if(!simple_vhdx(source)||!simple_vhdx(destination)) {
            result.status=DU_INVALID; return result;
        }
        FileGuard original(source,GENERIC_READ);
        std::unique_ptr<FileGuard> staged;
        return stage_locked(api,source,destination,changes,callback,context,
            original,GENERIC_READ,staged);
    } catch(const std::exception&) { return result; }
}
ReplaceResult replace_wcx_batch(const Api& api,const fs::path& source,
    const fs::path& stage,const fs::path& backup,const std::vector<ArchiveChange>& changes,
    du_batch_progress_fn callback,intptr_t context,bool infer_delete_type) {
    ReplaceResult result;
    try {
        if(!replacement_paths(source,stage,backup)) {
            result.status=DU_INVALID; return result;
        }
        FileGuard original(source,GENERIC_READ|DELETE);
        if(!original.plain()) return result;
        Rename to_backup(backup),to_source(source);
        std::unique_ptr<FileGuard> staged;
        const auto prepared=stage_locked(api,source,stage,changes,callback,context,
            original,GENERIC_READ|DELETE|WRITE_DAC,staged,infer_delete_type);
        result.status=prepared.status;
        result.failed_index=prepared.failed_index;
        result.staged_retained=prepared.staged_retained;
        if(prepared.status!=DU_OK||!prepared.verified) return result;
        result.status=DU_IO;
        if(!staged||!copy_dacl(original.handle,staged->handle)) return result;
        // Both identities remain locked; never overwrite a competing name.
        // No allocating/throwing operations after the first rename.
        if(!to_backup.apply(original.handle)) return result;
        result.backup_retained=true;
        if(!to_source.apply(staged->handle)) {
            if(to_source.apply(original.handle)) result.backup_retained=false;
            return result;
        }
        result.staged_retained=false;
        result.published=true;
        result.status=DU_OK;
        return result;
    } catch(const std::exception&) { result.status=DU_IO; return result; }
}

namespace {
int32_t __cdecl wcx_progress(uint32_t,uint32_t,uint32_t,uint64_t,uint64_t,intptr_t context) noexcept {
    try {
        const auto& progress=*reinterpret_cast<const EditProgress*>(context);
        return progress && !progress()?1:0;
    } catch(...) { return 1; }
}
std::wstring unique_suffix() {
    std::random_device random;
    constexpr wchar_t hex[]=L"0123456789abcdef";
    std::wstring result;
    result.reserve(32);
    for(unsigned i=0;i<4;++i) {
        auto value=static_cast<std::uint32_t>(random());
        for(unsigned j=0;j<8;++j) {
            result.push_back(hex[value&15u]);
            value>>=4;
        }
    }
    return result;
}
}
void edit_vhdx_wcx_dispatch(const fs::path& installation_dir,const fs::path& image,
    const std::vector<ArchiveChange>& changes,const EditProgress& progress) {
    if(changes.empty()) return;
    if(progress&&!progress()) throw EditCancelled();
    const auto api=load(installation_dir);
    if(!api) throw EditUnsupported("experimental DiscUtils DLL missing or ABI mismatch");
    const auto source=fs::absolute(image).lexically_normal();
    if(!simple_vhdx(source)) throw EditUnsupported("experimental DiscUtils requires local VHDX");
    const auto stem=source.filename().wstring()+L".iso-wcx-"+unique_suffix();
    const auto stage=source.parent_path()/(stem+L".stage.vhdx");
    const auto backup=source.parent_path()/(stem+L".backup.vhdx");
    // TC DeleteList omits directory types. Infer from the independently
    // validated guest tree while the original is locked; never infer by
    // filename suffix or accept a recursive nonempty-directory removal.
    const auto result=replace_wcx_batch(*api,source,stage,backup,changes,
        wcx_progress,reinterpret_cast<intptr_t>(&progress),true);
    if(result.status==DU_OK&&result.published&&result.backup_retained) return;
    if(result.backup_retained)
        throw std::runtime_error("DiscUtils publication failed; original backup retained alongside image");
    if(result.status==DU_CANCELLED&&result.staged_retained)
        throw std::runtime_error("DiscUtils verification cancelled; unpublished stage retained alongside image");
    if(result.staged_retained)
        throw std::runtime_error("DiscUtils publication/verification failed; stage retained alongside image");
    if(result.status==DU_CANCELLED) throw EditCancelled();
    if(result.status==DU_UNSUPPORTED||result.status==DU_INVALID)
        throw EditUnsupported("DiscUtils rejected VHDX edit preflight or operation");
    throw std::runtime_error("DiscUtils edit failed; source may be open or unsupported");
}
#endif
ReplaceResult replace_batch(const Api& api,const fs::path& source,const fs::path& stage,
    const fs::path& backup,uint32_t partition,uint32_t filesystem,
    const std::vector<Operation>& operations,du_batch_progress_fn callback,intptr_t context,const PartitionProof* proof) {
    ReplaceResult result;
    if(!simple_vhdx(source)||!simple_vhdx(stage)||!simple_vhdx(backup)||
        !same_name(source.parent_path(),stage.parent_path())||
        !same_name(source.parent_path(),backup.parent_path())||
        same_name(source,stage)||same_name(source,backup)||same_name(stage,backup)||
        !absent(stage)||!absent(backup)) { result.status=DU_INVALID; return result; }
    FileGuard original(source,GENERIC_READ|DELETE);
    if(!original.plain()) return result;
    // Allocate both rename requests before staging. No throwing operations
    // after the original name has moved.
    Rename to_backup(backup),to_source(source);
    result.status=edit_batch(api,source,stage,partition,filesystem,operations,callback,context,result.failed_index,proof);
    if(result.status!=DU_OK) return result;
    result.staged_retained=true;
    result.status=DU_IO;
    FileGuard edited(stage,GENERIC_READ|DELETE|WRITE_DAC);
    if(!edited.plain()||!copy_dacl(original.handle,edited.handle)) return result;
    if(!to_backup.apply(original.handle)) return result;
    result.backup_retained=true;
    if(!to_source.apply(edited.handle)) {
        if(to_source.apply(original.handle)) result.backup_retained=false;
        return result;
    }
    result.staged_retained=false;
    result.published=true;
    result.status=DU_OK;
    return result;
}

}
#endif
