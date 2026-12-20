#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "iso_wcx/discutils_wcx_plan.hpp"
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs=std::filesystem;
using namespace iso_wcx;
using namespace iso_wcx::discutils;
namespace {
using Pack=int (__stdcall*)(wchar_t*,wchar_t*,wchar_t*,wchar_t*,int);
using Delete=int (__stdcall*)(wchar_t*,wchar_t*);
using Progress=int (__stdcall*)(wchar_t*,int);
using SetProgress=void (__stdcall*)(HANDLE,Progress);
void require(bool value,const char* reason) {
    if(!value) throw std::runtime_error(reason);
}
template<class T> T symbol(HMODULE module,const char* name) {
    auto p=reinterpret_cast<T>(GetProcAddress(module,name));
    require(p!=nullptr,"WCX export missing");
    return p;
}
std::wstring list(std::initializer_list<const wchar_t*> paths) {
    std::wstring result;
    for(auto* path:paths) {result+=path;result.push_back(L'\0');}
    result.push_back(L'\0');
    return result;
}
bool identical(const fs::path& a,const fs::path& b) {
    if(fs::file_size(a)!=fs::file_size(b)) return false;
    std::ifstream x(a,std::ios::binary),y(b,std::ios::binary);
    std::array<char,65536> left{},right{};
    while(x&&y) {
        x.read(left.data(),left.size());y.read(right.data(),right.size());
        const auto n=x.gcount();
        if(n!=y.gcount()||!std::equal(left.begin(),left.begin()+n,right.begin())) return false;
    }
    return x.eof()&&y.eof()&&!x.bad()&&!y.bad();
}
std::vector<fs::path> backups(const fs::path& image) {
    std::vector<fs::path> result;
    const auto prefix=image.filename().wstring()+L".iso-wcx-";
    for(const auto& entry:fs::directory_iterator(image.parent_path())) {
        const auto name=entry.path().filename().wstring();
        if(name.starts_with(prefix)&&name.ends_with(L".backup.vhdx")) result.push_back(entry.path());
        require(!name.ends_with(L".stage.vhdx"),"unexpected retained stage");
    }
    return result;
}
unsigned progress_calls=0;
int __stdcall cancel_after_first(wchar_t*,int) {return ++progress_calls<2?1:0;}
int __stdcall continue_edit(wchar_t*,int) {++progress_calls;return 1;}
void exercise(Pack pack,Delete erase,SetProgress set_progress,const fs::path& work,
              const fs::path& fixture) {
    const auto image=work/fixture.filename(),payload=work/L"NEW.TXT";
    require(fs::copy_file(fixture,image),"fixture clone failed");
    auto image_arg=image.wstring(),source_arg=work.wstring();
    std::wstring partition=L"partition1",subdir=L"partition1\\NEW_DIR";
    auto mkdir=list({L"NEW_DIR"}),file=list({L"NEW.TXT"});
    auto delete_both=list({L"partition1\\NEW_DIR\\NEW.TXT",L"partition1\\NEW_DIR\\*.*"});
    auto delete_nonempty=list({L"partition1\\NEW_DIR\\*.*"});
    {
        std::ofstream out(payload,std::ios::binary);
        out<<"actual WCX exported F5 payload";
        out.close();require(bool(out),"write payload");
    }
    const auto mkdir_plan=plan_vhdx_wcx_edit(image,{{"partition1/NEW_DIR",{},false,true}});
    set_progress(INVALID_HANDLE_VALUE,continue_edit);
    HANDLE lock=CreateFileW(image.c_str(),GENERIC_READ,FILE_SHARE_READ,
        nullptr,OPEN_EXISTING,0,nullptr);
    require(lock!=INVALID_HANDLE_VALUE,"lock source fixture");
    const auto blocked=pack(image_arg.data(),partition.data(),source_arg.data(),mkdir.data(),0);
    CloseHandle(lock);
    require(blocked!=0&&identical(image,fixture)&&backups(image).empty(),"open source must remain unchanged");
    set_progress(INVALID_HANDLE_VALUE,cancel_after_first);
    progress_calls=0;
    const auto stopped=pack(image_arg.data(),partition.data(),source_arg.data(),mkdir.data(),0);
    require(stopped==21&&progress_calls>=2&&identical(image,fixture)&&backups(image).empty(),
        "WCX cancellation failed");
    set_progress(INVALID_HANDLE_VALUE,continue_edit);
    progress_calls=0;
    require(pack(image_arg.data(),partition.data(),source_arg.data(),mkdir.data(),0)==0,"WCX F7 failed");
    require(progress_calls>0&&verify_vhdx_wcx_stage(image,mkdir_plan),"F7 readback");
    const auto first=backups(image);
    require(first.size()==1&&identical(first.front(),fixture),"F7 backup differs");
    const auto pack_plan=plan_vhdx_wcx_edit(image,{{"partition1/NEW_DIR/NEW.TXT",payload}});
    require(pack(image_arg.data(),subdir.data(),source_arg.data(),file.data(),0)==0,"WCX F5 failed");
    require(verify_vhdx_wcx_stage(image,pack_plan)&&backups(image).size()==2,"F5 readback");
    require(erase(image_arg.data(),delete_nonempty.data())!=0&&
        verify_vhdx_wcx_stage(image,pack_plan)&&backups(image).size()==2,
        "recursive nonempty deletion must be refused");
    const auto delete_plan=plan_vhdx_wcx_edit(image,{
        {"partition1/NEW_DIR/NEW.TXT",{},true,false},
        {"partition1/NEW_DIR",{},true,true}});
    require(erase(image_arg.data(),delete_both.data())==0,"WCX Delete failed");
    require(verify_vhdx_wcx_stage(image,delete_plan)&&backups(image).size()==3,"Delete readback");
    require(identical(first.front(),fixture),"original backup changed");
    set_progress(INVALID_HANDLE_VALUE,nullptr);
    std::cout<<"PASS exported PackFilesW F5/F7, DeleteFilesW, locks and cancel: "
        <<fixture.filename().string()<<std::endl;
}
}
int wmain(int argc,wchar_t** argv) {
    try {
        require(argc==3,"usage: wcx-dispatch-test WCX FIXTURES");
        const auto plugin=fs::canonical(argv[1]),root=fs::canonical(argv[2]);
        HMODULE module=LoadLibraryExW(plugin.c_str(),nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        require(module!=nullptr,"load experimental WCX");
        const auto pack=symbol<Pack>(module,"PackFilesW");
        const auto erase=symbol<Delete>(module,"DeleteFilesW");
        const auto set_progress=symbol<SetProgress>(module,"SetProcessDataProcW");
        const auto work=root/L"wcx-dispatch-fixtures";
        require(fs::create_directory(work),"create work folder");
        require(fs::create_directory(work/L"NEW_DIR"),"create empty F7 host directory");
        exercise(pack,erase,set_progress,work,root/L"fat16.vhdx");
        exercise(pack,erase,set_progress,work,root/L"ntfs-gpt.vhdx");
        fs::remove_all(work);
        std::cout<<"PASS actual WCX DLL dispatch "<<sizeof(void*)*8<<"-bit"<<std::endl;
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
