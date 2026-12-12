#include "iso_wcx/update_worker_transport.hpp"
#ifdef _WIN32
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace iso_wcx::update {
namespace {
constexpr std::size_t maximum=132u*1024u*1024u;
constexpr std::array<std::uint8_t,8> magic={'I','S','O','W','C','X','U',2};
constexpr std::size_t header_size=16;
void need(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
struct Handle {
    HANDLE value=nullptr;
    explicit Handle(HANDLE h=nullptr):value(h){}
    ~Handle(){if(value && value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    HANDLE release(){return std::exchange(value,nullptr);}
};
struct View {
    void* ptr=nullptr;
    explicit View(void* p):ptr(p){}
    ~View(){if(ptr)UnmapViewOfFile(ptr);}
    View(const View&)=delete;
    View& operator=(const View&)=delete;
};
std::wstring number(HANDLE h) {
    return std::to_wstring(reinterpret_cast<std::uintptr_t>(h));
}
std::uintptr_t parse_number(std::wstring_view s) {
    need(!s.empty() && s.size()<=20,"invalid numeric worker argument");
    need(s.size()==1 || s.front()!=L'0',"noncanonical worker argument");
    std::uintptr_t n=0;
    for(auto c:s) {
        need(c>=L'0' && c<=L'9',"invalid numeric worker argument");
        const auto digit=static_cast<unsigned>(c-L'0');
        need(n<=(std::numeric_limits<std::uintptr_t>::max()-digit)/10,
             "worker argument overflow");
        n=n*10+digit;
    }
    need(n!=0 && n!=std::numeric_limits<std::uintptr_t>::max(),
         "invalid null/pseudo worker argument");
    return n;
}
std::array<std::uintptr_t,5> arguments(std::wstring_view input) {
    std::array<std::uintptr_t,5> fields{};
    auto trim=[&]{while(!input.empty() && input.front()==L' ')input.remove_prefix(1);};
    trim();
    for(auto& f:fields) {
        const auto space=input.find(L' ');
        f=parse_number(input.substr(0,space));
        if(space==input.npos)input={};else input.remove_prefix(space+1);
        trim();
    }
    need(input.empty(),"unexpected extra worker arguments");
    for(unsigned i=0;i<4;++i)
        for(unsigned j=i+1;j<4;++j)
            need(fields[i]!=fields[j],"duplicate worker handles");
    need(fields[4]>header_size && fields[4]<=maximum+header_size,
         "invalid worker mapping size");
    return fields;
}
struct AttributeList {
    std::vector<std::uint8_t> bytes;
    LPPROC_THREAD_ATTRIBUTE_LIST value=nullptr;
    AttributeList(){
        SIZE_T n=0;
        InitializeProcThreadAttributeList(nullptr,1,0,&n);
        need(n>0 && n<=65536,"invalid worker attribute list size");
        bytes.resize(n);
        auto p=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(bytes.data());
        need(InitializeProcThreadAttributeList(p,1,0,&n)!=FALSE,
             "cannot initialize worker attributes");
        value=p;
    }
    ~AttributeList(){if(value)DeleteProcThreadAttributeList(value);}
};
void inherit_only(HANDLE source,DWORD access,HANDLE* out) {
    need(DuplicateHandle(GetCurrentProcess(),source,GetCurrentProcess(),
        out,access,TRUE,0)!=FALSE,"cannot duplicate worker handle");
}
bool wait_object(HANDLE h,DWORD timeout) {
    const auto r=WaitForSingleObject(h,timeout);
    if(r==WAIT_OBJECT_0)return true;
    if(r==WAIT_TIMEOUT)return false;
    throw std::runtime_error("worker wait failed");
}
}
WorkerProcess::~WorkerProcess(){
    if(process)CloseHandle(process);if(ready)CloseHandle(ready);
    if(permission)CloseHandle(permission);
}
WorkerProcess::WorkerProcess(WorkerProcess&& other) noexcept:
    process(std::exchange(other.process,nullptr)),ready(std::exchange(other.ready,nullptr)),
    permission(std::exchange(other.permission,nullptr)){}
bool WorkerProcess::wait_ready(DWORD timeout) const {
    need(process && ready,"missing worker process");
    const HANDLE handles[]={ready,process};
    const auto r=WaitForMultipleObjects(2,handles,FALSE,timeout);
    if(r==WAIT_OBJECT_0)return WaitForSingleObject(process,0)==WAIT_TIMEOUT;
    if(r==WAIT_OBJECT_0+1 || r==WAIT_TIMEOUT)return false;
    throw std::runtime_error("worker readiness wait failed");
}
void WorkerProcess::authorize() const {
    need(process && ready && permission && WaitForSingleObject(ready,0)==WAIT_OBJECT_0 &&
         WaitForSingleObject(process,0)==WAIT_TIMEOUT,"worker not ready for authorization");
    need(SetEvent(permission)!=FALSE,"cannot authorize offline update");
}
WorkerProcess launch_update_worker(const std::filesystem::path& trusted_worker,
                                   std::span<const std::uint8_t> payload) {
    const auto path=trusted_worker.wstring();
    need(trusted_worker.is_absolute() && trusted_worker==trusted_worker.lexically_normal() &&
         trusted_worker.root_name().wstring().size()==2 &&
         path.find_first_of(L"\",\r\n")==path.npos &&
         path.find(L'\0')==path.npos,"invalid trusted worker path");
    need(!payload.empty() && payload.size()<=maximum,"worker request exceeds size limit");
    const DWORD length=static_cast<DWORD>(header_size+payload.size());
    Handle writable(CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,length,nullptr));
    need(writable.value!=nullptr,"cannot allocate worker request mapping");
    {
        View view(MapViewOfFile(writable.value,FILE_MAP_WRITE,0,0,length));
        need(view.ptr!=nullptr,"cannot write worker request mapping");
        auto* p=static_cast<std::uint8_t*>(view.ptr);
        std::copy(magic.begin(),magic.end(),p);
        for(unsigned i=0;i<8;++i)p[8+i]=static_cast<std::uint8_t>(
            static_cast<std::uint64_t>(payload.size())>>(8*i));
        std::memcpy(p+header_size,payload.data(),payload.size());
    }
    Handle request,parent,event,permission_read;
    inherit_only(writable.value,SECTION_MAP_READ,&request.value);
    // There is no writable mapping handle left when the child is launched.
    CloseHandle(writable.release());
    inherit_only(GetCurrentProcess(),SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,&parent.value);
    Handle acknowledgement(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    need(acknowledgement.value!=nullptr,"cannot create worker acknowledgement");
    inherit_only(acknowledgement.value,EVENT_MODIFY_STATE,&event.value);
    Handle permission(CreateEventW(nullptr,TRUE,FALSE,nullptr));
    need(permission.value!=nullptr,"cannot create worker authorization");
    inherit_only(permission.value,SYNCHRONIZE,&permission_read.value);
    std::array<HANDLE,4> inherited={request.value,parent.value,event.value,permission_read.value};
    AttributeList attrs;
    need(UpdateProcThreadAttribute(attrs.value,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
         inherited.data(),sizeof(inherited),nullptr,nullptr)!=FALSE,
         "cannot restrict worker inherited handles");
    std::array<wchar_t,32768> sys{};
    const auto n=GetSystemDirectoryW(sys.data(),static_cast<UINT>(sys.size()));
    need(n>0 && n<sys.size(),"cannot locate system rundll32");
    const auto runner=std::filesystem::path(sys.data())/L"rundll32.exe";
    auto cmd=L"\""+runner.wstring()+L"\" \""+path+
        // Specify the base name, letting rundll32 resolve its W export
        // and marshal the argument fragment as UTF-16.
        L"\",IsoWcxOfflineUpdateWorker "+number(request.value)+L" "+
        number(parent.value)+L" "+number(event.value)+L" "+
        number(permission_read.value)+L" "+std::to_wstring(length);
    need(cmd.size()<32767,"worker command exceeds Windows limit");
    STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);si.lpAttributeList=attrs.value;
    PROCESS_INFORMATION pi{};
    // Use an explicit OS executable and working directory. No runas,
    // search-path lookup, command interpreter, or candidate package DLL.
    need(CreateProcessW(runner.c_str(),cmd.data(),nullptr,nullptr,TRUE,
         EXTENDED_STARTUPINFO_PRESENT|CREATE_NEW_PROCESS_GROUP,nullptr,sys.data(),
         &si.StartupInfo,&pi)!=FALSE,"cannot launch offline update worker");
    CloseHandle(pi.hThread);
    WorkerProcess result;
    result.process=pi.hProcess;result.ready=acknowledgement.release();
    result.permission=permission.release();
    return result;
}
WorkerRequest::~WorkerRequest(){
    if(parent)CloseHandle(parent);if(ready)CloseHandle(ready);
    if(permission)CloseHandle(permission);
}
WorkerRequest::WorkerRequest(WorkerRequest&& other) noexcept:
    payload(std::move(other.payload)),parent(std::exchange(other.parent,nullptr)),
    ready(std::exchange(other.ready,nullptr)),permission(std::exchange(other.permission,nullptr)){}
DWORD WorkerRequest::parent_pid() const {
    const auto pid=GetProcessId(parent);
    need(pid && pid!=GetCurrentProcessId(),"invalid original worker process handle");
    return pid;
}
void WorkerRequest::acknowledge() const {
    need(ready && SetEvent(ready)!=FALSE,"cannot acknowledge worker request");
}
bool WorkerRequest::wait_authorized(DWORD timeout) const {
    (void)parent_pid();
    need(permission!=nullptr,"missing authorization handle");
    const HANDLE handles[]={permission,parent};
    const auto r=WaitForMultipleObjects(2,handles,FALSE,timeout);
    if(r==WAIT_OBJECT_0)return true;
    if(r==WAIT_OBJECT_0+1 || r==WAIT_TIMEOUT)return false;
    throw std::runtime_error("worker authorization wait failed");
}
bool WorkerRequest::wait_parent_exit(DWORD timeout) const {
    (void)parent_pid();return wait_object(parent,timeout);
}
WorkerRequest receive_update_worker(std::wstring_view input) {
    const auto a=arguments(input);
    Handle request(reinterpret_cast<HANDLE>(a[0]));
    WorkerRequest result;
    result.parent=reinterpret_cast<HANDLE>(a[1]);
    result.ready=reinterpret_cast<HANDLE>(a[2]);
    result.permission=reinterpret_cast<HANDLE>(a[3]);
    for(auto h:{request.value,result.parent,result.ready,result.permission}) {
        DWORD flags=0;
        need(GetHandleInformation(h,&flags)!=FALSE && (flags&HANDLE_FLAG_INHERIT),
             "worker expected inherited handles");
        need(SetHandleInformation(h,HANDLE_FLAG_INHERIT,0)!=FALSE,
             "cannot prevent further handle inheritance");
    }
    (void)result.parent_pid();
    need(!result.wait_parent_exit(0),"original worker process already exited");
    // A child must not be able to grant itself permission. The inherited
    // handle has SYNCHRONIZE only and the event starts nonsignaled.
    need(WaitForSingleObject(result.permission,0)==WAIT_TIMEOUT,
         "worker authorization event already signaled or invalid");
    need(!SetEvent(result.permission),"worker received writable authorization");
    {
        View forbidden(MapViewOfFile(request.value,FILE_MAP_WRITE,0,0,0));
        need(!forbidden.ptr,"worker received writable request mapping");
    }
    const auto length=static_cast<std::size_t>(a[4]);
    View view(MapViewOfFile(request.value,FILE_MAP_READ,0,0,length));
    need(view.ptr!=nullptr,"cannot read inherited request");
    auto* p=static_cast<const std::uint8_t*>(view.ptr);
    need(std::equal(magic.begin(),magic.end(),p),"invalid worker request magic");
    std::uint64_t size=0;
    for(unsigned i=0;i<8;++i)size|=static_cast<std::uint64_t>(p[8+i])<<(8*i);
    need(size==length-header_size,"worker request length mismatch");
    result.payload.assign(p+header_size,p+length);
    // Request mapping is closed on return. No later reread of mutable disk.
    return result;
}
}
#endif
