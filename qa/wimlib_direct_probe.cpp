// Experimental direct-WIM update probe. Test-only; never installed in TC.
// Upstream ABI comes from the exact pinned release header, not hand-written
// struct declarations. The verified DLL is loaded from an explicit path.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wimlib.h>
#include "iso_wcx/edit_transaction.hpp"
#include "iso_wcx/wim_parts.hpp"
#include "iso_wcx/wim_edit_preflight.hpp"
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <filesystem>

namespace fs=std::filesystem;
namespace {
using namespace iso_wcx;
using Clock=std::chrono::steady_clock;
void require(bool value,const char* label) {
    if(!value)throw std::runtime_error(label);
}
void check(int rc,const char* step) {
    if(rc)throw std::runtime_error(std::string(step)+" wimlib error "+std::to_string(rc));
}
struct Module {
    HMODULE h;
    explicit Module(const fs::path& path):h(LoadLibraryExW(path.c_str(),nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        require(h!=nullptr,"verified wimlib DLL unavailable");
    }
    ~Module(){FreeLibrary(h);}
    template<class T>T get(const char* name) {
        const auto p=GetProcAddress(h,name);
        require(p!=nullptr,name);
        return reinterpret_cast<T>(p);
    }
};
struct Api {
    Module dll;
    decltype(&wimlib_global_init) init;
    decltype(&wimlib_global_cleanup) cleanup;
    decltype(&wimlib_open_wim) open;
    decltype(&wimlib_free) free_wim;
    decltype(&wimlib_update_image) update;
    decltype(&wimlib_overwrite) overwrite;
    decltype(&wimlib_register_progress_function) progress;
    decltype(&wimlib_get_wim_info) info;
    explicit Api(const fs::path& path):dll(path),
        init(dll.get<decltype(init)>("wimlib_global_init")),
        cleanup(dll.get<decltype(cleanup)>("wimlib_global_cleanup")),
        open(dll.get<decltype(open)>("wimlib_open_wim")),
        free_wim(dll.get<decltype(free_wim)>("wimlib_free")),
        update(dll.get<decltype(update)>("wimlib_update_image")),
        overwrite(dll.get<decltype(overwrite)>("wimlib_overwrite")),
        progress(dll.get<decltype(progress)>("wimlib_register_progress_function")),
        info(dll.get<decltype(info)>("wimlib_get_wim_info")) {
        check(init(0),"global init");
    }
    ~Api(){cleanup();}
};
struct Wim {
    Api& api;
    WIMStruct* p=nullptr;
    Wim(Api& api,const fs::path& image,int flags):api(api) {
        check(api.open(image.c_str(),flags,&p),"open");
        require(p!=nullptr,"missing WIM");
    }
    ~Wim(){if(p)api.free_wim(p);}
};
struct Progress {
    bool cancel=false;
    unsigned calls=0;
    static enum wimlib_progress_status callback(enum wimlib_progress_msg,
            union wimlib_progress_info*,void* context) noexcept {
        auto& self=*static_cast<Progress*>(context);
        ++self.calls;
        return self.cancel?WIMLIB_PROGRESS_STATUS_ABORT:WIMLIB_PROGRESS_STATUS_CONTINUE;
    }
};
void timing(const char* phase,Clock::time_point start) {
    std::cout<<"PERF "<<phase<<" ms="
        <<std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now()-start).count()
        <<std::endl;
}
void probe(Api& api,const fs::path& root,const std::wstring& operation) {
    // Fixed fixture names, fixed index and fixed target. This is deliberately
    // not a general archive-edit CLI or an enabled production WCX backend.
    const auto image=root/L"fixture.wim", source=root/L"payload.txt";
    wim_detail::Header hdr;
    require(wim_detail::read_header(image,hdr),"invalid WIM header");
    wim_detail::validate(hdr);
    require(hdr.total==1 && wim_detail::u32(hdr,44)==2 &&
        !(wim_detail::u32(hdr,16)&(0x4u|0x8u|0x10u|0x20u|0x80000u)),
        "unsupported test WIM");
    auto native=LoadLibraryExW(L"wimgapi.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    require(native!=nullptr,"native WIM preflight unavailable");
    struct Native {HMODULE h;~Native(){FreeLibrary(h);}} native_scope{native};
    wim_preflight::ImageLease lease(image,root/L"locks");
    wim_preflight::reject_registered_mounts(native,image);
    const auto total=Clock::now();
    EditTransaction tx(image);
    auto start=Clock::now();
    require(CopyFileW(image.c_str(),tx.output.c_str(),TRUE)!=0,"copy stage");
    timing("stage-copy",start);
    tx.assert_source_unchanged();
    Progress callback;
    callback.cancel=operation==L"cancel";
    {
        Wim w(api,tx.output,WIMLIB_OPEN_FLAG_ERROR_IF_SPLIT|
            WIMLIB_OPEN_FLAG_WRITE_ACCESS);
        struct wimlib_wim_info before{};
        check(api.info(w.p,&before),"read WIM info");
        require(before.image_count==2,"wrong image count");
        api.progress(w.p,&Progress::callback,&callback);
        struct wimlib_update_command command{};
        std::wstring target=L"\\EDIT.TXT";
        std::wstring local=source.wstring();
        if(operation==L"delete") {
            command.op=WIMLIB_UPDATE_OP_DELETE;
            command.delete_.wim_path=target.data();
            command.delete_.delete_flags=0;
        } else {
            require(fs::is_regular_file(fs::symlink_status(source)),
                "missing fixture input");
            command.op=WIMLIB_UPDATE_OP_ADD;
            command.add.fs_source_path=local.data();
            command.add.wim_target_path=target.data();
            command.add.config_file=nullptr;
            command.add.add_flags=WIMLIB_ADD_FLAG_STRICT_ACLS;
        }
        start=Clock::now();
        const int changed=api.update(w.p,2,&command,1,WIMLIB_UPDATE_FLAG_SEND_PROGRESS);
        timing("direct-update",start);
        if(callback.cancel) {
            require(callback.calls>0 && changed==WIMLIB_ERR_ABORTED_BY_PROGRESS,
                "cancel not observed by libwim");
            throw EditCancelled();
        }
        check(changed,"update");
        start=Clock::now();
        // Do not drop an existing integrity table, enable unsafe compaction,
        // rebuild/recompress the archive, or write through the source image.
        check(api.overwrite(w.p,0,0),"append overwrite");
        timing("overwrite",start);
    }
    start=Clock::now();
    {
        Wim w(api,tx.output,WIMLIB_OPEN_FLAG_ERROR_IF_SPLIT);
        struct wimlib_wim_info result{};
        check(api.info(w.p,&result),"reopen stage");
        require(result.image_count==2 &&
            result.boot_index==wim_detail::u32(hdr,120),"index or boot change");
    }
    timing("reopen",start);
    // Independent DISM readback follows in the QA script. Do not commit a
    // cancelled stage; the existing transaction verifies source identity.
    wim_preflight::reject_registered_mounts(native,image);
    start=Clock::now();
    tx.commit({});
    timing("flush-and-commit",start);
    timing("total",total);
    std::cout<<"PASS DIRECT UPDATE callbacks="<<callback.calls<<std::endl;
}
}
int wmain(int argc,wchar_t** argv) {
    if(argc!=4)return 2;
    try {
        const auto root=fs::absolute(argv[1]);
        const std::wstring operation=argv[3];
        require(operation==L"add"||operation==L"replace"||
                operation==L"delete"||operation==L"cancel","invalid test action");
        Api api(fs::absolute(argv[2]));
        try {
            probe(api,root,operation);
            require(operation!=L"cancel","cancel unexpectedly committed");
        }catch(const iso_wcx::EditCancelled&) {
            require(operation==L"cancel","unexpected cancellation");
            std::cout<<"PASS CANCELLED PRIVATE STAGE"<<std::endl;
        }
        require(!iso_wcx::cleanup_diagnostics::take().present,"scratch cleanup failure");
        return 0;
    }catch(const std::exception& e) {
        std::cerr<<"FAIL "<<e.what()<<std::endl;
        return 1;
    }
}
