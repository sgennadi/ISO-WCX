// CI-only native rundll32 entrypoint. This fixture derives a narrowly
// scoped installation from the disposable runner, never from request paths.
#include "iso_wcx/update_worker_run.hpp"
#include <stdexcept>
namespace fs=std::filesystem;
using namespace iso_wcx::update;
extern "C" __declspec(dllexport) void CALLBACK IsoWcxOfflineUpdateWorkerW(
    HWND,HINSTANCE,wchar_t* arguments,int) {
    try {
        wchar_t ci[16]{},temp[32768]{};
        if(GetEnvironmentVariableW(L"GITHUB_ACTIONS",ci,16)!=4 ||
           std::wstring_view(ci)!=L"true")ExitProcess(90);
        const auto n=GetEnvironmentVariableW(L"RUNNER_TEMP",temp,32768);
        if(!n || n>=32768)ExitProcess(91);
        const auto root=fs::path(temp)/L"iso-wcx-offline-upgrade";
        if(!root.is_absolute() || root!=root.lexically_normal())ExitProcess(92);
        auto request=receive_update_worker(arguments?arguments:L"");
        const auto f=decode_worker_upgrade(request.payload);
        if(f.approval.previous_tag!="v0.21.4" || f.approval.candidate_tag!="v0.21.5" ||
           f.approval.previous_sha256!="3af30518a3974e98c74bd59c94808c1e477fba5ebbe62f144e3d238c4a7fac40" ||
           f.approval.candidate_sha256!="14048c39bd994e46d45222f75dbfb0f144f7ff0a1656a69d989f338fcd8c0c7e")ExitProcess(93);
        const auto result=execute_worker_upgrade(request,{
            root/L"totalcmd"/L"plugins"/L"wcx"/L"ISO-WCX",
            root/L"recovery","v0.21.4","",sizeof(void*)==8},30000,30000);
        switch(result.outcome) {
        case WorkerRunOutcome::committed:ExitProcess(77);
        case WorkerRunOutcome::cancelled:ExitProcess(78);
        case WorkerRunOutcome::rolled_back:ExitProcess(79);
        case WorkerRunOutcome::recovery_required:ExitProcess(80);
        }
        ExitProcess(94);
    }catch(const std::exception& e){OutputDebugStringA(e.what());ExitProcess(95);}
    catch(...){ExitProcess(96);}
}
