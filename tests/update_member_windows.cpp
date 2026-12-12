#include "iso_wcx/update_member_windows.hpp"
#include "iso_wcx/update_transaction.hpp"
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
#include <thread>

namespace fs=std::filesystem;
using namespace iso_wcx::update;
void require(bool value,const char* message) {
    if(!value)throw std::runtime_error(message);
}
MemberBytes data(std::string_view s) {
    return std::vector<std::uint8_t>(s.begin(),s.end());
}
template<class F> void refuse(F f) {
    try{f();}catch(const std::runtime_error&){return;}
    throw std::runtime_error("unsafe member operation was accepted");
}
struct FixtureBackend final:OfflineUpdateBackend {
    fs::path root;
    const std::array<std::wstring_view,3> names={
        L"ISO-WCX.wcx",L"ISO-WCX.wcx64",L"ISO-WCX-libwim-x64.dll"};
    const std::array<MemberBytes,3> originals={data("old-x86"),data("old-x64"),std::nullopt};
    const std::array<MemberBytes,3> replacements={data("new-x86"),data("new-x64"),data("new-runtime")};
    UpdatePhase marker=UpdatePhase::prepared; // Real file mutations, synthetic journal only.
    bool inject=false;
    std::size_t member_count()const override{return names.size();}
    UpdatePhase phase()override{return marker;}
    void persist(UpdatePhase next)override{marker=next;}
    MemberState observe(std::size_t i)override {
        const auto b=read_offline_member(root,names.at(i));
        const bool old=b==originals.at(i),next=b==replacements.at(i);
        return old?(next?MemberState::identical:MemberState::original):
            next?MemberState::replacement:MemberState::unexpected;
    }
    void replace(std::size_t i)override {
        change_offline_member(root,names.at(i),originals.at(i),replacements.at(i));
        if(inject && i==2)throw std::runtime_error("injected failure after last physical replacement");
    }
    void restore(std::size_t i)override {
        change_offline_member(root,names.at(i),replacements.at(i),originals.at(i));
    }
    explicit FixtureBackend(fs::path p):root(std::move(p)) {
        for(std::size_t i=0;i<names.size();++i)
            change_offline_member(root,names[i],std::nullopt,originals[i]);
    }
};

int main() {
    try {
        // Never accept a real installation path or user-supplied package.
        const auto base=fs::temp_directory_path()/
            (L"iso-wcx-member-qa-"+std::to_wstring(GetCurrentProcessId())+
             L"-"+std::to_wstring(GetTickCount64()));
        require(fs::create_directory(base),"fixture directory already exists");
        auto root=fs::absolute(base).lexically_normal();
        FixtureBackend b(root);
        const auto ini=root/L"wincmd.ini";
        {std::ofstream out(ini,std::ios::binary);out<<"unchanged configuration";}
        refuse([&]{change_offline_member(root,L"wincmd.ini",std::nullopt,data("bad"));});
        refuse([&]{change_offline_member(root,L"..\\ISO-WCX.wcx",std::nullopt,data("bad"));});
        refuse([&]{change_offline_member(root,L"ISO-WCX.wcx:stream",std::nullopt,data("bad"));});
        refuse([&]{change_offline_member(root,b.names[0],data("wrong"),data("bad"));});
        const auto hardlink=root/L"alias.wcx";
        require(CreateHardLinkW(hardlink.c_str(),(root/fs::path(b.names[0])).c_str(),nullptr)!=0,
                "hard link fixture unavailable");
        refuse([&]{change_offline_member(root,b.names[0],b.originals[0],b.replacements[0]);});
        require(fs::remove(hardlink),"hard link cleanup");
        HANDLE lock=CreateFileW((root/fs::path(b.names[1])).c_str(),GENERIC_READ,
                                FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
        require(lock!=INVALID_HANDLE_VALUE,"cannot lock fixture");
        bool refused=false;
        try{change_offline_member(root,b.names[1],b.originals[1],b.replacements[1]);}
        catch(const std::runtime_error&){refused=true;}
        CloseHandle(lock);
        require(refused,"locked member was not refused");
        // Exercise Windows delete-pending with an actual compatible reader.
        // The reader does not prevent disposition, but its handle can keep
        // the name inaccessible until the final close.
        change_offline_member(root,b.names[2],std::nullopt,b.replacements[2]);
        {
            const auto path=root/fs::path(b.names[2]);
            HANDLE reader=CreateFileW(path.c_str(),GENERIC_READ,
                FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
            require(reader!=INVALID_HANDLE_VALUE,"cannot open delete-sharing fixture");
            std::jthread release([reader]{Sleep(200);CloseHandle(reader);});
            change_offline_member(root,b.names[2],b.replacements[2],std::nullopt);
        }
        require(!read_offline_member(root,b.names[2]),"delete-pending member remained");
        b.inject=true;
        const auto rollback=apply_offline_update(b);
        if(rollback.outcome!=UpdateOutcome::rolled_back)
            throw std::runtime_error("real filesystem rollback failed: "+rollback.detail);
        for(std::size_t i=0;i<b.names.size();++i)
            require(b.observe(i)==MemberState::original,"physical original mismatch");
        require(recover_offline_update(b).outcome==UpdateOutcome::rolled_back,
                "real filesystem repeated recovery failed");
        b.marker=UpdatePhase::prepared;
        b.inject=false;
        const auto commit=apply_offline_update(b);
        if(commit.outcome!=UpdateOutcome::committed)
            throw std::runtime_error("real filesystem installation failed: "+commit.detail);
        for(std::size_t i=0;i<b.names.size();++i)
            require(b.observe(i)==MemberState::replacement,"physical replacement mismatch");
        std::ifstream in(ini,std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)),{});
        require(text=="unchanged configuration","TC settings changed");
        in.close();
        // Fixture cleanup only; never retry or conceal transaction failures.
        for(unsigned attempt=0;;++attempt) {
            std::error_code ec;
            fs::remove_all(root,ec);
            if(!ec)break;
            if(attempt==0)std::cerr<<"fixture cleanup: "<<ec.value()<<" "<<ec.message()<<'\n';
            if(ec.value()!=ERROR_SHARING_VIOLATION || attempt==40)
                throw fs::filesystem_error("fixture cleanup",root,ec);
            Sleep(50);
        }
        std::cout<<"PASS: real NTFS create, replace, delete-on-rollback, locked member, hardlink, "
                   "path allowlist and unchanged configuration\n";
        return 0;
    }catch(const std::exception& e){
        std::cerr<<e.what()<<'\n';return 1;
    }
}
