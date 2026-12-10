#include "iso_wcx/update_member_windows.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
#include <atomic>
#include <stdexcept>
#include <string>
#include <utility>

namespace iso_wcx::update {
namespace {
namespace fs=std::filesystem;
constexpr std::size_t max_size=64u*1024u*1024u;
constexpr std::array<std::wstring_view,15> allowed={
    L"ISO-WCX.wcx",L"ISO-WCX.wcx64",L"ISO-WCX-libwim-x86.dll",
    L"ISO-WCX-libwim-x64.dll",L"pluginst.inf",L"LICENSE",L"PREVIEW.md",
    L"INSTALL_EN.txt",L"INSTALL_RU.txt",L"RELEASE_NOTES.md",L"CHANGELOG.md",
    L"THIRD_PARTY_NOTICES.txt",L"WIMLIB-NOTICES.txt",L"WIMLIB-REBUILD.md",
    L"wimlib-1.14.5.tar.gz"};
void need(bool v,const char* s) {
    if(!v)throw std::runtime_error(s);
}
[[noreturn]] void fail(const char* s,DWORD code=GetLastError()) {
    throw std::runtime_error(std::string(s)+" (Win32 "+std::to_string(code)+")");
}
class Handle {
    HANDLE h_=INVALID_HANDLE_VALUE;
public:
    explicit Handle(HANDLE h=INVALID_HANDLE_VALUE):h_(h){}
    ~Handle(){reset();}
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    HANDLE get()const{return h_;}
    bool valid()const{return h_!=INVALID_HANDLE_VALUE;}
    void reset(HANDLE h=INVALID_HANDLE_VALUE) {
        if(valid())CloseHandle(h_);
        h_=h;
    }
};
void validate_name(std::wstring_view name) {
    for(auto item:allowed)if(item==name)return;
    throw std::runtime_error("not an allowlisted update member");
}
fs::path checked_root(const fs::path& input) {
    need(input.is_absolute() && input==input.lexically_normal(),
         "update directory must be absolute and normalized");
    const auto drive=input.root_name().wstring();
    need(drive.size()==2 && drive[1]==L':' &&
         ((drive[0]>=L'A' && drive[0]<=L'Z') ||
          (drive[0]>=L'a' && drive[0]<=L'z')),
         "only local drive paths are supported");
    for(auto p=input;;p=p.parent_path()) {
        const DWORD attr=GetFileAttributesW(p.c_str());
        if(attr==INVALID_FILE_ATTRIBUTES)fail("cannot inspect update directory");
        need((attr&FILE_ATTRIBUTE_DIRECTORY)!=0 &&
             (attr&FILE_ATTRIBUTE_REPARSE_POINT)==0,
             "update directory or ancestor is a reparse point or not a directory");
        if(p==p.root_path())break;
        const auto component=p.filename().wstring();
        need(!component.empty() && component.find(L':')==component.npos &&
             component.back()!=L'.' && component.back()!=L' ',
             "ambiguous update directory component");
    }
    const auto root=input.root_path();
    need(GetDriveTypeW(root.c_str())==DRIVE_FIXED,
         "update directory must be on a fixed local volume");
    wchar_t volume[32768]{},format[32]{};
    if(!GetVolumePathNameW(input.c_str(),volume,32768) ||
       !GetVolumeInformationW(volume,nullptr,0,nullptr,nullptr,nullptr,format,32))
        fail("cannot inspect update filesystem");
    need(std::wstring_view(format)==L"NTFS","update filesystem must be NTFS");
    return input;
}
void open_directory(Handle& guard,const fs::path& root) {
    guard.reset(CreateFileW(root.c_str(),FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!guard.valid())fail("cannot pin update directory");
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(guard.get(),&info))fail("directory identity");
    need((info.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0 &&
         (info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT)==0,
         "unsafe pinned update directory");
}
MemberBytes read_member(Handle& file,const fs::path& path,bool mutate) {
    file.reset(CreateFileW(path.c_str(),GENERIC_READ|(mutate?DELETE:0),
        FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!file.valid()) {
        const auto code=GetLastError();
        if(code==ERROR_FILE_NOT_FOUND)return std::nullopt;
        fail("cannot open update member; file may be in use",code);
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(file.get(),&info))fail("member identity");
    need(GetFileType(file.get())==FILE_TYPE_DISK &&
         !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
         info.nNumberOfLinks==1,"unsafe update member type or hard link");
    const auto size=(static_cast<std::uint64_t>(info.nFileSizeHigh)<<32)|info.nFileSizeLow;
    need(size<=max_size,"update member exceeds size limit");
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    DWORD got=0;
    if(!bytes.empty() && (!ReadFile(file.get(),bytes.data(),
        static_cast<DWORD>(bytes.size()),&got,nullptr) || got!=bytes.size()))
        fail("cannot read complete update member");
    return bytes;
}
void readback(const fs::path& path,const MemberBytes& desired) {
    Handle file;
    need(read_member(file,path,false)==desired,"update readback mismatch");
}
}

MemberBytes read_offline_member(const fs::path& directory,std::wstring_view name) {
    validate_name(name);
    const auto root=checked_root(directory);
    Handle guard,file;
    open_directory(guard,root);
    return read_member(file,root/fs::path(name),false);
}

void change_offline_member(const fs::path& directory,std::wstring_view name,
                           const MemberBytes& expected,const MemberBytes& desired) {
    validate_name(name);
    need((!expected || expected->size()<=max_size) &&
         (!desired || desired->size()<=max_size),"oversized update input");
    const auto root=checked_root(directory);
    const auto target=root/fs::path(name);
    Handle guard,current;
    open_directory(guard,root);
    need(read_member(current,target,true)==expected,"original member mismatch");
    if(expected==desired)return;
    if(!desired) {
        need(current.valid(),"member missing before deletion");
        FILE_DISPOSITION_INFO remove{};
        remove.DeleteFile=TRUE;
        if(!SetFileInformationByHandle(current.get(),FileDispositionInfo,
                                       &remove,sizeof(remove)))fail("cannot remove newly installed member");
        current.reset();
        readback(target,desired);
        return;
    }

    // A unique sibling stage on the same volume; never overwrite an old
    // recovery file or a stage created by a different transaction.
    static std::atomic<unsigned> serial{0};
    fs::path stage;
    Handle output;
    for(unsigned i=0;i<32;++i) {
        stage=root/(L".iso-wcx-upd-"+std::to_wstring(GetCurrentProcessId())+
            L"-"+std::to_wstring(GetTickCount64())+L"-"+std::to_wstring(serial++)+L".tmp");
        output.reset(CreateFileW(stage.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL,nullptr));
        if(output.valid())break;
        const DWORD err=GetLastError();
        if(err!=ERROR_FILE_EXISTS && err!=ERROR_ALREADY_EXISTS)fail("cannot create sibling stage",err);
    }
    need(output.valid(),"cannot reserve sibling stage");
    try {
        DWORD written=0;
        if((!desired->empty() && (!WriteFile(output.get(),desired->data(),
             static_cast<DWORD>(desired->size()),&written,nullptr) || written!=desired->size())) ||
             !FlushFileBuffers(output.get()))fail("cannot write and flush member stage");
        output.reset();
        readback(stage,desired);
        // Release the deny-delete read handle immediately before rename.
        // This is not a compare-and-swap against hostile path writers:
        // the caller's trusted offline/exclusive-directory contract is
        // mandatory. Never use this primitive in a live/shared TC folder.
        current.reset();
        if(expected) {
            if(!ReplaceFileW(target.c_str(),stage.c_str(),nullptr,0,nullptr,nullptr))
                fail("cannot replace existing update member");
        } else {
            if(!MoveFileExW(stage.c_str(),target.c_str(),MOVEFILE_WRITE_THROUGH))
                fail("cannot install absent update member");
        }
        readback(target,desired);
    } catch(...) {
        output.reset();
        // Retain a failed stage for inspection; old/new verified backups
        // are the caller's responsibility. No blind retry or forced unlock.
        throw;
    }
}
}
#endif
