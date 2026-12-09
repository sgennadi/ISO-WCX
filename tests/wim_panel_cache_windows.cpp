// Real WIMGAPI panel-cache regression. No mounted image or external helper.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "iso_wcx/wim_archive.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
namespace fs=std::filesystem;
using iso_wcx::WimArchive;
using Phase=iso_wcx::ArchiveOpenStatus::Phase;
void require(bool ok,const char* reason) {
    if(!ok)throw std::runtime_error(reason);
}
template<class T>T bind(HMODULE dll,const char* name) {
    auto p=GetProcAddress(dll,name);
    require(p!=nullptr,name);
    return reinterpret_cast<T>(p);
}
struct Library {
    HMODULE dll=LoadLibraryExW(L"wimgapi.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    ~Library(){if(dll)FreeLibrary(dll);}
};
using Close=BOOL(WINAPI*)(HANDLE);
struct Handle {
    HANDLE value;
    Close close;
    ~Handle(){if(value && value!=INVALID_HANDLE_VALUE)close(value);}
};
void capture(const fs::path& root,const fs::path& archive,const wchar_t* name) {
    const auto input=root/archive.stem();
    fs::create_directory(input);
    {
        std::ofstream file(input/name,std::ios::binary);
        file<<"panel-cache fixture";
        require(bool(file),"write fixture file");
    }
    Library api;
    require(api.dll!=nullptr,"load WIMGAPI");
    const auto create=bind<HANDLE(WINAPI*)(PCWSTR,DWORD,DWORD,DWORD,DWORD,PDWORD)>(api.dll,"WIMCreateFile");
    const auto close=bind<Close>(api.dll,"WIMCloseHandle");
    const auto temp=bind<BOOL(WINAPI*)(HANDLE,PCWSTR)>(api.dll,"WIMSetTemporaryPath");
    const auto add=bind<HANDLE(WINAPI*)(HANDLE,PCWSTR,DWORD)>(api.dll,"WIMCaptureImage");
    DWORD result=0;
    Handle w{create(archive.c_str(),GENERIC_READ|GENERIC_WRITE,CREATE_NEW,0,0,&result),close};
    require(w.value && w.value!=INVALID_HANDLE_VALUE,"create WIM");
    require(temp(w.value,root.c_str())!=0,"set WIM temp");
    Handle image{add(w.value,input.c_str(),0),close};
    require(image.value && image.value!=INVALID_HANDLE_VALUE,"capture WIM");
}
bool has(const WimArchive& image,const std::string& path) {
    return std::any_of(image.items().begin(),image.items().end(),
        [&](const auto& item){return item.path==path;});
}
int main() {
    const auto root=fs::temp_directory_path()/
        (L"iso-wcx-cache-"+std::to_wstring(GetCurrentProcessId())+L"-"+
         std::to_wstring(GetTickCount64()));
    try {
        fs::create_directory(root);
        const auto original=root/L"original.wim";
        const auto replacement=root/L"replacement.wim";
        capture(root,original,L"FIRST.TXT");
        capture(root,replacement,L"OTHER.TXT");
        bool scanned=false;
        auto scan=[&](const iso_wcx::ArchiveOpenStatus& status){
            if(status.phase==Phase::enumerating)scanned=true;
            return true;
        };
        {
            WimArchive first(original,0,scan,true);
            require(scanned && has(first,"image1/FIRST.TXT"),"cold cache scan failed");
        }
        scanned=false;
        WimArchive cached(original,0,scan,true);
        require(!scanned && has(cached,"image1/FIRST.TXT"),"warm cache did not avoid enumeration");
        // Extraction from a cache hit must use valid lazy native handles.
        std::string readback;
        for(std::size_t i=0;i<cached.items().size();++i) {
            if(cached.items()[i].path=="image1/FIRST.TXT")
                require(cached.read(i,[&](const std::uint8_t* p,std::size_t n){
                    readback.append(reinterpret_cast<const char*>(p),n);return true;
                }),"cached extraction cancelled");
        }
        require(readback=="panel-cache fixture","cache-hit extraction differs");
        cached.release_handles_for_edit();

        // A thread impersonation token must never reuse names cached by
        // the process identity, even if the token happens to have the
        // same user and read permissions. Revert before any later test.
        HANDLE process_token=nullptr,thread_token=nullptr;
        require(OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY|TOKEN_DUPLICATE,
                                 &process_token)!=0,"open process token");
        const BOOL duplicated=DuplicateToken(process_token,SecurityImpersonation,
                                              &thread_token);
        CloseHandle(process_token);
        require(duplicated!=0,"duplicate impersonation token");
        struct RevertGuard {
            HANDLE token;
            ~RevertGuard(){RevertToSelf();CloseHandle(token);}
        };
        {
            RevertGuard revert{thread_token};
            require(SetThreadToken(nullptr,thread_token)!=0,"set impersonation token");
            scanned=false;
            WimArchive impersonated(original,0,scan,true);
            require(scanned && has(impersonated,"image1/FIRST.TXT"),
                    "impersonated thread reused process metadata cache");
        }
        scanned=false;
        {
            WimArchive normal(original,0,scan,true);
            require(!scanned && has(normal,"image1/FIRST.TXT"),
                    "impersonated open polluted process cache");
        }

        bool cancelled=false;
        try {
            WimArchive abort(original,0,[](const auto& status){
                return status.phase!=Phase::complete;
            },true);
        }catch(const iso_wcx::ArchiveOpenCancelled&){cancelled=true;}
        require(cancelled,"cached open ignored cancellation");
        scanned=false;
        {
            WimArchive independent(original,0,scan);
            require(scanned,"independent verification reused panel cache");
        }
        // Replace the pathname with a different archive. No cached handles
        // may block the rename; old cached paths must not extract new bytes.
        require(MoveFileExW(replacement.c_str(),original.c_str(),
            MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0,
            "cached panel blocked archive replacement");
        bool stale=false;
        for(std::size_t i=0;i<cached.items().size();++i) {
            if(cached.items()[i].path!="image1/FIRST.TXT")continue;
            try{cached.read(i,[](const std::uint8_t*,std::size_t){return true;});}
            catch(const std::runtime_error&){stale=true;}
        }
        require(stale,"stale cached panel read replaced archive");
        scanned=false;
        {
            WimArchive updated(original,0,scan,true);
            require(scanned && has(updated,"image1/OTHER.TXT") &&
                !has(updated,"image1/FIRST.TXT"),"cache not invalidated by file replacement");
        }
        scanned=false;
        {
            WimArchive warm(original,0,scan,true);
            require(!scanned && has(warm,"image1/OTHER.TXT"),"new cache snapshot missing");
        }
        std::error_code ec;
        fs::remove_all(root,ec);
        require(!ec,"cache fixture cleanup failed");
        std::cout<<"PASS cold/warm WIM panel cache, readback, cancellation, bypass and replacement invalidation\n";
        return 0;
    }catch(const std::exception& e) {
        std::error_code ec;fs::remove_all(root,ec);
        std::cerr<<"FAIL "<<e.what()<<"\n";return 1;
    }
}
