// Development-only fixture; never included in an installer.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <cstdint>
#include <iostream>
#include "iso_wcx/tc_update_handoff.hpp"
int wmain(int argc,wchar_t** argv){
    if(argc!=3)return 2;
    try{
        const auto args=iso_wcx::tc_update_handoff::select_archive_arguments(argv[2]);
        const auto result=reinterpret_cast<std::intptr_t>(
            ShellExecuteW(nullptr,L"open",argv[1],args.c_str(),nullptr,SW_SHOWNORMAL));
        if(result<=32){
            std::cerr<<"ShellExecuteW refused TC handoff: "<<result<<'\n';
            return 1;
        }
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
#endif
