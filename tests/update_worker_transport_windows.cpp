#include "iso_wcx/update_worker_transport.hpp"
#include <array>
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
using namespace iso_wcx::update;
namespace fs=std::filesystem;
namespace {
void need(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
struct Handle{HANDLE h=nullptr;~Handle(){if(h)CloseHandle(h);}};
std::wstring quote(const fs::path& path){return L"\""+path.wstring()+L"\"";}
DWORD code(HANDLE h){DWORD n=0;need(GetExitCodeProcess(h,&n)!=FALSE,"exit code unavailable");return n;}
}
int wmain(int argc,wchar_t** argv) {
    try {
        if(argc==4 && std::wstring_view(argv[1])==L"--parent") {
            const auto decision=std::wstring_view(argv[3]);
            need(decision==L"authorize" || decision==L"abandon","bad fixture decision");
            const std::string payload="ISO-WCX worker handoff fixture";
            auto worker=launch_update_worker(fs::absolute(argv[2]),
                std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(payload.data()),payload.size()));
            if(!worker.wait_ready(15000))
                throw std::runtime_error("rundll32 preflight not acknowledged; worker exit="+
                                         std::to_string(code(worker.process)));
            need(WaitForSingleObject(worker.process,250)==WAIT_TIMEOUT,
                 "worker did not wait for original process exit");
            // Retain PID for the test supervisor before exiting.
            std::cout<<"WORKER_PID "<<GetProcessId(worker.process)<<std::endl;
            if(decision==L"authorize")worker.authorize();
            need(WaitForSingleObject(worker.process,100)==WAIT_TIMEOUT,
                 "worker did not wait for parent");
            Sleep(1000);
            return 0;
        }
        need(argc==2,"usage: worker fixture DLL");
        for(auto input:{L"",L"1 2 3",L"1 2 3 4 17 5",L"1 1 3 4 17",L"1 2 3 4 0",
                        L"1 2 3 4 999999999999999999999",L"01 2 3 4 17",L"1 2 3 4 999999999",
                        L"1 2 3 3 17",L"1 2 3 4 16"}) {
            bool refused=false;
            try{(void)receive_update_worker(input);}catch(const std::runtime_error&){refused=true;}
            need(refused,"invalid argument frame accepted");
        }
        const auto dll=fs::absolute(argv[1]);
        const std::array<std::uint8_t,1> bytes={1};
        bool refused=false;
        try{(void)launch_update_worker(L"relative.wcx",bytes);}
        catch(const std::runtime_error&){refused=true;}
        need(refused,"relative module accepted");
        for(const auto decision:{L"authorize",L"abandon"}) {
        // Capture the parent helper's stdout through the test-only pipe.
        // The production worker gets only the explicit handle list; it
        // cannot accidentally inherit this stdout handle.
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        Handle read,write;
        need(CreatePipe(&read.h,&write.h,&sa,0)!=FALSE,"test pipe");
        need(SetHandleInformation(read.h,HANDLE_FLAG_INHERIT,0)!=FALSE,"test pipe inheritance");
        wchar_t exe[32768]{};
        const auto n=GetModuleFileNameW(nullptr,exe,32768);
        need(n>0 && n<32768,"fixture executable path");
        auto command=quote(exe)+L" --parent "+quote(dll)+L" "+decision;
        STARTUPINFOW si{};si.cb=sizeof(si);si.dwFlags=STARTF_USESTDHANDLES;
        Handle null_input{CreateFileW(L"NUL",GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,&sa,OPEN_EXISTING,0,nullptr)};
        need(null_input.h!=INVALID_HANDLE_VALUE,"test stdin");
        si.hStdInput=null_input.h;si.hStdOutput=write.h;si.hStdError=write.h;
        PROCESS_INFORMATION pi{};
        need(CreateProcessW(exe,command.data(),nullptr,nullptr,TRUE,0,nullptr,nullptr,&si,&pi)!=FALSE,
             "cannot start parent fixture");
        CloseHandle(pi.hThread);
        Handle parent{pi.hProcess};
        CloseHandle(write.h);write.h=nullptr;
        std::string line;
        // Bounded poll: child may refuse before writing a PID.
        const auto deadline=GetTickCount64()+20000;
        while(GetTickCount64()<deadline && line.find('\n')==line.npos) {
            DWORD available=0;
            if(!PeekNamedPipe(read.h,nullptr,0,nullptr,&available,nullptr))break;
            if(available) {
                char buffer[128]{};
                DWORD got=0;
                need(ReadFile(read.h,buffer,(std::min)(available,128ul),&got,nullptr)!=FALSE,"read child pid");
                line.append(buffer,got);
                need(line.size()<=512,"unexpected parent output");
            }else Sleep(10);
        }
        if(!line.starts_with("WORKER_PID ") || line.find('\n')==line.npos)
            throw std::runtime_error("worker parent did not report pid: "+line);
        const auto pid=std::stoul(line.substr(11));
        Handle worker{OpenProcess(SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid)};
        need(worker.h!=nullptr,"cannot inspect worker process");
        need(WaitForSingleObject(parent.h,15000)==WAIT_OBJECT_0 && code(parent.h)==0,
             "parent fixture failed");
        need(WaitForSingleObject(worker.h,15000)==WAIT_OBJECT_0,
             "worker did not finish after original process exit");
        const DWORD expected=std::wstring_view(decision)==L"authorize"?77:78;
        if(code(worker.h)!=expected)
            throw std::runtime_error("unexpected worker exit="+std::to_string(code(worker.h)));
        }
        std::cout<<"PASS: real rundll32 Unicode export, read-only mapping, separate authorization, abandoned request cancellation and parent-exit handoff\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
