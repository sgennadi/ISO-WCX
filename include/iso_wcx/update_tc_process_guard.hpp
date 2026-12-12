#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <stdexcept>
#include <string>

namespace iso_wcx::update {
// Fail closed on incomplete enumeration. Check both architectures in all
// sessions; never terminate TC or assume that a DLL can be replaced simply
// because the original window closed. A process may start after a snapshot;
// the offline directory/installation-lock contract still applies.
inline bool total_commander_running(DWORD excluded_pid=0) {
    const HANDLE snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snapshot==INVALID_HANDLE_VALUE)
        throw std::runtime_error("cannot inspect running TC processes");
    struct Guard {HANDLE h;~Guard(){CloseHandle(h);}} guard{snapshot};
    PROCESSENTRY32W p{};p.dwSize=sizeof(p);
    if(!Process32FirstW(snapshot,&p))
        throw std::runtime_error("cannot enumerate running TC processes");
    for(;;) {
        if(p.th32ProcessID!=excluded_pid &&
           (CompareStringOrdinal(p.szExeFile,-1,L"TOTALCMD.EXE",-1,TRUE)==CSTR_EQUAL ||
            CompareStringOrdinal(p.szExeFile,-1,L"TOTALCMD64.EXE",-1,TRUE)==CSTR_EQUAL))
            return true;
        if(!Process32NextW(snapshot,&p)) {
            if(GetLastError()!=ERROR_NO_MORE_FILES)
                throw std::runtime_error("incomplete TC process enumeration");
            return false;
        }
    }
}
inline void require_tc_stopped() {
    if(total_commander_running())
        throw std::runtime_error("all Total Commander processes must exit before update");
}
}
#endif
