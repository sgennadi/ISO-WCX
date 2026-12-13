// Architecture-matched Windows helper for the ISO WCX ABI regression test.
// This EXE is a development test tool; it is not shipped with the WCX plugin.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <iostream>
#include <string>

using PackFn = int (__stdcall*)(wchar_t*,wchar_t*,wchar_t*,wchar_t*,int);
using DeleteFn = int (__stdcall*)(wchar_t*,wchar_t*);

int wmain(int argc,wchar_t** argv) {
    if(argc<5) {
        std::cerr<<"Usage: wcx_iso_edit_runner DLL ISO pack|delete SOURCE_DIR [--subpath TARGET] [ENTRY_NAME ...]\n";
        return 2;
    }
    HMODULE plugin=LoadLibraryW(argv[1]);
    if(!plugin) {
        std::cerr<<"Cannot load WCX DLL: Win32 "<<GetLastError()<<"\n";
        return 3;
    }
    const auto pack=reinterpret_cast<PackFn>(GetProcAddress(plugin,"PackFilesW"));
    const auto erase=reinterpret_cast<DeleteFn>(GetProcAddress(plugin,"DeleteFilesW"));
    if(!pack||!erase) {
        std::cerr<<"Missing WCX PackFilesW/DeleteFilesW exports\n";
        FreeLibrary(plugin);
        return 4;
    }
    // Match the WCX SDK AddList contract: the host enumerates relative
    // entries (including nested filenames), separated by NULs. Passing
    // only a directory entry represents mkdir, not recursive packing.
    const std::wstring operation=argv[3];
    std::wstring subpath;
    int first=5;
    if(first<argc && std::wstring(argv[first])==L"--subpath") {
        if(operation!=L"pack" || first+2>=argc) {
            std::cerr<<"--subpath requires pack, a target, and an entry\n";
            FreeLibrary(plugin);
            return 6;
        }
        subpath=argv[first+1];
        first+=2;
    }
    std::wstring names;
    const int count=first==argc?1:argc-first;
    for(int i=0;i<count;++i) {
        std::wstring wanted=first==argc?L"EDIT.TXT":argv[first+i];
        // The runner does not interpret DeleteList wildcards. Permit
        // only the exact TC directory transport suffix, and pass the
        // original (including the suffix) to the WCX export.
        auto checked=wanted;
        if(operation==L"delete") {
            if(checked.ends_with(L"\\*.*") || checked.ends_with(L"/*.*"))
                checked.resize(checked.size()-4);
            else if(checked.ends_with(L"\\*") || checked.ends_with(L"/*"))
                checked.resize(checked.size()-2);
        }
        if(checked.empty() || checked.front()==L'\\' ||
           checked.front()==L'/' ||
           checked.find_first_of(L":*?<>|")!=std::wstring::npos) {
            std::cerr<<"Invalid fixture entry name\n";
            FreeLibrary(plugin);
            return 6;
        }
        names+=wanted;
        names.push_back(L'\0');
    }
    names.push_back(L'\0');
    int rc=0;
    if(operation==L"pack")
        rc=pack(argv[2],subpath.data(),argv[4],names.data(),0);
    else if(operation==L"delete")
        rc=erase(argv[2],names.data());
    else {
        std::cerr<<"Unknown edit operation\n";
        FreeLibrary(plugin);
        return 5;
    }
    std::cout<<rc<<"\n";
    FreeLibrary(plugin);
    return 0;
}
#endif
