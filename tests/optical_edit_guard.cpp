// Format-agnostic protected byte-range regression (Windows/Linux, no
// external tools, no Total Commander). No source files are modified.
#include "iso_wcx/optical_edit_guard.hpp"
#include "iso_wcx/image_stage_clone.hpp"
#include <chrono>
#include <thread>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <RestartManager.h>
#ifdef _MSC_VER
#pragma comment(lib, "Rstrtmgr.lib")
#endif
#endif

namespace fs=std::filesystem;

void require(bool good,const char* reason) {
    if(!good)throw std::runtime_error(reason);
}
void put(const fs::path& path,const std::string& content) {
    std::ofstream out(path,std::ios::binary|std::ios::trunc);
    out.write(content.data(),static_cast<std::streamsize>(content.size()));
    require(bool(out),"cannot write optical fixture");
    out.close();
    require(bool(out),"cannot close optical fixture");
}
#ifdef _WIN32
static void probe_exclusive(const fs::path& path,const char* phase) {
    const HANDLE handle=CreateFileW(path.c_str(),GENERIC_READ,0,nullptr,
                                    OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    const DWORD error=handle==INVALID_HANDLE_VALUE?GetLastError():ERROR_SUCCESS;
    if(handle!=INVALID_HANDLE_VALUE)CloseHandle(handle);
    std::cerr<<"OPTICAL_EXCLUSIVE_PHASE "<<phase<<" "<<path.filename().string()
             <<" error="<<error<<"\\n";
}
#else
static void probe_exclusive(const fs::path&,const char*) {}
#endif
int main() {
    const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
    const auto folder=fs::temp_directory_path()/
        ("iso-wcx-optical-guard-"+std::to_string(stamp));
    fs::create_directories(folder);
    try {
#ifdef _WIN32
        // Test the actual process default or explicit override before any
        // protected-byte operations. CI exercises both modes separately.
        wchar_t expected[2]{};
        if(GetEnvironmentVariableW(L"ISO_WCX_QA_EXPECT_ASYNC",expected,2)==1) {
            require(expected[0]==L'0'||expected[0]==L'1',"invalid expected async mode");
            require(iso_wcx::optical_async_detail::enabled()==(expected[0]==L'1'),
                    "unexpected optical async backend selection");
            std::cout<<"OPTICAL_BACKEND_POLICY "<<(expected[0]==L'1'?"async":"serial")<<"\n";
        }
#endif
        const auto original=folder/"original.iso";
        const auto staged=folder/"stage.iso";
        const std::string bytes(128*1024,'A');
        put(original,bytes);
        auto altered=bytes;
        altered[4500]='X'; // Unprotected UDF-only data
        put(staged,altered);
        probe_exclusive(original,"after-fixture-write");
        probe_exclusive(staged,"after-fixture-write");
        iso_wcx::OpticalEditGuard guard(bytes.size());
        guard.protect(0,4096);
        guard.protect(8192,2048);
        guard.protect(10240,1024); // Adjacent regions merge
        std::cerr<<"OPTICAL_ASAN_PHASE: initial verification\n"<<std::flush;
        guard.verify(original,staged);
        probe_exclusive(original,"after-first-verify");
        probe_exclusive(staged,"after-first-verify");

        // ISO9660 append-only writer grows the file, but all original boot
        // descriptor/catalog/image bytes must remain identical.
        altered=bytes+std::string(2048,'N');
        altered[4500]='X'; // unprotected original-prefix metadata
        put(staged,altered);
        probe_exclusive(original,"append verification");
        probe_exclusive(staged,"append verification");
        std::cerr<<"OPTICAL_ASAN_PHASE: append verification\n"<<std::flush;
        guard.verify_appended(original,staged);
        altered[8192]='B'; // protected boot payload within original prefix
        put(staged,altered);
        bool append_refused=false;
        try{guard.verify_appended(original,staged);}
        catch(const iso_wcx::EditUnsupported&){append_refused=true;}
        probe_exclusive(original,"boot mutation refusal");
        probe_exclusive(staged,"boot mutation refusal");
        std::cerr<<"OPTICAL_ASAN_PHASE: boot mutation refusal\n"<<std::flush;
        require(append_refused,"append-only guard accepted changed boot image");
        altered=bytes.substr(0,bytes.size()-1);
        put(staged,altered);
        append_refused=false;
        try{guard.verify_appended(original,staged);}
        catch(const iso_wcx::EditUnsupported&){append_refused=true;}
        probe_exclusive(original,"truncation refusal");
        probe_exclusive(staged,"truncation refusal");
        std::cerr<<"OPTICAL_ASAN_PHASE: truncation refusal\n"<<std::flush;
        require(append_refused,"append-only guard accepted truncated original");

        altered=bytes;
        put(staged,altered);
        altered[8192]='B'; // First byte of an immutable boot image
        put(staged,altered);
        bool refused=false;
        try{guard.verify(original,staged);}
        catch(const iso_wcx::EditUnsupported&){refused=true;}
        probe_exclusive(original,"protected mutation refusal");
        probe_exclusive(staged,"protected mutation refusal");
        std::cerr<<"OPTICAL_ASAN_PHASE: protected mutation refusal\n"<<std::flush;
        require(refused,"protected boot-region mutation was accepted");

        altered=bytes;
        put(staged,altered);
        refused=false;
        try{guard.protect(bytes.size()-2,4);}
        catch(const iso_wcx::EditUnsupported&){refused=true;}
        probe_exclusive(original,"range validation");
        probe_exclusive(staged,"range validation");
        std::cerr<<"OPTICAL_ASAN_PHASE: range validation\n"<<std::flush;
        require(refused,"out-of-bounds protected region accepted");

        refused=false;
        try{guard.verify(original,staged,[]{return false;});}
        catch(const iso_wcx::EditCancelled&){refused=true;}
        probe_exclusive(original,"cancellation");
        probe_exclusive(staged,"cancellation");
        std::cerr<<"OPTICAL_ASAN_PHASE: cancellation\n"<<std::flush;
        require(refused,"cancellation ignored");
        // The verifier must also release its handles when a caller-provided
        // progress callback throws rather than returning false.
        refused=false;
        try{guard.verify(original,staged,[]{
                throw std::runtime_error("fixture callback exception");
                return true;
            });}
        catch(const std::runtime_error& e){
            refused=std::string(e.what())=="fixture callback exception";
        }
        require(refused,"progress exception not preserved");
        probe_exclusive(original,"callback exception");
        probe_exclusive(staged,"callback exception");

        altered.pop_back();
        put(staged,altered);
        refused=false;
        try{guard.verify(original,staged);}
        catch(const iso_wcx::EditUnsupported&){refused=true;}
        probe_exclusive(original,"stage truncation");
        probe_exclusive(staged,"stage truncation");
        std::cerr<<"OPTICAL_ASAN_PHASE: stage truncation\n"<<std::flush;
        require(refused,"truncated stage accepted");

        // Multi-buffer comparison: last byte of one chunk, first byte of
        // the next, and a short tail must all be verified. Mutations in an
        // unprotected gap remain legal; no adjacent ranges may hide them.
        {
            const auto large_original=folder/"large-original.iso";
            const auto large_stage=folder/"large-stage.iso";
            constexpr std::size_t chunk=4u*1024u*1024u;
            const std::string large(2*chunk+19,'L');
            put(large_original,large);
            auto changed=large;
            changed[7]='X';
            put(large_stage,changed);
            iso_wcx::OpticalEditGuard wide(large.size());
            wide.protect(8,chunk-8);
            wide.protect(chunk,large.size()-chunk);
            unsigned calls=0;
            wide.verify(large_original,large_stage,[&]{++calls;return true;});
            require(calls>=2,"large guard missed a cancellation checkpoint");
            for(const auto offset:{chunk-1,chunk,large.size()-1}) {
                changed=large;
                changed[offset]='X';
                put(large_stage,changed);
                bool rejected=false;
                try{wide.verify(large_original,large_stage);}
                catch(const iso_wcx::EditUnsupported&){rejected=true;}
                require(rejected,"large protected span mutation accepted");
            }
            put(large_stage,large);
            calls=0;
            bool stopped=false;
            try{wide.verify(large_original,large_stage,[&]{return ++calls<2;});}
            catch(const iso_wcx::EditCancelled&){stopped=true;}
            require(stopped,"large guard ignored mid-stream cancellation");
        }

        // Clone the aligned prefix plus an arbitrary partial-cluster tail.
        // On filesystems without block clone, a failed attempt must leave
        // no stage; an existing destination must never be overwritten.
        {
            constexpr std::size_t alignment=64u*1024u;
            const auto src=folder/"clone-source.iso";
            const auto dst=folder/"clone-stage.iso";
            const auto read_all=[](const fs::path& path) {
                std::ifstream in(path,std::ios::binary);
                require(bool(in),"open clone readback");
                return std::string(std::istreambuf_iterator<char>(in),
                                   std::istreambuf_iterator<char>());
            };
            for(const std::size_t tail:{std::size_t(0),std::size_t(1),
                                       std::size_t(2048),alignment-1}) {
                std::string payload(2*alignment+tail,'\0');
                for(std::size_t i=0;i<payload.size();++i)
                    payload[i]=static_cast<char>((i*31u+i/257u)%251u);
                put(src,payload);
                put(dst,"existing destination");
                require(!iso_wcx::try_clone_image_stage(src,dst,payload.size()) &&
                        read_all(dst)=="existing destination",
                        "clone overwrote existing destination");
                fs::remove(dst);
                const bool cloned=iso_wcx::try_clone_image_stage(src,dst,payload.size());
                if(cloned) {
                    require(read_all(dst)==payload,"clone prefix or tail mismatch");
                    auto changed=payload;
                    changed.back()^=1;
                    put(dst,changed);
                    require(read_all(src)==payload,"clone modified original source");
                    fs::remove(dst);
                }else {
                    require(!fs::exists(dst),"failed clone left partial stage");
                }
#ifdef _WIN32
                // Exercise native tail copying even on an ordinary NTFS
                // runner which does not implement FSCTL_DUPLICATE_EXTENTS.
                // A prefilled exact prefix represents completed clone I/O.
                put(dst,payload.substr(0,2*alignment)+std::string(tail,'Z'));
                struct FileHandle {
                    HANDLE h;
                    ~FileHandle(){if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);}
                };
                {
                    FileHandle in{CreateFileW(src.c_str(),GENERIC_READ,FILE_SHARE_READ,
                                             nullptr,OPEN_EXISTING,0,nullptr)};
                    FileHandle out{CreateFileW(dst.c_str(),GENERIC_WRITE,0,
                                              nullptr,OPEN_EXISTING,0,nullptr)};
                    require(in.h!=INVALID_HANDLE_VALUE && out.h!=INVALID_HANDLE_VALUE,
                            "open clone tail fixture");
                    require(iso_wcx::image_stage_detail::copy_clone_tail(
                                in.h,out.h,2*alignment,payload.size()),
                            "copy exact partial-cluster tail");
                    require(!iso_wcx::image_stage_detail::copy_clone_tail(
                                in.h,out.h,2*alignment,payload.size()+alignment),
                            "unbounded clone tail accepted");
                    require(!iso_wcx::image_stage_detail::copy_clone_tail(
                                in.h,out.h,2*alignment-1,payload.size()+alignment),
                            "invalid clone tail length accepted");
                }
                require(read_all(dst)==payload,"native tail bytes differ");
                fs::remove(dst);
#endif
                std::cout<<"CLONE tail="<<tail<<" backend="
                         <<(cloned?"filesystem-clone":"fallback")<<"\n";
            }
            require(!iso_wcx::try_clone_image_stage(src,dst,1),
                    "clone accepted mismatched source size");
            require(!fs::exists(dst),"size mismatch left clone stage");
        }

        // Complete, forward-only overlay verification: metadata, multi-buffer
        // payload, gaps and tail are all independently compared.
        {
            constexpr std::size_t chunk=4u*1024u*1024u;
            const auto src=folder/"overlay-original.iso";
            const auto stage=folder/"overlay-stage.iso";
            const auto payload=folder/"overlay-payload.bin";
            const std::string baseline(2*chunk+71,'A');
            const std::string replacement(chunk+13,'R');
            const std::vector<unsigned char> field{1,2,3,4,5,6,7,8};
            constexpr std::size_t metadata_at=9,payload_at=chunk-5;
            auto updated=baseline;
            updated.replace(metadata_at,field.size(),
                reinterpret_cast<const char*>(field.data()),field.size());
            updated.replace(payload_at,replacement.size(),replacement);
            put(src,baseline);
            put(payload,replacement);
            put(stage,updated);
            const std::vector<iso_wcx::OpticalOverlay> plan{
                {metadata_at,field.size(),nullptr,field},
                {payload_at,replacement.size(),&payload,{}}};
            const auto verify=[&](const auto& writes) {
                iso_wcx::verify_optical_overlay(src,stage,baseline.size(),writes);
            };
            verify(plan);
            const auto reject=[&](const auto& writes) {
                bool failed=false;
                try{verify(writes);}
                catch(const iso_wcx::EditUnsupported&){failed=true;}
                require(failed,"invalid optical overlay accepted");
            };
            for(const auto offset:{std::size_t(0),metadata_at,metadata_at+7,
                     payload_at-1,payload_at,payload_at+chunk-1,
                     payload_at+chunk,payload_at+replacement.size()-1,
                     payload_at+replacement.size(),baseline.size()-1}) {
                auto corrupted=updated;
                corrupted[offset]^=1;
                put(stage,corrupted);
                reject(plan);
            }
            put(stage,updated);
            auto invalid=plan;
            invalid[1].at=metadata_at+1;
            reject(invalid);
            invalid=plan;
            invalid[1].bytes=baseline.size();
            reject(invalid);
            invalid=plan;
            invalid[0].bytes=0;
            reject(invalid);
            invalid=plan;
            invalid[0].source=&payload;
            reject(invalid);
            put(payload,replacement+"X");
            reject(plan);
            put(payload,replacement.substr(1));
            reject(plan);
            put(payload,replacement);
            put(stage,updated+"X");
            reject(plan);
            put(stage,updated.substr(1));
            reject(plan);
            put(stage,updated);
            unsigned ticks=0;
            bool stopped=false;
            try{iso_wcx::verify_optical_overlay(src,stage,baseline.size(),
                     plan,[&]{return ++ticks<4;});}
            catch(const iso_wcx::EditCancelled&){stopped=true;}
            require(stopped,"overlay verification ignored cancellation");
            // Cancellation while reading a replacement and arbitrary callback
            // exceptions must close source, stage and replacement alike.
            ticks=0;
            bool callback_failed=false;
            try{iso_wcx::verify_optical_overlay(src,stage,baseline.size(),
                     plan,[&]{
                         if(++ticks==4)throw std::runtime_error("overlay callback exception");
                         return true;
                     });}
            catch(const std::runtime_error& e){
                callback_failed=std::string(e.what())=="overlay callback exception";
            }
            require(callback_failed,"overlay callback exception not preserved");
            verify(plan);
            probe_exclusive(src,"overlay exception cleanup");
            probe_exclusive(stage,"overlay exception cleanup");
            probe_exclusive(payload,"overlay exception cleanup");
            // An empty replacement plan must compare the entire original.
            const std::vector<iso_wcx::OpticalOverlay> empty;
            reject(empty);
            put(stage,baseline);
            verify(empty);
            // Relocation verifier: the original suffix must match at its
            // shifted address, and every byte inserted without an overlay
            // must be zero. Test both boundaries and a shifted suffix.
            const std::size_t insertion=baseline.size()/2;
            const std::size_t shift=4096;
            auto inserted=baseline.substr(0,insertion)+std::string(shift,'\0')+
                          baseline.substr(insertion);
            put(stage,inserted);
            iso_wcx::verify_optical_overlay(src,stage,baseline.size(),{}, {},
                                            inserted.size(),insertion);
            const auto reject_insertion=[&](std::size_t at) {
                auto damaged=inserted;
                damaged[at]^=1;
                put(stage,damaged);
                bool refused=false;
                try {
                    iso_wcx::verify_optical_overlay(src,stage,baseline.size(),{}, {},
                                                    inserted.size(),insertion);
                }catch(const iso_wcx::EditUnsupported&){refused=true;}
                require(refused,"shifted overlay accepted corrupted bytes");
            };
            reject_insertion(insertion-1);
            reject_insertion(insertion);
            reject_insertion(insertion+shift-1);
            reject_insertion(insertion+shift);
            reject_insertion(inserted.size()-1);
            put(stage,inserted);
            bool insertion_cancelled=false;
            try {
                iso_wcx::verify_optical_overlay(src,stage,baseline.size(),{},
                    []{return false;},inserted.size(),insertion);
            }catch(const iso_wcx::EditCancelled&){insertion_cancelled=true;}
            require(insertion_cancelled,"shifted overlay ignored cancellation");
            put(stage,baseline);
            std::cout<<"PASS full optical overlay readback, corruption, bounds, growth and cancel\n";
        }

        require(fs::file_size(original)==bytes.size(),
                "original fixture was damaged");
        probe_exclusive(original,"before-cleanup");
        probe_exclusive(staged,"before-cleanup");
        std::cerr<<"OPTICAL_ASAN_PHASE: fixture cleanup\n"<<std::flush;
        std::error_code cleanup_error;
        std::uintmax_t removed=0;
        // A Windows file scanner can briefly hold newly written ISO fixtures.
        // Retry sharing violations, but never treat persistent locks as success.
        for(unsigned attempt=0;attempt<20;++attempt) {
            cleanup_error.clear();
            removed+=fs::remove_all(folder,cleanup_error);
            if(!cleanup_error) break;
            bool retryable=cleanup_error==std::errc::permission_denied ||
                           cleanup_error==std::errc::device_or_resource_busy;
#ifdef _WIN32
            retryable=retryable || cleanup_error.value()==32;
#endif
            if(!retryable) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if(cleanup_error) {
            std::string remaining;
            std::error_code scan_error;
            for(fs::directory_iterator it(folder,scan_error),end;
                !scan_error && it!=end;it.increment(scan_error)) {
                remaining += " ["+it->path().filename().string()+"]";
            }
#ifdef _WIN32
            DWORD rm_handle=0;
            WCHAR rm_key[CCH_RM_SESSION_KEY+1]{};
            const DWORD rm_start=RmStartSession(&rm_handle,0,rm_key);
            if(rm_start==ERROR_SUCCESS) {
                LPCWSTR rm_files[]={original.c_str(),staged.c_str()};
                const DWORD rm_register=RmRegisterResources(rm_handle,2,rm_files,0,nullptr,0,nullptr);
                if(rm_register==ERROR_SUCCESS) {
                    UINT needed=0,provided=0;
                    DWORD reboot_reasons=0;
                    DWORD rm_list=RmGetList(rm_handle,&needed,&provided,nullptr,&reboot_reasons);
                    std::vector<RM_PROCESS_INFO> owners(needed);
                    if(rm_list==ERROR_MORE_DATA && needed) {
                        provided=needed;
                        rm_list=RmGetList(rm_handle,&needed,&provided,owners.data(),&reboot_reasons);
                    }
                    std::cerr<<"OPTICAL_RESTART_MANAGER result="<<rm_list
                             <<" owner_count="<<(rm_list==ERROR_SUCCESS?provided:0)<<"\\n";
                    if(rm_list==ERROR_SUCCESS)
                        for(UINT i=0;i<provided;++i) {
                            const DWORD pid=owners[i].Process.dwProcessId;
                            std::cerr<<"OPTICAL_LOCK_OWNER pid="<<pid
                                     <<" self="<<(pid==GetCurrentProcessId())<<"\\n";
                            HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
                            if(process) {
                                WCHAR name[32768]{};
                                DWORD length=32768;
                                if(QueryFullProcessImageNameW(process,0,name,&length))
                                    std::wcerr<<L"OPTICAL_LOCK_OWNER_IMAGE "<<name<<L"\\n";
                                else std::cerr<<"OPTICAL_LOCK_OWNER_IMAGE error="<<GetLastError()<<"\\n";
                                CloseHandle(process);
                            } else std::cerr<<"OPTICAL_LOCK_OWNER_OPEN error="<<GetLastError()<<"\\n";
                        }
                } else std::cerr<<"OPTICAL_RESTART_MANAGER register_error="<<rm_register<<"\\n";
                RmEndSession(rm_handle);
            } else std::cerr<<"OPTICAL_RESTART_MANAGER start_error="<<rm_start<<"\\n";
            for(const auto& candidate : {original,staged}) {
                const auto handle=CreateFileW(candidate.c_str(),GENERIC_READ,
                    FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                    nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
                if(handle==INVALID_HANDLE_VALUE)
                    std::cerr<<"OPTICAL_LOCK_PROBE "<<candidate.filename().string()
                             <<" open_error="<<GetLastError()<<"\n";
                else {
                    CloseHandle(handle);
                    const auto exclusive=CreateFileW(candidate.c_str(),GENERIC_READ,
                        0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
                    if(exclusive==INVALID_HANDLE_VALUE)
                        std::cerr<<"OPTICAL_LOCK_PROBE "<<candidate.filename().string()
                                 <<" exclusive_error="<<GetLastError()<<"\n";
                    else {
                        std::cerr<<"OPTICAL_LOCK_PROBE "<<candidate.filename().string()
                                 <<" exclusive_open=OK\n";
                        CloseHandle(exclusive);
                    }
                }
            }
#endif
            throw std::runtime_error("optical fixture cleanup failed: "+
                                     cleanup_error.message()+
                                     "; remaining entries:"+remaining+
                                     (scan_error ? "; enumeration: "+scan_error.message() : ""));
        }
        std::cerr<<"OPTICAL_ASAN_PHASE: cleanup complete, entries removed="
                 <<removed<<"\n"<<std::flush;
        std::cout<<"PASS: universal optical immutable spans, rollback, bounds, cancel\n";
        return 0;
    }catch(const std::exception& e){
        std::error_code cleanup_error;
        fs::remove_all(folder,cleanup_error);
        std::cerr<<"FAIL: "<<e.what();
        if(cleanup_error)
            std::cerr<<" (cleanup: "<<cleanup_error.message()<<")";
        std::cerr<<"\n";
        return 1;
    }
}
