// Disposable CI-only transaction using the exact released package bytes.
#include "iso_wcx/update_prepared_windows.hpp"
#include "iso_wcx/update_tc_process_guard.hpp"
#include "iso_wcx/update_worker_package.hpp"
#include "iso_wcx/update_worker_run.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
namespace fs=std::filesystem;
using namespace iso_wcx::update;
namespace {
constexpr std::wstring_view prefix=L"iso-wcx-real-upgrade-qa-";
constexpr bool x64=sizeof(void*)==8;
void need(bool yes,const char* why){if(!yes)throw std::runtime_error(why);}
std::vector<std::uint8_t> read(const fs::path& p) {
    std::ifstream in(p,std::ios::binary);
    need(bool(in),"cannot read fixture");
    return {std::istreambuf_iterator<char>(in),{}};
}
VerifiedUpgradePlan plan(const fs::path& a,const fs::path& b) {
    // The workflow independently pins both immutable ZIP SHA-256 digests.
    const ApprovedUpgrade approved{"v0.21.4","v0.21.5",
        "3af30518a3974e98c74bd59c94808c1e477fba5ebbe62f144e3d238c4a7fac40",
        "14048c39bd994e46d45222f75dbfb0f144f7ff0a1656a69d989f338fcd8c0c7e",true};
    const auto old_zip=read(a),new_zip=read(b);
    const auto make_manifest=[](std::string_view tag,std::string_view digest){
        const auto s=std::string(digest)+"  ISO-WCX-"+std::string(tag)+".zip\n";
        return std::vector<std::uint8_t>(s.begin(),s.end());
    };
    const auto old_manifest=make_manifest(approved.previous_tag,approved.previous_sha256);
    const auto new_manifest=make_manifest(approved.candidate_tag,approved.candidate_sha256);
    auto verified=verify_worker_packages(approved,"v0.21.4","",
        {old_zip,old_manifest,{}},{new_zip,new_manifest,{}});
    auto& old=verified.previous;
    auto& next=verified.candidate;
    std::set<std::string> installed;
    for(const auto& m:old) {
        if(m.name==(x64?"ISO-WCX.wcx":"ISO-WCX.wcx64") ||
           m.name==(x64?"ISO-WCX-libwim-x86.dll":"ISO-WCX-libwim-x64.dll"))continue;
        installed.insert(m.name);
    }
    return make_verified_upgrade_plan(old,next,installed,x64);
}
fs::path temp(){auto p=fs::absolute(fs::temp_directory_path()).lexically_normal();
    return p.filename().empty()?p.parent_path():p;}
void check_root(const fs::path& root) {
    need(root.is_absolute() && root==root.lexically_normal() &&
         root.parent_path()==temp() && root.filename().wstring().starts_with(prefix),
         "refusing nonfixture root");
}
void verify(const fs::path& root,const VerifiedUpgradePlan& p,bool updated){
    for(const auto& m:p)
        need(read_offline_member(root/L"installed",m.name)==
            (updated?m.replacement:m.original),"installed exact-byte mismatch");
    const std::string ini="foreign configuration";
    need(read(root/L"installed"/L"wincmd.ini")==std::vector<std::uint8_t>(ini.begin(),ini.end()),
         "INI changed");
    const std::string foreign="foreign WCX";
    need(read(root/L"installed"/L"foreign.wcx")==std::vector<std::uint8_t>(foreign.begin(),foreign.end()),
         "foreign plugin changed");
}
void prepare(const fs::path& root,const VerifiedUpgradePlan& p){
    check_root(root);
    need(fs::create_directory(root) && fs::create_directory(root/L"installed") &&
         fs::create_directory(root/L"recovery"),"fixture creation failed");
    for(const auto& m:p)change_offline_member(root/L"installed",m.name,std::nullopt,m.original);
    {std::ofstream f(root/L"installed"/L"wincmd.ini");f<<"foreign configuration";}
    {std::ofstream f(root/L"installed"/L"foreign.wcx");f<<"foreign WCX";}
    WindowsPreparedPackage b(root/L"installed",root/L"recovery",p,
        WindowsPreparedPackage::Open::prepare);
    need(b.phase()==UpdatePhase::prepared,"prepared phase missing");
    verify(root,p,false);
}
void spawn(const fs::path& root,const fs::path& a,const fs::path& b,
           std::wstring_view mode=L"--interrupt"){
    wchar_t exe[32768]{};
    const auto n=GetModuleFileNameW(nullptr,exe,32768);
    need(n>0 && n<32768,"fixture path missing");
    auto quote=[](const fs::path& p){return L"\""+p.wstring()+L"\"";};
    auto cmd=quote(exe)+L" "+std::wstring(mode)+L" "+quote(root)+L" "+quote(a)+L" "+quote(b);
    STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
    need(CreateProcessW(exe,cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi)!=0,
         "cannot launch crash fixture");
    CloseHandle(pi.hThread);
    const auto wait=WaitForSingleObject(pi.hProcess,60000);
    if(wait!=WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess,98);
        WaitForSingleObject(pi.hProcess,5000);
        CloseHandle(pi.hProcess);
        throw std::runtime_error("crash fixture timed out");
    }
    DWORD code=0;const bool ok=GetExitCodeProcess(pi.hProcess,&code)!=0;CloseHandle(pi.hProcess);
    need(ok && code==77,"child did not reach interruption");
}
}
// Only the isolated official-TC installation in this exact CI directory.
// No general-purpose production installer CLI is supplied.
namespace {
fs::path real_fixture_root() {
    wchar_t ci[16]{},runner[32768]{};
    need(GetEnvironmentVariableW(L"GITHUB_ACTIONS",ci,16)==4 &&
         std::wstring_view(ci)==L"true","real install fixture requires GitHub Actions");
    const auto n=GetEnvironmentVariableW(L"RUNNER_TEMP",runner,32768);
    need(n>0 && n<32768,"runner temp unavailable");
    auto root=fs::path(runner)/L"iso-wcx-offline-upgrade";
    need(root.is_absolute() && root==root.lexically_normal() && fs::is_directory(root),
         "invalid real install fixture root");
    return root;
}
int install_real_fixture(const fs::path& a,const fs::path& b,bool authorize) {
    const auto root=real_fixture_root();
    need(a==root/L"ISO-WCX-v0.21.4.zip" && b==root/L"ISO-WCX-v0.21.5.zip",
         "fixture accepts only pinned release archives");
    // Refuse BEFORE any backup creation or installed-member inspection.
    if(total_commander_running()) {
        std::cout<<"BLOCKED: running Total Commander; no installation changes\n";
        return 10;
    }
    const ApprovedUpgrade approved{"v0.21.4","v0.21.5",
        "3af30518a3974e98c74bd59c94808c1e477fba5ebbe62f144e3d238c4a7fac40",
        "14048c39bd994e46d45222f75dbfb0f144f7ff0a1656a69d989f338fcd8c0c7e",true};
    const auto old_zip=read(a),new_zip=read(b);
    const auto make_manifest=[](std::string_view tag,std::string_view digest){
        const auto s=std::string(digest)+"  ISO-WCX-"+std::string(tag)+".zip\n";
        return std::vector<std::uint8_t>(s.begin(),s.end());
    };
    const auto old_manifest=make_manifest(approved.previous_tag,approved.previous_sha256);
    const auto new_manifest=make_manifest(approved.candidate_tag,approved.candidate_sha256);
    auto payload=encode_worker_upgrade({approved,{old_zip,old_manifest,{}},
        {new_zip,new_manifest,{}}});
    {
        const auto decoded=decode_worker_upgrade(payload);
        need(decoded.approval.candidate_tag==approved.candidate_tag &&
             decoded.candidate.zip.size()==new_zip.size(),"worker frame roundtrip mismatch");
        auto refuse=[](std::span<const std::uint8_t> bytes){
            bool refused=false;
            try{(void)decode_worker_upgrade(bytes);}catch(const std::runtime_error&){refused=true;}
            need(refused,"malformed worker frame accepted");
        };
        refuse(std::span<const std::uint8_t>(payload).first(payload.size()-1));
        payload.push_back(0);refuse(payload);payload.pop_back();
        payload[8]=2;refuse(payload);payload[8]=1;
        auto corrupt=payload;
        for(unsigned i=9;i<13;++i)corrupt[i]=255;
        refuse(corrupt);
    }
    wchar_t exe[32768]{};
    const auto n=GetModuleFileNameW(nullptr,exe,32768);
    need(n>0 && n<32768,"cannot locate trusted CI worker fixture");
    const auto dll=fs::path(exe).parent_path()/L"update_worker_upgrade_fixture.dll";
    need(fs::is_regular_file(dll),"missing CI worker module");
    auto worker=launch_update_worker(dll,payload);
    if(!worker.wait_ready(30000)) {
        DWORD code=0;GetExitCodeProcess(worker.process,&code);
        throw std::runtime_error("worker preflight failed, exit="+std::to_string(code));
    }
    std::cout<<"WORKER_PID "<<GetProcessId(worker.process)<<std::endl;
    if(authorize)worker.authorize();
    // Supervisor pins the exact worker process before this parent exits.
    need(WaitForSingleObject(worker.process,500)==WAIT_TIMEOUT,
         "worker wrote before its parent exited");
    Sleep(1500);
    return 0;
}
}
int wmain(int argc,wchar_t** argv){
    try{
        if(argc==4 && std::wstring_view(argv[1])==L"--install-real")
            return install_real_fixture(argv[2],argv[3],true);
        if(argc==4 && std::wstring_view(argv[1])==L"--abandon-real")
            return install_real_fixture(argv[2],argv[3],false);
        if(argc==5 && std::wstring_view(argv[1])==L"--lock-probe") {
            fs::path root(argv[2]);check_root(root);
            try {WindowsInstallationLock competing(root/L"installed");}
            catch(const std::runtime_error&){return 77;}
            return 2;
        }
        if(argc==5 && std::wstring_view(argv[1])==L"--recover") {
            // No surviving plan in memory from the interrupted process.
            // Freshly verify the exact pinned releases, reconstruct the
            // original installed subset, and recover ONLY the journal's
            // own installation. The fixture cannot operate on user paths.
            const fs::path root(argv[2]);check_root(root);
            const ApprovedUpgrade approved{"v0.21.4","v0.21.5",
                "3af30518a3974e98c74bd59c94808c1e477fba5ebbe62f144e3d238c4a7fac40",
                "14048c39bd994e46d45222f75dbfb0f144f7ff0a1656a69d989f338fcd8c0c7e",true};
            const auto old_zip=read(argv[3]),new_zip=read(argv[4]);
            const auto manifest=[](std::string_view tag,std::string_view digest){
                const auto s=std::string(digest)+"  ISO-WCX-"+std::string(tag)+".zip\n";
                return std::vector<std::uint8_t>(s.begin(),s.end());
            };
            const auto a=manifest(approved.previous_tag,approved.previous_sha256);
            const auto b=manifest(approved.candidate_tag,approved.candidate_sha256);
            const auto result=recover_verified_worker_upgrade(
                {approved,{old_zip,a,{}},{new_zip,b,{}}},
                {root/L"installed",root/L"recovery","v0.21.4","",x64});
            need(result.outcome==WorkerRunOutcome::rolled_back,result.detail.c_str());
            return 77;
        }
        if(argc==5 && std::wstring_view(argv[1])==L"--interrupt") {
            fs::path root(argv[2]);check_root(root);
            auto p=plan(argv[3],argv[4]);
            WindowsPreparedPackage b(root/L"installed",root/L"recovery",p,
                WindowsPreparedPackage::Open::recover);
            need(b.phase()==UpdatePhase::prepared,"child phase mismatch");
            b.persist(UpdatePhase::applying);
            unsigned changed=0;
            for(std::size_t i=0;i<b.member_count();++i)
                if(b.observe(i)==MemberState::original) {
                    b.replace(i);
                    if(++changed==2)ExitProcess(77);
                }
            return 2;
        }
        need(argc==3,"usage: upgrade fixture OLD_ZIP NEW_ZIP");
        const auto a=fs::absolute(argv[1]),b=fs::absolute(argv[2]);
        auto p=plan(a,b);
        for(unsigned scenario=0;scenario<3;++scenario) {
            const auto root=temp()/(std::wstring(prefix)+std::to_wstring(GetCurrentProcessId())+
                L"-"+std::to_wstring(GetTickCount64())+L"-"+std::to_wstring(scenario));
            prepare(root,p);
            if(scenario==0) {
                // Competing workers must refuse even with distinct
                // recovery workspaces. A persistent empty lock file
                // must remain reusable after its owner exits.
                {
                    WindowsInstallationLock held(root/L"installed");
                    spawn(root,a,b,L"--lock-probe");
                    bool refused=false;
                    try {WindowsInstallationLock other(root/L"installed");}
                    catch(const std::runtime_error&){refused=true;}
                    need(refused,"same-process competing lock accepted");
                }
                {WindowsInstallationLock reopened(root/L"installed");}
                const auto lock=root/L"installed"/L".iso-wcx-update.lock";
                need(fs::file_size(lock)==0,"lock file must remain empty");
                // Never follow or mutate a preexisting linked lock file.
                const auto alias=root/L"lock-alias";
                need(CreateHardLinkW(alias.c_str(),lock.c_str(),nullptr)!=0,
                     "cannot create lock hardlink fixture");
                bool refused=false;
                try {WindowsInstallationLock bad(root/L"installed");}
                catch(const std::runtime_error&){refused=true;}
                need(refused,"hardlinked installation lock accepted");
                fs::remove(alias);
                {WindowsInstallationLock reopened(root/L"installed");}
                std::cout<<"PASS: install-wide cross-process lock, reopen and hardlink refusal\n";
            }
            if(scenario==0) {
                const auto other=root/L"other-install";
                need(fs::create_directory(other),"cannot create second install fixture");
                for(const auto& m:p)
                    change_offline_member(other,m.name,std::nullopt,m.original);
                bool refused=false;
                try {WindowsPreparedPackage wrong(other,root/L"recovery",p,
                        WindowsPreparedPackage::Open::recover);}
                catch(const std::runtime_error&){refused=true;}
                need(refused,"recovery accepted a different installation");
                for(const auto& m:p)
                    need(read_offline_member(other,m.name)==m.original,
                         "wrong-install recovery modified a member");
                fs::remove_all(other);
                const auto binding=root/L"recovery"/L"journal"/L"binding.v1";
                const auto saved=read(binding);
                {std::ofstream out(binding,std::ios::binary|std::ios::trunc);
                 out<<"tampered binding";}
                refused=false;
                try {WindowsPreparedPackage wrong(root/L"installed",root/L"recovery",p,
                        WindowsPreparedPackage::Open::recover);}
                catch(const std::runtime_error&){refused=true;}
                need(refused,"tampered binding accepted");
                {std::ofstream out(binding,std::ios::binary|std::ios::trunc);
                 out.write(reinterpret_cast<const char*>(saved.data()),
                           static_cast<std::streamsize>(saved.size()));}
                verify(root,p,false);
                std::cout<<"PASS: wrong-install and tampered journal binding refused without changing files\n";
            }
            if(scenario!=0)spawn(root,a,b);
            if(scenario==2) {
                // Corrupt a retained backup after the child changed actual
                // files. Recovery must refuse before touching the install.
                auto it=p.begin();
                while(it!=p.end() && !it->original)++it;
                need(it!=p.end(),"missing backup fixture");
                const auto saved=read_offline_member(root/L"installed",it->name);
                {std::ofstream out(root/L"recovery"/L"old"/it->name,std::ios::binary|std::ios::trunc);
                 out<<"tampered";}
                bool refused=false;
                try{WindowsPreparedPackage recovery(root/L"installed",root/L"recovery",p,
                    WindowsPreparedPackage::Open::recover);}
                catch(const std::runtime_error&){refused=true;}
                need(refused && read_offline_member(root/L"installed",it->name)==saved,
                     "tampered backup was accepted or changed installed bytes");
                // Restore fixture backup solely for a second valid recovery.
                const MemberBytes corrupt=std::vector<std::uint8_t>{'t','a','m','p','e','r','e','d'};
                change_offline_member(root/L"recovery"/L"old",it->name,corrupt,it->original);
            }
            if(scenario!=0) {
                // Deliberately leave all recovery to a newly started
                // process. It receives paths to the pinned old/new ZIPs,
                // but no serialized plan, presence list or installed bytes.
                spawn(root,a,b,L"--recover");
                verify(root,p,false);
                std::cout<<"PASS: new process reconstructed verified plan and restored interrupted update\n";
            }
            {
                WindowsPreparedPackage txn(root/L"installed",root/L"recovery",p,
                    WindowsPreparedPackage::Open::recover);
                const auto result=scenario==0?apply_offline_update(txn):recover_offline_update(txn);
                need(result.outcome==(scenario==0?UpdateOutcome::committed:UpdateOutcome::rolled_back),
                     result.detail.c_str());
                verify(root,p,scenario==0);
                need(recover_offline_update(txn).outcome==result.outcome,"recovery is not idempotent");
            }
            fs::remove_all(root);
        }
        std::cout<<"PASS: exact v0.21.4 to v0.21.5 installed-member upgrade, separate process rollback, "
                   "tampered backup refusal, unchanged INI and foreign WCX\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
