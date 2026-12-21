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
#include <string_view>
#include <vector>

namespace fs=std::filesystem;
using namespace iso_wcx;
using namespace iso_wcx::discutils;
namespace {
using Pack=int (__stdcall*)(wchar_t*,wchar_t*,wchar_t*,wchar_t*,int);
using Delete=int (__stdcall*)(wchar_t*,wchar_t*);
using Progress=int (__stdcall*)(wchar_t*,int);
using SetProgress=void (__stdcall*)(HANDLE,Progress);
struct OpenW {wchar_t* ArcName;int OpenMode,OpenResult;wchar_t* CmtBuf;int CmtBufSize,CmtSize,CmtState;};
struct HeaderExW {wchar_t ArcName[1024],FileName[1024];int Flags;unsigned int PackSize,PackSizeHigh,UnpSize,UnpSizeHigh;int HostOS,FileCRC,FileTime,UnpVer,Method,FileAttr;char* CmtBuf;int CmtBufSize,CmtSize,CmtState;char Reserved[1024];};
using Open=HANDLE (__stdcall*)(OpenW*);
using ReadHeader=int (__stdcall*)(HANDLE,HeaderExW*);
using Process=int (__stdcall*)(HANDLE,int,wchar_t*,wchar_t*);
using Close=int (__stdcall*)(HANDLE);
struct Host {
    Pack pack;
    Delete erase;
    SetProgress set_progress;
    Open open;
    ReadHeader header;
    Process process;
    Close close;
};
void require(bool value,const char* reason) {
    if(!value) throw std::runtime_error(reason);
}
template<class T> T symbol(HMODULE module,const char* name) {
    auto p=reinterpret_cast<T>(GetProcAddress(module,name));
    require(p!=nullptr,"WCX export missing");
    return p;
}
struct Panel {
    const Host& host;
    HANDLE handle=nullptr;
    Panel(const Host& h,const fs::path& image):host(h) {
        auto name=image.wstring();
        OpenW request{name.data(),1,0,nullptr,0,0,0};
        handle=host.open(&request);
        if(!handle||request.OpenResult!=0) {
            if(handle)host.close(handle);
            throw std::runtime_error("OpenArchiveW failed");
        }
    }
    ~Panel(){if(handle)host.close(handle);}
    Panel(const Panel&)=delete;
    Panel& operator=(const Panel&)=delete;
    bool contains(std::wstring_view name) {
        HeaderExW entry{};
        for(;;) {
            const auto rc=host.header(handle,&entry);
            if(rc==10)return false;
            require(rc==0,"read reopened panel");
            if(name==entry.FileName)return true;
            require(host.process(handle,0,nullptr,nullptr)==0,"skip entry");
        }
    }
    void require_stale() {
        HeaderExW entry{};
        require(host.header(handle,&entry)==13,"old panel still enumerates");
        require(host.process(handle,1,nullptr,nullptr)==13,"old panel still extracts");
    }
};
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
// During an extraction callback, issue F7 against the same image. The
// adapter must refuse without invalidating any active/idle panel or deadlocking.
struct BusyEdit {
    const Host* host;
    std::wstring* image;
    std::wstring* partition;
    std::wstring* source;
    std::wstring* mkdir;
    int result=-1;
};
BusyEdit* busy_edit=nullptr;
int __stdcall edit_while_reading(wchar_t*,int) {
    if(busy_edit&&busy_edit->result==-1) {
        busy_edit->result=busy_edit->host->pack(busy_edit->image->data(),
            busy_edit->partition->data(),busy_edit->source->data(),
            busy_edit->mkdir->data(),0);
    }
    return 1;
}
void exercise(const Host& host,const fs::path& work,
              const fs::path& fixture) {
    const auto pack=host.pack;
    const auto erase=host.erase;
    const auto set_progress=host.set_progress;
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
    {
        Panel idle(host,image),reading(host,image);
        HeaderExW entry{};
        for(;;) {
            require(host.header(reading.handle,&entry)==0,"no data file in VHDX fixture");
            if((entry.FileAttr&0x10)==0&&(entry.UnpSize||entry.UnpSizeHigh))break;
            require(host.process(reading.handle,0,nullptr,nullptr)==0,"skip before busy test");
        }
        BusyEdit attempt{&host,&image_arg,&partition,&source_arg,&mkdir};
        busy_edit=&attempt;
        host.set_progress(reading.handle,edit_while_reading);
        const auto read_result=host.process(reading.handle,1,nullptr,nullptr);
        busy_edit=nullptr;
        require(read_result==0&&attempt.result==24,"edit during read must fail without disrupting extraction");
        require(host.header(idle.handle,&entry)==0,"refusal invalidated idle panel");
        require(identical(image,fixture)&&backups(image).empty(),"busy edit modified source");
    }
    set_progress(INVALID_HANDLE_VALUE,cancel_after_first);
    progress_calls=0;
    const auto stopped=pack(image_arg.data(),partition.data(),source_arg.data(),mkdir.data(),0);
    require(stopped==21&&progress_calls>=2&&identical(image,fixture)&&backups(image).empty(),
        "WCX cancellation failed");
    set_progress(INVALID_HANDLE_VALUE,continue_edit);
    progress_calls=0;
    {
        Panel left(host,image),right(host,image);
        HeaderExW entry{};
        require(host.header(left.handle,&entry)==0&&host.header(right.handle,&entry)==0,"two open panels");
        require(pack(image_arg.data(),partition.data(),source_arg.data(),mkdir.data(),0)==0,"WCX F7 with two open panels failed");
        left.require_stale();
        right.require_stale();
    }
    {
        Panel reopened(host,image);
        require(reopened.contains(L"partition1\\NEW_DIR"),"new directory missing after reopen");
    }
    require(progress_calls>0&&verify_vhdx_wcx_stage(image,mkdir_plan),"F7 readback");
    const auto first=backups(image);
    require(first.size()==1&&identical(first.front(),fixture),"F7 backup differs");
    const auto pack_plan=plan_vhdx_wcx_edit(image,{{"partition1/NEW_DIR/NEW.TXT",payload}});
    {
        Panel panel(host,image);
        require(pack(image_arg.data(),subdir.data(),source_arg.data(),file.data(),0)==0,"WCX F5 with open panel failed");
        panel.require_stale();
    }
    {
        Panel reopened(host,image);
        require(reopened.contains(L"partition1\\NEW_DIR\\NEW.TXT"),"new file missing after reopen");
    }
    require(verify_vhdx_wcx_stage(image,pack_plan)&&backups(image).size()==2,"F5 readback");
    require(erase(image_arg.data(),delete_nonempty.data())!=0&&
        verify_vhdx_wcx_stage(image,pack_plan)&&backups(image).size()==2,
        "recursive nonempty deletion must be refused");
    const auto delete_plan=plan_vhdx_wcx_edit(image,{
        {"partition1/NEW_DIR/NEW.TXT",{},true,false},
        {"partition1/NEW_DIR",{},true,true}});
    {
        Panel panel(host,image);
        require(erase(image_arg.data(),delete_both.data())==0,"WCX Delete with open panel failed");
        panel.require_stale();
    }
    {
        Panel reopened(host,image);
        require(!reopened.contains(L"partition1\\NEW_DIR"),"deleted directory remains after reopen");
    }
    require(verify_vhdx_wcx_stage(image,delete_plan)&&backups(image).size()==3,"Delete readback");
    require(identical(first.front(),fixture),"original backup changed");
    set_progress(INVALID_HANDLE_VALUE,nullptr);
    std::cout<<"PASS exported PackFilesW F5/F7, DeleteFilesW, open/stale panels, busy read, locks and cancel: "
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
        const Host host{
            symbol<Pack>(module,"PackFilesW"),
            symbol<Delete>(module,"DeleteFilesW"),
            symbol<SetProgress>(module,"SetProcessDataProcW"),
            symbol<Open>(module,"OpenArchiveW"),
            symbol<ReadHeader>(module,"ReadHeaderExW"),
            symbol<Process>(module,"ProcessFileW"),
            symbol<Close>(module,"CloseArchive")
        };
        const auto work=root/L"wcx-dispatch-fixtures";
        require(fs::create_directory(work),"create work folder");
        require(fs::create_directory(work/L"NEW_DIR"),"create empty F7 host directory");
        exercise(host,work,root/L"fat16.vhdx");
        exercise(host,work,root/L"ntfs-gpt.vhdx");
        fs::remove_all(work);
        std::cout<<"PASS actual WCX DLL dispatch "<<sizeof(void*)*8<<"-bit"<<std::endl;
        return 0;
    } catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
}
