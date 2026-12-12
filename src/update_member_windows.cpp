#include "iso_wcx/update_member_windows.hpp"
#ifdef _WIN32
#if defined(_MSC_VER) && !defined(_CPPUNWIND)
#error ISO-WCX offline transactions require C++ stack unwinding (/EHsc)
#endif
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
MemberBytes read_member(Handle& file,const fs::path& path,bool mutate,
                        std::size_t limit=max_size) {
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
    need(size<=limit,"update member exceeds size limit");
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
// FileDispositionInfo may leave the name delete-pending until a compatible
// pre-existing reader closes its handle. Never report success for an
// inaccessible file: only ERROR_FILE_NOT_FOUND proves the name is absent.
// This is a bounded read-only wait after a successful disposition, not a
// retry of a destructive operation or an override of sharing/ACL checks.
void verify_removed(const fs::path& path) {
    constexpr unsigned attempts=41;
    for(unsigned i=0;i<attempts;++i) {
        Handle probe(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
            OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if(probe.valid())throw std::runtime_error("removed update member is still present");
        const DWORD code=GetLastError();
        if(code==ERROR_FILE_NOT_FOUND)return;
        if((code!=ERROR_ACCESS_DENIED && code!=ERROR_SHARING_VIOLATION &&
            code!=ERROR_DELETE_PENDING) || i+1==attempts)
            fail("cannot verify removal of newly installed member",code);
        Sleep(50);
    }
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
        verify_removed(target);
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
struct WindowsInstallationLock::Impl {
    std::vector<std::unique_ptr<Handle>> pins;
    Handle lock;
    std::string directory_identity;
    explicit Impl(const fs::path& install) {
        const auto root=checked_root(install);
        std::vector<fs::path> chain;
        for(auto p=root;;p=p.parent_path()) {
            chain.push_back(p);
            if(p==p.root_path())break;
        }
        // Open top-down, retaining every handle; deny rename/delete
        // of pinned directories. Revalidate each opened object.
        for(auto it=chain.rbegin();it!=chain.rend();++it) {
            auto guard=std::make_unique<Handle>();
            open_directory(*guard,*it);
            pins.push_back(std::move(guard));
        }
        (void)checked_root(root);
        FILE_ID_INFO identity{};
        if(!GetFileInformationByHandleEx(pins.back()->get(),FileIdInfo,
                                          &identity,sizeof(identity)))
            fail("cannot read pinned NTFS installation identity");
        directory_identity=std::to_string(identity.VolumeSerialNumber)+":";
        constexpr char digits[]="0123456789abcdef";
        for(unsigned char byte:identity.FileId.Identifier) {
            directory_identity+=digits[byte>>4];
            directory_identity+=digits[byte&15];
        }
        lock.reset(CreateFileW((root/L".iso-wcx-update.lock").c_str(),
            GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_ALWAYS,
            FILE_ATTRIBUTE_HIDDEN|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if(!lock.valid())fail("cannot acquire exclusive installation lock");
        BY_HANDLE_FILE_INFORMATION info{};
        if(!GetFileInformationByHandle(lock.get(),&info))
            fail("cannot inspect installation lock");
        need(GetFileType(lock.get())==FILE_TYPE_DISK &&
             !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
             info.nNumberOfLinks==1 && !info.nFileSizeHigh && !info.nFileSizeLow,
             "unsafe installation lock file");
    }
};
WindowsInstallationLock::WindowsInstallationLock(const fs::path& install):
    impl_(std::make_unique<Impl>(install)){}
WindowsInstallationLock::~WindowsInstallationLock()=default;
std::string WindowsInstallationLock::identity() const{return impl_->directory_identity;}

struct WindowsUpdateJournal::Impl {
    fs::path root;
    Handle guard,lock;
    static constexpr std::wstring_view marker=L"phase.v1";
    static constexpr std::wstring_view binding_name=L"binding.v1";
    MemberBytes expected_binding;
    explicit Impl(const fs::path& workspace,Open mode,std::string_view binding):
        root(checked_root(workspace)) {
        need(binding.size()<=4096,"oversized transaction binding");
        if(!binding.empty())
            expected_binding=std::vector<std::uint8_t>(binding.begin(),binding.end());
        open_directory(guard,root);
        const auto file=root/L"phase.lock";
        lock.reset(CreateFileW(file.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,
            mode==Open::create?CREATE_NEW:OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        if(!lock.valid())fail("cannot acquire exclusive phase journal lock");
        BY_HANDLE_FILE_INFORMATION info{};
        if(!GetFileInformationByHandle(lock.get(),&info))fail("phase lock identity");
        need(GetFileType(lock.get())==FILE_TYPE_DISK &&
             !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
             info.nNumberOfLinks==1 && info.nFileSizeLow==0 && info.nFileSizeHigh==0,
             "unsafe phase lock file");
        if(mode==Open::create) {
            need(!read_marker() && !read_binding(),"phase journal already exists");
            // Bind the immutable, independently verified plan BEFORE
            // creating the prepared marker. A partial binding without a
            // prepared marker cannot authorize installation or recovery.
            if(expected_binding) {
                Handle file(CreateFileW((root/fs::path(binding_name)).c_str(),
                    GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
                if(!file.valid())fail("cannot create transaction binding");
                DWORD written=0;
                const auto bytes=static_cast<DWORD>(expected_binding->size());
                if(!WriteFile(file.get(),expected_binding->data(),bytes,&written,nullptr) ||
                   written!=bytes || !FlushFileBuffers(file.get()))
                    fail("cannot persist transaction binding");
                file.reset();
            }
            verify_binding();
            // Backups and authenticated replacement records must be durable
            // BEFORE this first marker is created, as required by the caller.
            write_marker(UpdatePhase::prepared,std::nullopt);
        } else {
            (void)phase();
        }
    }
    static MemberBytes encode(UpdatePhase p) {
        std::string_view s;
        switch(p) {
        case UpdatePhase::prepared:s="ISO-WCX-PHASE-1:prepared\n";break;
        case UpdatePhase::applying:s="ISO-WCX-PHASE-1:applying\n";break;
        case UpdatePhase::committed:s="ISO-WCX-PHASE-1:committed\n";break;
        case UpdatePhase::rolled_back:s="ISO-WCX-PHASE-1:rolled_back\n";break;
        default:throw std::runtime_error("invalid phase");
        }
        return std::vector<std::uint8_t>(s.begin(),s.end());
    }
    MemberBytes read_marker() const {
        Handle file;
        return read_member(file,root/fs::path(marker),false);
    }
    MemberBytes read_binding() const {
        Handle file;
        return read_member(file,root/fs::path(binding_name),false,4096);
    }
    void verify_binding() const {
        need(read_binding()==expected_binding,
             "transaction binding differs from verified installation and plan");
    }
    UpdatePhase phase() const {
        verify_binding();
        const auto bytes=read_marker();
        for(auto p:{UpdatePhase::prepared,UpdatePhase::applying,
                    UpdatePhase::committed,UpdatePhase::rolled_back})
            if(bytes==encode(p))return p;
        throw std::runtime_error("missing or malformed phase marker; retain recovery data");
    }
    void write_marker(UpdatePhase next,const MemberBytes& expected) {
        need(read_marker()==expected,"phase marker changed");
        const auto bytes=encode(next);
        static std::atomic<unsigned> serial{0};
        fs::path stage;
        Handle output;
        for(unsigned i=0;i<32;++i) {
            stage=root/(L"phase-"+std::to_wstring(GetCurrentProcessId())+
                L"-"+std::to_wstring(GetTickCount64())+
                L"-"+std::to_wstring(serial++)+L".tmp");
            output.reset(CreateFileW(stage.c_str(),GENERIC_WRITE,0,nullptr,
                CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
            if(output.valid())break;
            const auto code=GetLastError();
            if(code!=ERROR_FILE_EXISTS && code!=ERROR_ALREADY_EXISTS)
                fail("cannot create phase stage",code);
        }
        need(output.valid(),"cannot reserve phase stage");
        DWORD written=0;
        if(!WriteFile(output.get(),bytes->data(),static_cast<DWORD>(bytes->size()),
                      &written,nullptr) || written!=bytes->size() ||
           !FlushFileBuffers(output.get()))fail("cannot write and flush phase stage");
        output.reset();
        readback(stage,bytes);
        // Trusted workspace and the exclusive lock are prerequisites.
        // No overwrite of an unexpected marker or unvalidated path.
        verify_binding();
        need(read_marker()==expected,"phase marker changed before commit");
        const DWORD flags=MOVEFILE_WRITE_THROUGH |
            (expected?MOVEFILE_REPLACE_EXISTING:0u);
        if(!MoveFileExW(stage.c_str(),(root/fs::path(marker)).c_str(),flags))
            fail("cannot finalize phase marker");
        need(read_marker()==bytes,"phase marker readback mismatch");
    }
    void persist(UpdatePhase next) {
        const auto previous=phase();
        need((previous==UpdatePhase::prepared &&
              (next==UpdatePhase::applying || next==UpdatePhase::rolled_back)) ||
             (previous==UpdatePhase::applying &&
              (next==UpdatePhase::committed || next==UpdatePhase::rolled_back)),
             "illegal phase transition");
        write_marker(next,encode(previous));
    }
};

WindowsUpdateJournal::WindowsUpdateJournal(const fs::path& workspace,Open mode,
    std::string_view binding):impl_(std::make_unique<Impl>(workspace,mode,binding)){}
WindowsUpdateJournal::~WindowsUpdateJournal()=default;
UpdatePhase WindowsUpdateJournal::phase() const{return impl_->phase();}
void WindowsUpdateJournal::persist(UpdatePhase next){impl_->persist(next);}

}
#endif
