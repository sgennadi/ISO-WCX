#include "iso_wcx/update_live_worker.hpp"
#ifdef _WIN32
#include "iso_wcx/update_tc_process_guard.hpp"
#include <aclapi.h>
#include <sddl.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <array>
#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>
#ifndef ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX
#define ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX ""
#endif
namespace iso_wcx::update {
namespace {
namespace fs=std::filesystem;
constexpr auto module_name=sizeof(void*)==8?L"ISO-WCX.wcx64":L"ISO-WCX.wcx";
constexpr auto tc_name=sizeof(void*)==8?L"TOTALCMD64.EXE":L"TOTALCMD.EXE";
constexpr std::wstring_view prefix=L".iso-wcx-worker-";
void need(bool ok,const char* msg){if(!ok)throw std::runtime_error(msg);}
[[noreturn]] void fail(const char* msg){
    throw std::runtime_error(std::string(msg)+" (Win32 "+std::to_string(GetLastError())+")");
}
struct Handle {
    HANDLE h;
    explicit Handle(HANDLE v):h(v){}
    ~Handle(){if(h && h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
    Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
};
struct FreeLocal{void operator()(void* p)const{if(p)LocalFree(p);}};
using Local=std::unique_ptr<void,FreeLocal>;
bool same(std::wstring_view a,std::wstring_view b){
    return CompareStringOrdinal(a.data(),static_cast<int>(a.size()),
        b.data(),static_cast<int>(b.size()),TRUE)==CSTR_EQUAL;
}
fs::path module_path(HMODULE m){
    std::array<wchar_t,32768> b{};
    const auto n=GetModuleFileNameW(m,b.data(),static_cast<DWORD>(b.size()));
    need(n && n<b.size(),"cannot locate active module");
    return fs::path(std::wstring(b.data(),n)).lexically_normal();
}
fs::path process_path(HANDLE h){
    std::array<wchar_t,32768> b{};DWORD n=static_cast<DWORD>(b.size());
    if(!QueryFullProcessImageNameW(h,0,b.data(),&n))fail("cannot inspect original host");
    return fs::path(std::wstring(b.data(),n)).lexically_normal();
}
std::string stable_tag(){
    return "v"+std::to_string(ISO_WCX_VERSION_MAJOR)+"."+
        std::to_string(ISO_WCX_VERSION_MINOR)+"."+std::to_string(ISO_WCX_VERSION_PATCH);
}
std::vector<std::uint8_t> token_info(HANDLE h,TOKEN_INFORMATION_CLASS type){
    DWORD n=0;GetTokenInformation(h,type,nullptr,0,&n);
    need(n && n<65536,"invalid worker token");
    std::vector<std::uint8_t> b(n);
    if(!GetTokenInformation(h,type,b.data(),n,&n))fail("cannot inspect worker token");
    return b;
}
DWORD integrity(PSID sid){
    need(IsValidSid(sid) && *GetSidSubAuthorityCount(sid)>0,"invalid integrity SID");
    return *GetSidSubAuthority(sid,*GetSidSubAuthorityCount(sid)-1);
}
struct Identity {
    std::vector<std::uint8_t> user;
    DWORD level=0;std::wstring text;
    Local system,admins,installer;
    PSID sid()const{return reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid;}
    Identity(){
        HANDLE raw=nullptr;
        if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&raw))fail("cannot inspect token");
        Handle token(raw);
        user=token_info(token.h,TokenUser);
        const auto b=token_info(token.h,TokenIntegrityLevel);
        level=integrity(reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(b.data())->Label.Sid);
        need(level>=SECURITY_MANDATORY_MEDIUM_RID && level<=SECURITY_MANDATORY_HIGH_RID,
             "unsupported updater integrity level");
        LPWSTR str=nullptr;
        if(!ConvertSidToStringSidW(sid(),&str))fail("cannot format worker SID");
        Local saved(str);text=str;
        auto make=[](LPCWSTR s){PSID p=nullptr;if(!ConvertStringSidToSidW(s,&p))
            fail("cannot construct trusted SID");return Local(p);};
        system=make(L"S-1-5-18");admins=make(L"S-1-5-32-544");
        installer=make(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464");
        need(!EqualSid(sid(),system.get()),"system token not supported");
    }
    bool trusted(PSID p,DWORD object_level)const{
        return EqualSid(p,system.get())||EqualSid(p,admins.get())||EqualSid(p,installer.get())||
            (EqualSid(p,sid())&&(level<SECURITY_MANDATORY_HIGH_RID ||
                                object_level>=SECURITY_MANDATORY_HIGH_RID));
    }
};
void safe_path(const fs::path& p){
    need(p.is_absolute()&&p==p.lexically_normal()&&p.root_name().wstring().size()==2&&
         p.root_name().wstring()[1]==L':'&&p.wstring().find_first_of(L"\",\r\n")==std::wstring::npos,
         "unsupported offline update path");
    need(GetDriveTypeW(p.root_path().c_str())==DRIVE_FIXED,"local fixed NTFS required");
    for(auto q=p;q!=q.root_path();q=q.parent_path()){
        auto n=q.filename().wstring();
        need(!n.empty()&&n.find(L':')==n.npos&&n.back()!=L'.'&&n.back()!=L' ',
             "ambiguous update path component");
    }
}
DWORD object_level(PACL acl){
    DWORD result=SECURITY_MANDATORY_MEDIUM_RID;
    if(!acl)return result;
    for(DWORD i=0;i<acl->AceCount;++i){
        void* p=nullptr;need(GetAce(acl,i,&p)!=FALSE,"invalid mandatory ACL");
        auto* h=static_cast<ACE_HEADER*>(p);
        if(h->AceType==SYSTEM_MANDATORY_LABEL_ACE_TYPE && !(h->AceFlags&INHERIT_ONLY_ACE)){
            auto* a=static_cast<SYSTEM_MANDATORY_LABEL_ACE*>(p);
            need((a->Mask&SYSTEM_MANDATORY_LABEL_NO_WRITE_UP)!=0,"unsafe integrity label");
            result=integrity(&a->SidStart);
        }
    }
    return result;
}
// Fail closed for unknown owners, conditional ACEs or write access granted
// to untrusted SIDs. Normal INF remains available on unsupported layouts.
void check_acl(HANDLE h,const Identity& id,bool strict){
    PSID owner=nullptr;PACL dacl=nullptr,sacl=nullptr;PSECURITY_DESCRIPTOR raw=nullptr;
    const auto error=GetSecurityInfo(h,SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION|DACL_SECURITY_INFORMATION|LABEL_SECURITY_INFORMATION,
        &owner,nullptr,&dacl,&sacl,&raw);
    Local sd(raw);
    need(error==ERROR_SUCCESS&&owner&&dacl,"cannot prove offline path ACL");
    const auto level=object_level(sacl);
    need(id.trusted(owner,level),"untrusted owner of offline path");
    constexpr DWORD unsafe=DELETE|WRITE_DAC|WRITE_OWNER|FILE_DELETE_CHILD|
        FILE_WRITE_ATTRIBUTES|FILE_WRITE_EA|GENERIC_ALL|GENERIC_WRITE;
    for(DWORD i=0;i<dacl->AceCount;++i){
        void* p=nullptr;need(GetAce(dacl,i,&p)!=FALSE,"invalid update ACL");
        const auto* h=static_cast<const ACE_HEADER*>(p);
        if(h->AceFlags&INHERIT_ONLY_ACE || h->AceType==ACCESS_DENIED_ACE_TYPE)continue;
        need(h->AceType==ACCESS_ALLOWED_ACE_TYPE,"unsupported update ACL type");
        auto* a=static_cast<ACCESS_ALLOWED_ACE*>(p);
        if(a->Mask&(unsafe|(strict?(FILE_WRITE_DATA|FILE_APPEND_DATA):0)))
            need(id.trusted(&a->SidStart,level),"untrusted write access to update path");
    }
}
class Pins {
    std::vector<std::unique_ptr<Handle>> handles_;
public:
    Pins(const fs::path& p,const Identity& id,bool leaf_strict){
        safe_path(p);
        std::vector<fs::path> chain;
        for(auto q=p;;q=q.parent_path()){chain.push_back(q);if(q==q.root_path())break;}
        for(auto it=chain.rbegin();it!=chain.rend();++it){
            auto h=std::make_unique<Handle>(CreateFileW(it->c_str(),READ_CONTROL|FILE_READ_ATTRIBUTES,
                FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            if(h->h==INVALID_HANDLE_VALUE)fail("cannot pin update directory");
            BY_HANDLE_FILE_INFORMATION f{};
            need(GetFileInformationByHandle(h->h,&f) &&
                (f.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) &&
                !(f.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT),"unsafe update directory");
            check_acl(h->h,id,leaf_strict&&*it==p);
            handles_.push_back(std::move(h));
        }
        wchar_t volume[32768]{},format[32]{};
        need(GetVolumePathNameW(p.c_str(),volume,32768)&&
             GetVolumeInformationW(volume,nullptr,0,nullptr,nullptr,nullptr,format,32)&&
             std::wstring_view(format)==L"NTFS","update requires NTFS");
    }
};
class FilePin {
    Handle h_;
public:
    FilePin(const fs::path& p,const Identity& id):h_(CreateFileW(p.c_str(),GENERIC_READ|READ_CONTROL,
        FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)){
        if(h_.h==INVALID_HANDLE_VALUE)fail("cannot pin update file");
        BY_HANDLE_FILE_INFORMATION f{};
        need(GetFileInformationByHandle(h_.h,&f)&&GetFileType(h_.h)==FILE_TYPE_DISK&&
             !(f.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))&&
             f.nNumberOfLinks==1,"unsafe pinned update file");
        check_acl(h_.h,id,true);
    }
};
bool is_stage(const fs::path& p){
    auto n=p.filename().wstring();
    return n.starts_with(prefix)&&n.size()==prefix.size()+32&&
        std::all_of(n.begin()+prefix.size(),n.end(),[](wchar_t c){
            return (c>=L'0'&&c<=L'9')||(c>=L'a'&&c<=L'f');});
}
fs::path new_stage(const fs::path& parent,const Identity& id){
    const bool high=id.level>=SECURITY_MANDATORY_HIGH_RID;
    auto sddl=L"O:"+(high?std::wstring(L"BA"):id.text)+
        L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;"+id.text+
        L")S:(ML;OICI;NW;;;"+(high?L"HI":L"ME")+L")";
    PSECURITY_DESCRIPTOR raw=nullptr;
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),SDDL_REVISION_1,&raw,nullptr))
        fail("cannot create protected update ACL");
    Local sd(raw);SECURITY_ATTRIBUTES sa{sizeof(sa),raw,FALSE};
    for(unsigned i=0;i<8;++i){
        std::array<UCHAR,16> rnd{};
        need(BCryptGenRandom(nullptr,rnd.data(),16,BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0,
             "cannot create random worker name");
        std::wstring n(prefix);constexpr wchar_t digits[]=L"0123456789abcdef";
        for(auto b:rnd){n+=digits[b>>4];n+=digits[b&15];}
        auto p=parent/n;
        if(CreateDirectoryW(p.c_str(),&sa))return p;
        if(GetLastError()!=ERROR_ALREADY_EXISTS)fail("cannot create protected staging directory");
    }
    throw std::runtime_error("cannot reserve worker directory");
}
void write_new(const fs::path& p,std::span<const std::uint8_t> bytes){
    Handle h(CreateFileW(p.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(h.h==INVALID_HANDLE_VALUE)fail("cannot reserve worker record");
    for(std::size_t at=0;at<bytes.size();){
        const auto n=static_cast<DWORD>((std::min)(bytes.size()-at,std::size_t(1024*1024)));
        DWORD got=0;
        if(!WriteFile(h.h,bytes.data()+at,n,&got,nullptr)||got!=n)fail("cannot write worker record");
        at+=got;
    }
    if(!FlushFileBuffers(h.h))fail("cannot flush worker record");
}
std::string read_preflight_result(const fs::path& stage,const Identity& id) {
    const auto p=stage/L"result.txt";
    if(!fs::exists(p))return {};
    FilePin pin(p,id);
    Handle h(CreateFileW(p.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(h.h==INVALID_HANDLE_VALUE)return {};
    LARGE_INTEGER n{};
    if(!GetFileSizeEx(h.h,&n) || n.QuadPart<=0 || n.QuadPart>4096)return {};
    std::string detail(static_cast<std::size_t>(n.QuadPart),'\0');
    DWORD got=0;
    if(!ReadFile(h.h,detail.data(),static_cast<DWORD>(detail.size()),&got,nullptr) ||
       got!=detail.size() ||
       !std::all_of(detail.begin(),detail.end(),[](unsigned char c){return c>=32&&c<=126;}))
        return {};
    return detail;
}
const std::vector<std::uint8_t>& previous_module(const VerifiedPackagePair& pair){
    for(const auto& m:pair.previous)
        if(m.name==(sizeof(void*)==8?"ISO-WCX.wcx64":"ISO-WCX.wcx"))return m.bytes;
    throw std::runtime_error("verified previous WCX missing");
}
void verify_installed_acl(const fs::path& dir,const Identity& id,const VerifiedPackagePair& pair){
    std::set<std::string> present;
    // Directory ACLs alone do not protect an existing file with an
    // explicitly permissive DACL. Refuse unknown installed bytes and
    // write-capable principals before accepting the handoff.
    for(const auto& member:pair.previous) {
        const std::wstring name(member.name.begin(),member.name.end());
        auto current=read_offline_member(dir,name);
        if(current) {
            FilePin pin(dir/name,id);
            need(read_offline_member(dir,name)==MemberBytes(member.bytes),
                 "installed file differs from previous release");
            present.insert(member.name);
        }
    }
    // Detect missing active architecture/runtime and incompatible package
    // members before acknowledgement, while the original TC is still open.
    (void)make_verified_upgrade_plan(pair.previous,pair.candidate,present,sizeof(void*)==8);
}
fs::path parent_module(DWORD pid){
    Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPMODULE|TH32CS_SNAPMODULE32,pid));
    if(snap.h==INVALID_HANDLE_VALUE)fail("cannot inspect original TC modules");
    MODULEENTRY32W m{};m.dwSize=sizeof(m);
    if(!Module32FirstW(snap.h,&m))fail("cannot enumerate original modules");
    fs::path result;
    for(;;){
        if(same(m.szModule,module_name)){
            need(result.empty(),"ambiguous active WCX");
            result=fs::path(m.szExePath).lexically_normal();
        }
        if(!Module32NextW(snap.h,&m)){
            if(GetLastError()!=ERROR_NO_MORE_FILES)fail("incomplete module enumeration");
            break;
        }
    }
    need(!result.empty(),"no active WCX in original host");
    return result;
}
std::wstring env(const wchar_t* key){
    std::array<wchar_t,32768>b{};
    auto n=GetEnvironmentVariableW(key,b.data(),static_cast<DWORD>(b.size()));
    return n&&n<b.size()?std::wstring(b.data(),n):std::wstring{};
}
std::wstring restart_command(const fs::path& exe){
    auto ini=fs::path(env(L"COMMANDER_INI")).lexically_normal();
    safe_path(ini);need(fs::is_regular_file(ini),"active TC INI unavailable");
    auto cmd=L"\""+exe.wstring()+L"\" /N /I=\""+ini.wstring()+L"\"";
    const auto ftp=env(L"COMMANDER_FTP_INI");
    if(!ftp.empty()){
        auto p=fs::path(ftp).lexically_normal();safe_path(p);cmd+=L" /F=\""+p.wstring()+L"\"";
    }
    return cmd;
}
struct Search{DWORD pid;HWND window=nullptr;};
BOOL CALLBACK find_tc(HWND w,LPARAM data){
    auto& s=*reinterpret_cast<Search*>(data);DWORD pid=0;
    GetWindowThreadProcessId(w,&pid);
    if(pid!=s.pid||!IsWindowVisible(w))return TRUE;
    wchar_t cls[64]{};
    if(GetClassNameW(w,cls,64)>0&&same(cls,L"TTOTAL_CMD")){s.window=w;return FALSE;}
    return TRUE;
}
void close_original(const WorkerRequest& r){
    const auto deadline=GetTickCount64()+30000;
    while(GetTickCount64()<deadline&&!r.wait_parent_exit(0)){
        Search s{r.parent_pid()};EnumWindows(find_tc,reinterpret_cast<LPARAM>(&s));
        if(s.window&&IsWindowEnabled(s.window)){
            need(PostMessageW(s.window,WM_CLOSE,0,0)!=FALSE,"cannot request graceful TC close");return;
        }
        Sleep(100);
    }
    // Never terminate a host or close a modal that may own a packing job.
}
void restart_original(const fs::path& exe,std::wstring command){
    require_tc_stopped();STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
    if(!CreateProcessW(exe.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,
         exe.parent_path().c_str(),&si,&pi))fail("cannot restart original TC");
    CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
}
void report(const fs::path& stage,std::string_view detail,bool notice)noexcept{
    try{
        if(!stage.empty()&&is_stage(stage))write_new(stage/L"result.txt",
            {reinterpret_cast<const std::uint8_t*>(detail.data()),detail.size()});
        if(notice){
            std::wstring msg(detail.begin(),detail.end());
            if(!stage.empty())msg+=L"\n\nRecovery data: "+stage.wstring();
            MessageBoxW(nullptr,msg.c_str(),L"ISO-WCX Update",MB_OK|MB_ICONWARNING);
        }
    }catch(...){}
}
}
WorkerProcess start_live_update(HINSTANCE module,const WorkerUpgradeFrame& frame){
    need(ISO_WCX_RC_NUMBER==0,"direct update from RC is not supported");
    const auto host=module_path(nullptr),source=module_path(module);
    need(same(host.filename().wstring(),tc_name)&&same(source.filename().wstring(),module_name),
         "unsupported original TC/WCX module");
    // Do not start an upgrade that would close the original TC and
    // leave it offline merely because another unrelated instance is open.
    need(!total_commander_running(GetCurrentProcessId()),
         "close other Total Commander instances before installing the update");
    Identity id;
    Pins host_dirs(host.parent_path(),id,true),install_dirs(source.parent_path(),id,true),
        parent_dirs(source.parent_path().parent_path(),id,true);
    FilePin host_pin(host,id),source_pin(source,id);
    (void)restart_command(host);
    const auto verified=verify_worker_packages(frame.approval,stable_tag(),
        ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX,frame.previous,frame.candidate);
    verify_installed_acl(source.parent_path(),id,verified);
    const auto& old=previous_module(verified);
    need(read_offline_member(source.parent_path(),module_name)==MemberBytes(old),
         "installed WCX differs from verified previous release");
    const auto stage=new_stage(source.parent_path().parent_path(),id);
    Pins stage_dirs(stage,id,true);
    change_offline_member(stage,module_name,std::nullopt,MemberBytes(old));
    const auto copy=stage/module_name;
    FilePin worker_pin(copy,id);
    need(read_offline_member(stage,module_name)==MemberBytes(old),"worker copy mismatch");
    auto worker=launch_update_worker(copy,encode_worker_upgrade(frame));
    if(!worker.wait_ready(60000)){
        DWORD status=0;GetExitCodeProcess(worker.process,&status);
        std::string detail;
        try{detail=read_preflight_result(stage,id);}catch(...){}
        const char* phase="loader or unknown callback failure";
        switch(status){
        case 101:phase="worker module identity";break;
        case 102:phase="worker stage ACL or identity";break;
        case 103:phase="inherited request validation";break;
        case 104:phase="original WCX identity";break;
        case 105:phase="original TC or INI";break;
        case 106:phase="verified package pair";break;
        case 107:phase="transaction preflight";break;
        case STILL_ACTIVE:phase="worker readiness timed out";break;
        default:break;
        }
        throw std::runtime_error("offline worker preflight failed (status "+std::to_string(status)+
                                 ", "+phase+")"+(detail.empty()?std::string{}:": "+detail));
    }
    return worker;
}
bool is_offline_worker_host() noexcept {
    try {
        // Refuse accidental invocation of this export inside Total Commander
        // or a generic DLL test host. Never exit an arbitrary caller.
        const auto host=module_path(nullptr);
        if(!same(host.filename().wstring(),L"rundll32.exe"))return false;
        std::array<wchar_t,32768> sys{};
        const auto n=GetSystemDirectoryW(sys.data(),static_cast<UINT>(sys.size()));
        return n && n<sys.size() &&
            fs::equivalent(host,fs::path(sys.data())/L"rundll32.exe");
    }catch(...){return false;}
}
DWORD run_live_update_worker(std::wstring_view arguments)noexcept{
    fs::path stage;bool trusted=false,authorized=false;
    DWORD failure=101;
    try{
        need(ISO_WCX_RC_NUMBER==0,"offline worker requires Stable");
        HMODULE self_module=nullptr;
        need(GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
             GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
             reinterpret_cast<LPCWSTR>(&run_live_update_worker),&self_module)!=FALSE &&
             self_module!=nullptr,"cannot resolve the loaded worker DLL");
        const auto self=module_path(self_module);stage=self.parent_path();
        failure=102;
        need(is_stage(stage)&&same(self.filename().wstring(),module_name),"invalid worker stage");
        Identity id;
        Pins staged(stage,id,true);
        FilePin self_pin(self,id);
        // The stage is now validated before accepting the inherited
        // request, so even an invalid handle frame has a diagnostic.
        trusted=true;
        failure=103;
        auto request=receive_update_worker(arguments);
        failure=104;
        need(!total_commander_running(request.parent_pid()),
             "another Total Commander instance is running");
        const auto source=parent_module(request.parent_pid());
        need(fs::equivalent(source.parent_path().parent_path(),stage.parent_path())&&
             !fs::equivalent(source.parent_path(),stage),"worker not adjacent to active WCX");
        Pins installed(source.parent_path(),id,true),parent_dirs(stage.parent_path(),id,true);
        failure=105;
        const auto host=process_path(request.parent);
        need(same(host.filename().wstring(),tc_name),"unexpected original host");
        Pins host_dirs(host.parent_path(),id,true);FilePin host_pin(host,id);
        const auto command=restart_command(host);
        failure=106;
        const auto frame=decode_worker_upgrade(request.payload);
        const auto verified=verify_worker_packages(frame.approval,stable_tag(),
            ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX,frame.previous,frame.candidate);
        verify_installed_acl(source.parent_path(),id,verified);
        const auto& old=previous_module(verified);
        need(read_offline_member(stage,module_name)==MemberBytes(old)&&
             read_offline_member(source.parent_path(),module_name)==MemberBytes(old),
             "worker/installed WCX identity mismatch");
        failure=107;
        WorkerRunResult result;
        try {
            result=execute_worker_upgrade(request,{
                source.parent_path(),stage/L"recovery",stable_tag(),
                ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX,sizeof(void*)==8},30000,180000,
                [&]{authorized=true;write_new(stage/L"approved-request.bin",request.payload);close_original(request);});
        } catch(const std::exception& e) {
            // No recovery directory means the transaction never started.
            // Only then may we restart the exact old host after a failure.
            // Once a journal/workspace exists, retain it and fail closed.
            if(authorized && request.wait_parent_exit(0) && !total_commander_running() &&
               !fs::exists(stage/L"recovery")) {
                restart_original(host,command);
                report(stage,std::string("Update refused before installed writes: ")+e.what(),true);
                return 108;
            }
            throw;
        }
        if(result.outcome==WorkerRunOutcome::committed ||
           result.outcome==WorkerRunOutcome::rolled_back){
            failure=109;
            restart_original(host,command);
            report(stage,result.detail,result.outcome==WorkerRunOutcome::rolled_back);
            return result.outcome==WorkerRunOutcome::committed?0:110;
        }
        report(stage,result.detail,authorized);
        return result.outcome==WorkerRunOutcome::cancelled?111:112;
    }catch(const std::exception& e){report(trusted?stage:fs::path{},e.what(),authorized);return failure;}
    catch(...){report(trusted?stage:fs::path{},"unexpected offline worker error",authorized);return 113;}
}
}
#endif
