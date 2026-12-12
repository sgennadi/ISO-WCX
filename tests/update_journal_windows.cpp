#include "iso_wcx/update_member_windows.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs=std::filesystem;
using namespace iso_wcx::update;
namespace {
constexpr std::wstring_view prefix=L"iso-wcx-journal-qa-";
constexpr DWORD crash_code=77;
void need(bool yes,const char* reason){if(!yes)throw std::runtime_error(reason);}
MemberBytes data(std::string_view s){return std::vector<std::uint8_t>(s.begin(),s.end());}
template<class F>void refuse(F f) {
    try{f();}catch(const std::runtime_error&){return;}
    throw std::runtime_error("unsafe phase operation accepted");
}
const std::array<std::wstring_view,3> names={
    L"ISO-WCX.wcx",L"ISO-WCX.wcx64",L"ISO-WCX-libwim-x64.dll"};
const std::array<MemberBytes,3> old_bytes={data("old32"),data("old64"),std::nullopt};
const std::array<MemberBytes,3> new_bytes={data("new32"),data("new64"),data("new-runtime")};

fs::path temp(){return fs::absolute(fs::temp_directory_path()).lexically_normal();}
void verify_fixture_root(const fs::path& root) {
    auto parent=temp();
    if(parent.filename().empty())parent=parent.parent_path();
    need(root.is_absolute() && root==root.lexically_normal() &&
         root.parent_path()==parent && root.filename().wstring().starts_with(prefix),
         "test accepts only its own direct temporary fixture");
    need(fs::is_directory(root/L"journal") && fs::is_directory(root/L"members"),
         "missing fixture directories");
}
struct Backend final:OfflineUpdateBackend {
    fs::path root;
    WindowsUpdateJournal journal;
    std::wstring crash;
    Backend(const fs::path& dir,WindowsUpdateJournal::Open mode,
            std::wstring interrupt=L""):
        root(dir/L"members"),journal(dir/L"journal",mode),crash(std::move(interrupt)){}
    std::size_t member_count()const override{return names.size();}
    UpdatePhase phase()override{return journal.phase();}
    void persist(UpdatePhase next)override {
        journal.persist(next);
        if((next==UpdatePhase::applying && crash==L"after-applying") ||
           (next==UpdatePhase::committed && crash==L"after-committed") ||
           (next==UpdatePhase::rolled_back && crash==L"after-rolled-back"))
            ExitProcess(crash_code);
    }
    MemberState observe(std::size_t i)override {
        const auto v=read_offline_member(root,names.at(i));
        const bool a=v==old_bytes.at(i),b=v==new_bytes.at(i);
        return a?(b?MemberState::identical:MemberState::original):
            b?MemberState::replacement:MemberState::unexpected;
    }
    void replace(std::size_t i)override {
        change_offline_member(root,names.at(i),old_bytes.at(i),new_bytes.at(i));
        if((i==0 && crash==L"after-first") ||
           (i==2 && crash==L"after-last"))ExitProcess(crash_code);
        if(i==2 && (crash==L"during-rollback" || crash==L"after-rolled-back"))
            throw std::runtime_error("fixture failure after replacement");
    }
    void restore(std::size_t i)override {
        change_offline_member(root,names.at(i),new_bytes.at(i),old_bytes.at(i));
        if(i==2 && crash==L"during-rollback")ExitProcess(crash_code);
    }
};
void spawn(const fs::path& root,std::wstring_view point) {
    wchar_t exe[32768]{};
    const auto n=GetModuleFileNameW(nullptr,exe,32768);
    need(n>0 && n<32768,"cannot locate fixture executable");
    auto cmd=std::wstring(L"\"")+exe+L"\" --crash \""+root.wstring()+L"\" "+std::wstring(point);
    STARTUPINFOW si{};si.cb=sizeof(si);
    PROCESS_INFORMATION pi{};
    need(CreateProcessW(exe,cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi)!=0,
         "cannot start isolated crash fixture");
    CloseHandle(pi.hThread);
    const auto result=WaitForSingleObject(pi.hProcess,30000);
    if(result!=WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess,98);
        WaitForSingleObject(pi.hProcess,5000);
        CloseHandle(pi.hProcess);
        throw std::runtime_error("child timed out");
    }
    DWORD code=0;
    const bool ok=GetExitCodeProcess(pi.hProcess,&code)!=0;
    CloseHandle(pi.hProcess);
    need(ok && code==crash_code,"child did not reach requested interruption");
}
void verify_ini(const fs::path& root) {
    std::ifstream in(root/L"members"/L"wincmd.ini",std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)),{});
    need(bytes=="configuration sentinel","TC configuration changed");
}
void prepare(const fs::path& root) {
    need(fs::create_directory(root),"fixture already exists");
    need(fs::create_directory(root/L"members") && fs::create_directory(root/L"journal"),
         "cannot create fixture");
    verify_fixture_root(root);
    for(std::size_t i=0;i<names.size();++i)
        change_offline_member(root/L"members",names[i],std::nullopt,old_bytes[i]);
    {std::ofstream out(root/L"members"/L"wincmd.ini",std::ios::binary);
     out<<"configuration sentinel";}
    // Immutable old/new bytes here are compiled into the synthetic fixture.
    // A real install must persist and authenticate the member manifest too.
    Backend b(root,WindowsUpdateJournal::Open::create);
    need(b.phase()==UpdatePhase::prepared,"initial marker missing");
    refuse([&]{WindowsUpdateJournal other(root/L"journal",WindowsUpdateJournal::Open::recover);});
    refuse([&]{b.persist(UpdatePhase::committed);});
    need(b.phase()==UpdatePhase::prepared,"illegal transition changed journal");
}
}
int wmain(int argc,wchar_t** argv) {
    try {
        if(argc==4 && std::wstring_view(argv[1])==L"--crash") {
            const fs::path root(argv[2]);verify_fixture_root(root);
            const std::wstring point(argv[3]);
            need(point==L"after-applying" || point==L"after-first" || point==L"after-last" ||
                 point==L"after-committed" || point==L"during-rollback" ||
                 point==L"after-rolled-back","unknown crash point");
            Backend b(root,WindowsUpdateJournal::Open::recover,point);
            (void)apply_offline_update(b);
            return 2;
        }
        need(argc==1,"invalid fixture arguments");
        unsigned serial=0;
        for(const std::wstring_view point:{L"after-applying",L"after-first",L"after-last",
             L"after-committed",L"during-rollback",L"after-rolled-back"}) {
            const auto root=temp()/(std::wstring(prefix)+std::to_wstring(GetCurrentProcessId())+
                L"-"+std::to_wstring(GetTickCount64())+L"-"+std::to_wstring(serial++));
            std::wcout<<L"Crash/recovery scenario: "<<point<<std::endl;
            prepare(root);
            spawn(root,point);
            const bool committed=point==L"after-committed";
            {
                Backend b(root,WindowsUpdateJournal::Open::recover);
                const auto outcome=committed?UpdateOutcome::committed:UpdateOutcome::rolled_back;
                const auto recovered=recover_offline_update(b);
                if(recovered.outcome!=outcome)
                    throw std::runtime_error("restart recovery failed: "+recovered.detail);
                for(std::size_t i=0;i<names.size();++i)
                    need(b.observe(i)==(committed?MemberState::replacement:MemberState::original),
                         "restart member mismatch");
                need(recover_offline_update(b).outcome==outcome,"recovery not idempotent");
                refuse([&]{b.persist(UpdatePhase::applying);});
            }
            verify_ini(root);
            // Malformed persisted marker must block recovery without rewriting
            // installed files. This is intentionally a fixture-only tamper.
            {std::ofstream out(root/L"journal"/L"phase.v1",std::ios::binary|std::ios::trunc);
             out<<"broken marker";}
            refuse([&]{WindowsUpdateJournal j(root/L"journal",WindowsUpdateJournal::Open::recover);});
            for(std::size_t i=0;i<names.size();++i)
                need(read_offline_member(root/L"members",names[i])==
                     (committed?new_bytes[i]:old_bytes[i]),"tamper changed installed files");
            // Only clean the disposable fixture; retry an observed
            // sharing violation, never skip or weaken recovery assertions.
            for(unsigned attempt=0;;++attempt) {
                std::error_code ec;
                fs::remove_all(root,ec);
                if(!ec)break;
                if(attempt==0)std::cerr<<"journal fixture cleanup: "<<ec.value()<<" "<<ec.message()<<'\n';
                if(ec.value()!=ERROR_SHARING_VIOLATION || attempt==40)
                    throw fs::filesystem_error("journal fixture cleanup",root,ec);
                Sleep(50);
            }
        }
        std::cout<<"PASS: six separate-process interruptions, durable phase reopen, "
                   "exclusive lock, illegal transition, tampered marker, unchanged INI\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
