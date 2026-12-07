// QA-only driver for the real WCX exports, not the standalone libwim probe.
// This executable is never installed or included in the plugin ZIP.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <atomic>
#include <stdexcept>
namespace fs=std::filesystem;
namespace {
using Pack=int(__stdcall*)(wchar_t*,wchar_t*,wchar_t*,wchar_t*,int);
using Erase=int(__stdcall*)(wchar_t*,wchar_t*);
using ProcessProc=int(__stdcall*)(wchar_t*,int);
using SetProgress=void(__stdcall*)(HANDLE,ProcessProc);
std::atomic<bool> fast{false},native{false},cancel{false},cancel_seen{false};
int __stdcall progress(wchar_t* text,int value) {
    if(!text || value>=0)return 1;
    const std::wstring_view label(text);
    if(label.find(L"Fast WIM:")!=label.npos)fast=true;
    if(label.find(L"Extract WIM image")!=label.npos)native=true;
    if(cancel && label.find(L"Fast WIM: update metadata")!=label.npos) {
        cancel_seen=true;
        return 0;
    }
    return 1;
}
void require(bool ok,const char* reason) {if(!ok)throw std::runtime_error(reason);}
template<class T>T symbol(HMODULE h,const char* name) {
    const auto p=GetProcAddress(h,name);
    require(p!=nullptr,name);
    return reinterpret_cast<T>(p);
}
}
int wmain(int argc,wchar_t** argv) {
    if(argc!=4)return 2;
    try {
        const auto root=fs::absolute(argv[1]), plugin=fs::absolute(argv[2]);
        const std::wstring action=argv[3];
        const bool fallback=action==L"native-add"||action==L"native-delete";
        const bool batch=action==L"batch-add"||action==L"batch-replace"||action==L"batch-delete";
        const bool multi=action==L"multi-add"||action==L"multi-replace"||
                         action==L"multi-delete"||action==L"multi-cancel";
        const bool remove=action==L"delete"||action==L"native-delete"||
                          action==L"batch-delete"||action==L"multi-delete";
        const bool abort=action==L"cancel"||action==L"multi-cancel";
        require(remove||abort||action==L"add"||action==L"replace"||
                action==L"native-add"||batch||multi,"bad fixture action");
        HMODULE dll=LoadLibraryExW(plugin.c_str(),nullptr,
                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        require(dll!=nullptr,"cannot load WCX under test");
        struct Module {HMODULE h;~Module(){FreeLibrary(h);}} module{dll};
        const auto pack=symbol<Pack>(dll,"PackFilesW");
        const auto erase=symbol<Erase>(dll,"DeleteFilesW");
        const auto set_progress=symbol<SetProgress>(dll,"SetProcessDataProcW");
        std::wstring archive=(root/L"fixture.wim").wstring(), source=root.wstring();
        std::wstring sub=L"image2";
        // WCX PackFilesW takes a file list relative to the source folder.
        // Match the same EDIT.TXT target used by independent DISM verification.
        wchar_t list[]=L"EDIT.TXT\0\0";
        wchar_t deletion[]=L"image2\\EDIT.TXT\0\0";
        wchar_t batch_list[]=L"EDIT.TXT\0EDIT2.TXT\0\0";
        wchar_t batch_deletion[]=L"image2\\EDIT.TXT\0image2\\EDIT2.TXT\0\0";
        wchar_t multi_list[]=L"image1\\EDIT.TXT\0image2\\EDIT.TXT\0\0";
        if(multi) {
            sub.clear();
            if(!remove) {
                fs::create_directories(root/L"image1");
                fs::create_directories(root/L"image2");
                fs::copy_file(root/L"payload.txt",root/L"image1"/L"EDIT.TXT",
                              fs::copy_options::overwrite_existing);
                fs::copy_file(root/L"payload2.txt",root/L"image2"/L"EDIT.TXT",
                              fs::copy_options::overwrite_existing);
            }
        }
        if(batch&&!remove)fs::copy_file(root/L"payload2.txt",root/L"EDIT2.TXT",
                                 fs::copy_options::overwrite_existing);
        if(!remove)fs::copy_file(root/L"payload.txt",root/L"EDIT.TXT",
                                 fs::copy_options::overwrite_existing);
        cancel=abort;
        set_progress(INVALID_HANDLE_VALUE,&progress);
        const auto start=GetTickCount64();
        const int rc=remove?erase(archive.data(),multi?multi_list:batch?batch_deletion:deletion):
                     pack(archive.data(),sub.data(),source.data(),multi?multi_list:batch?batch_list:list,0);
        const auto elapsed=GetTickCount64()-start;
        set_progress(INVALID_HANDLE_VALUE,nullptr);
        std::cout<<"WCX rc="<<rc<<" fast="<<fast.load()<<" native="<<native.load()
            <<" cancel_seen="<<cancel_seen.load()<<" ms="<<elapsed<<std::endl;
        require(abort?rc==21:rc==0,"unexpected WCX operation result");
        require(fallback?(!fast&&native):(fast&&!native),
                "unexpected engine; silent fallback cannot pass fast-path QA");
        if(abort)require(cancel_seen,"fast-path cancellation not exercised");
        std::cout<<"PASS WCX direct/fallback dispatch"<<std::endl;
        return 0;
    }catch(const std::exception& e) {
        std::cerr<<"FAIL "<<e.what()<<std::endl;
        return 1;
    }
}
