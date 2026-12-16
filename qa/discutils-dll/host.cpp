#include <windows.h>
#include "discutils_native.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <string>
#include <chrono>

namespace fs=std::filesystem;
constexpr uint64_t MiB=1024*1024;
void require(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }
template<class T> T symbol(HMODULE dll, const char* name) {
    auto p=GetProcAddress(dll,name);
    require(p!=nullptr,name);
    return reinterpret_cast<T>(p);
}
struct Api {
    du_abi_version_fn version;
    du_open_read_fn open;
    du_geometry_fn geometry;
    du_read_fn read;
    du_close_fn close;
    int32_t openPath(const fs::path& path,uint64_t* id) const {
        static_assert(sizeof(wchar_t)==sizeof(uint16_t));
        auto s=fs::absolute(path).wstring();
        return open(reinterpret_cast<const uint16_t*>(s.data()),static_cast<uint32_t>(s.size()),id);
    }
};
void verify(const Api& api, const fs::path& image,const fs::path& raw,uint32_t expectedSector) {
    const auto start=std::chrono::steady_clock::now();
    uint64_t id=0,cap=0;
    uint32_t sector=0;
    require(api.openPath(image,&id)==DU_OK && id!=0,"open");
    require(api.geometry(id,&cap,&sector)==DU_OK && sector==expectedSector,"geometry");
    require(cap==(expectedSector==4096 ? 128*MiB : 64*MiB),"capacity");
    std::ifstream input;
    if (!raw.empty()) {
        input.open(raw,std::ios::binary);
        require(static_cast<bool>(input),"reference open");
    }
    std::vector<uint8_t> got(MiB),want(MiB);
    for(uint64_t offset=0;offset<cap;offset+=MiB) {
        require(api.read(id,offset,got.data(),static_cast<uint32_t>(got.size()))==DU_OK,"read");
        if (!raw.empty()) {
            require(static_cast<bool>(input.read(reinterpret_cast<char*>(want.data()),want.size())),"short reference");
        } else {
            for(size_t i=0;i<want.size();++i) {
                auto at=offset+i;
                want[i]=at>=4089 && at<4108 ? 0x41 :
                    at<8192 ? 0x27 :
                    at>=32*MiB-137 && at<32*MiB-137+8192 ? 0xa5 :
                    at>=cap-4096 ? 0x69 : 0;
            }
        }
        auto mismatch=std::mismatch(got.begin(),got.end(),want.begin());
        if(mismatch.first!=got.end()) throw std::runtime_error("byte mismatch at "+std::to_string(offset+(mismatch.first-got.begin())));
    }
    if (!raw.empty()) require(input.peek()==std::char_traits<char>::eof() && !input.bad(),"reference tail");
    require(api.read(id,cap-1,got.data(),2)==DU_RANGE,"end bounds");
    require(api.read(id,UINT64_MAX,got.data(),1)==DU_RANGE,"overflow bounds");
    require(api.read(id,cap,nullptr,0)==DU_OK,"zero at EOF");
    require(api.read(id,0,nullptr,1)==DU_INVALID,"null buffer");
    require(api.read(id,0,got.data(),16*MiB+1)==DU_INVALID,"oversized request");
    require(api.close(id)==DU_OK,"close");
    require(api.close(id)==DU_UNKNOWN_HANDLE && api.read(id,0,got.data(),1)==DU_UNKNOWN_HANDLE,"stale token");
    uint64_t reopened=0;
    require(api.openPath(image,&reopened)==DU_OK && reopened!=id,"reopen");
    require(api.read(reopened,cap-1,got.data(),1)==DU_OK && got[0]==want.back(),"last byte on reopen");
    require(api.close(reopened)==DU_OK,"close reopened");
    std::cout<<"PASS "<<cap<<" logical bytes, sector="<<sector<<" ms="
             <<std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count()<<'\n';
}
int wmain(int argc,wchar_t** argv) {
    try {
        require(argc==3,"usage: HOST DLL FIXTURES");
        auto dll=LoadLibraryExW(fs::absolute(argv[1]).c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        require(dll!=nullptr,"LoadLibraryExW");
        Api api{symbol<du_abi_version_fn>(dll,"du_abi_version"),symbol<du_open_read_fn>(dll,"du_open_read"),
            symbol<du_geometry_fn>(dll,"du_geometry"),symbol<du_read_fn>(dll,"du_read"),symbol<du_close_fn>(dll,"du_close")};
        require(api.version()==1,"ABI version");
        std::cout<<"Native host architecture "<<sizeof(void*)*8<<"-bit\n";
        fs::path root=argv[2];
        for(auto mode:{L"fixed",L"dynamic"}) {
            auto stem=std::wstring(L"vhdx-")+mode;
            verify(api,root/(stem+L".vhdx"),root/(stem+L".raw"),512);
            verify(api,root/(std::wstring(L"4kn-")+mode+L".vhdx"),{},4096);
        }
        auto unicode=root/L"\u0414\u0438\u0441\u043a-\u05d1\u05d3\u05d9\u05e7\u05d4.vhdx";
        fs::copy_file(root/L"vhdx-dynamic.vhdx",unicode);
        verify(api,unicode,root/L"vhdx-dynamic.raw",512);
        fs::remove(unicode); // proves the image handle was released
        auto child=root/L"child-refusal.vhdx";
        fs::copy_file(root/L"child.avhdx",child);
        uint64_t id=42;
        require(api.openPath(child,&id)==DU_UNSUPPORTED && id==0,"parent refusal");
        fs::remove(child);
        auto bad=root/L"invalid.vhdx";
        { std::ofstream out(bad,std::ios::binary); out<<"not a virtual disk"; }
        require(api.openPath(bad,&id)==DU_IO && id==0,"malformed refusal");
        fs::remove(bad);
        require(api.openPath(root/L"missing.vhdx",&id)!=DU_OK && id==0,"missing image");
        // Deliberately do not call FreeLibrary: Native AOT is process-lifetime.
        std::cout<<"PASS native DLL export, Unicode, bounds, stale handle, parent and malformed refusal\n";
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"FAIL "<<e.what()<<" (Win32 error "<<GetLastError()<<")\n";
        return 1;
    }
}
