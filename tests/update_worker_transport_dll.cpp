// CI-only DLL exercising the real Windows rundll32 ABI.
#include "iso_wcx/update_worker_transport.hpp"
#include <algorithm>
#include <stdexcept>
#include <string_view>
using namespace iso_wcx::update;
extern "C" __declspec(dllexport) void CALLBACK IsoWcxOfflineUpdateWorkerW(
    HWND,HINSTANCE,wchar_t* arguments,int) {
    try {
        auto request=receive_update_worker(arguments?arguments:L"");
        const std::string_view expected="ISO-WCX worker handoff fixture";
        if(request.payload.size()!=expected.size() ||
           !std::equal(request.payload.begin(),request.payload.end(),expected.begin()))
            ExitProcess(81);
        if(request.wait_parent_exit(0))ExitProcess(82);
        request.acknowledge();
        // Authorization is distinct from readiness. Without it the
        // original process exiting must cancel, never commit a write.
        if(!request.wait_authorized(30000))ExitProcess(78);
        if(!request.wait_parent_exit(30000))ExitProcess(83);
        ExitProcess(77);
    }catch(...){ExitProcess(84);}
}
