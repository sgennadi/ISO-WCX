#include "iso_wcx/update_prepared_windows.hpp"
#include "iso_wcx/update_tc_process_guard.hpp"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <map>
#include <utility>
#include <stdexcept>
namespace iso_wcx::update {
namespace {
namespace fs=std::filesystem;
constexpr std::array<std::string_view,15> allowed={
    "ISO-WCX.wcx","ISO-WCX.wcx64","ISO-WCX-libwim-x86.dll",
    "ISO-WCX-libwim-x64.dll","pluginst.inf","LICENSE","PREVIEW.md",
    "INSTALL_EN.txt","INSTALL_RU.txt","RELEASE_NOTES.md","CHANGELOG.md",
    "THIRD_PARTY_NOTICES.txt","WIMLIB-NOTICES.txt","WIMLIB-REBUILD.md",
    "wimlib-1.14.5.tar.gz"};
void need(bool yes,const char* why){if(!yes)throw std::runtime_error(why);}
using Index=std::map<std::string,const std::vector<std::uint8_t>*>;
Index index(const std::vector<PackageMember>& members) {
    Index result;
    need(members.size()==allowed.size(),"incomplete upgrade package");
    for(const auto& m:members) {
        need(!m.bytes.empty() && m.bytes.size()<=64u*1024u*1024u &&
             result.emplace(m.name,&m.bytes).second,"invalid package member");
    }
    for(const auto name:allowed)
        need(result.contains(std::string(name)),"wrong upgrade package schema");
    return result;
}
std::wstring wide(std::string_view name){return {name.begin(),name.end()};}
void verify_plan(const VerifiedUpgradePlan& plan) {
    need(plan.size()==allowed.size(),"incomplete verified upgrade plan");
    std::size_t total=0;
    for(std::size_t i=0;i<plan.size();++i) {
        const auto& m=plan[i];
        need(m.name==wide(allowed[i]) && bool(m.original)==bool(m.replacement),
             "unexpected upgrade member or presence");
        for(const auto* bytes:{&m.original,&m.replacement})if(*bytes) {
            need(!(*bytes)->empty() && (*bytes)->size()<=64u*1024u*1024u,
                 "invalid verified member length");
            total+=(*bytes)->size();
            need(total<=256u*1024u*1024u,"upgrade plan exceeds byte limit");
        }
    }
    need((plan[0].original && plan[2].original) ||
         (plan[1].original && plan[3].original),"no complete installed WCX architecture");
}
// Digest exact decoded member bytes. A binding is a consistency check,
// not authentication: the caller still verifies both source packages.
std::string member_digest(const MemberBytes& value) {
    if(!value)return "-";
    struct Crypto {
        BCRYPT_ALG_HANDLE alg=nullptr;
        BCRYPT_HASH_HANDLE hash=nullptr;
        ~Crypto(){if(hash)BCryptDestroyHash(hash);if(alg)BCryptCloseAlgorithmProvider(alg,0);}
    } c;
    need(BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&c.alg,BCRYPT_SHA256_ALGORITHM,
         nullptr,0)),"cannot initialize SHA-256 binding");
    need(BCRYPT_SUCCESS(BCryptCreateHash(c.alg,&c.hash,nullptr,0,nullptr,0,0)),
         "cannot create binding hash");
    need(BCRYPT_SUCCESS(BCryptHashData(c.hash,const_cast<PUCHAR>(value->data()),
        static_cast<ULONG>(value->size()),0)),"cannot hash verified member");
    std::array<UCHAR,32> digest{};
    need(BCRYPT_SUCCESS(BCryptFinishHash(c.hash,digest.data(),
        static_cast<ULONG>(digest.size()),0)),"cannot finish binding hash");
    constexpr char digits[]="0123456789abcdef";
    std::string text=std::to_string(value->size())+":";
    for(unsigned char byte:digest) {
        text+=digits[byte>>4];text+=digits[byte&15];
    }
    return text;
}
std::string plan_binding(const WindowsInstallationLock& lock,const VerifiedUpgradePlan& plan) {
    std::string result="ISO-WCX-UPGRADE-1\n"+lock.identity()+"\n";
    for(const auto& m:plan)
        result+=std::string(m.name.begin(),m.name.end())+" "+member_digest(m.original)+
            " "+member_digest(m.replacement)+"\n";
    need(result.size()<=4096,"oversized plan binding");
    return result;
}
bool same_path(const fs::path& a,const fs::path& b) {
    return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
}
bool contains_path(const fs::path& root,fs::path p) {
    for(;;p=p.parent_path()) {
        if(same_path(root,p) || fs::equivalent(root,p))return true;
        if(p==p.root_path())return false;
    }
}
void verify_stage_directory(const fs::path& directory,const VerifiedUpgradePlan& plan,
                            bool replacement) {
    std::set<std::wstring> expected;
    for(const auto& m:plan)if(replacement?m.replacement:m.original)expected.insert(m.name);
    for(const auto& entry:fs::directory_iterator(directory))
        need(expected.erase(entry.path().filename().wstring())==1,"unexpected staged file");
    need(expected.empty(),"missing staged file");
}
}
VerifiedUpgradePlan make_verified_upgrade_plan(
    const std::vector<PackageMember>& previous,const std::vector<PackageMember>& candidate,
    const std::set<std::string>& installed_names,bool active_x64) {
    const auto old=index(previous),next=index(candidate);
    for(const auto& name:installed_names)
        need(old.contains(name),"unknown installed package member");
    need(installed_names.contains(active_x64?"ISO-WCX.wcx64":"ISO-WCX.wcx") &&
         installed_names.contains(active_x64?"ISO-WCX-libwim-x64.dll":"ISO-WCX-libwim-x86.dll"),
         "active WCX or runtime missing");
    VerifiedUpgradePlan plan;
    for(auto name:allowed) {
        VerifiedUpgradeMember m{wide(name),std::nullopt,std::nullopt};
        if(installed_names.contains(std::string(name))) {
            m.original=*old.at(std::string(name));m.replacement=*next.at(std::string(name));
        }
        plan.push_back(std::move(m));
    }
    verify_plan(plan);
    return plan;
}
VerifiedUpgradePlan reconstruct_verified_upgrade_plan(
    const std::vector<PackageMember>& previous,const std::vector<PackageMember>& candidate,
    const fs::path& workspace,bool active_x64) {
    require_tc_stopped();
    const auto old=index(previous),next=index(candidate);
    std::set<std::string> present;
    for(const auto name:allowed) {
        const auto original=read_offline_member(workspace/L"old",wide(name));
        const auto replacement=read_offline_member(workspace/L"new",wide(name));
        need(bool(original)==bool(replacement),"incomplete retained upgrade member pair");
        if(original) {
            need(*original==*old.at(std::string(name)) &&
                 *replacement==*next.at(std::string(name)),
                 "retained member differs from independently verified package");
            present.insert(std::string(name));
        }
    }
    auto plan=make_verified_upgrade_plan(previous,candidate,present,active_x64);
    verify_stage_directory(workspace/L"old",plan,false);
    verify_stage_directory(workspace/L"new",plan,true);
    return plan;
}
WindowsPreparedPackage::WindowsPreparedPackage(const fs::path& install,
    const fs::path& workspace,VerifiedUpgradePlan plan,Open mode):
    install_(install),workspace_(workspace),plan_(std::move(plan)) {
    require_tc_stopped();
    verify_plan(plan_);
    need(install_.is_absolute() && workspace_.is_absolute() &&
         install_==install_.lexically_normal() && workspace_==workspace_.lexically_normal() &&
         fs::is_directory(install_) && fs::is_directory(workspace_),
         "invalid install or recovery directory");
    need(!contains_path(install_,workspace_) && !contains_path(workspace_,install_),
         "install and recovery directories overlap");
    // Hold across all backup staging, phase transitions, writes and
    // recovery. A second transaction with a different workspace must
    // still refuse while this installation is locked.
    install_lock_=std::make_unique<WindowsInstallationLock>(install_);
    const auto binding=plan_binding(*install_lock_,plan_);
    require_tc_stopped();
    // Reuse validated NTFS path/ancestor checks, including for empty workspaces.
    (void)read_offline_member(workspace_,L"ISO-WCX.wcx");
    if(mode==Open::prepare) {
        need(fs::is_empty(workspace_),"recovery workspace is not empty");
        for(const auto& m:plan_)
            need(read_offline_member(install_,m.name)==m.original,
                 "installed bytes differ from verified previous package");
        for(auto dir:{L"old",L"new",L"journal"})
            need(fs::create_directory(workspace_/dir),"cannot create recovery directory");
        for(const auto& m:plan_) {
            change_offline_member(workspace_/L"old",m.name,std::nullopt,m.original);
            change_offline_member(workspace_/L"new",m.name,std::nullopt,m.replacement);
        }
        verify_stage_directory(workspace_/L"old",plan_,false);
        verify_stage_directory(workspace_/L"new",plan_,true);
        for(std::size_t i=0;i<plan_.size();++i)verify_stage(i);
        // Persist prepared only after both exact backup sets are on disk.
        journal_=std::make_unique<WindowsUpdateJournal>(workspace_/L"journal",
            WindowsUpdateJournal::Open::create,binding);
    } else {
        journal_=std::make_unique<WindowsUpdateJournal>(workspace_/L"journal",
            WindowsUpdateJournal::Open::recover,binding);
        verify_stage_directory(workspace_/L"old",plan_,false);
        verify_stage_directory(workspace_/L"new",plan_,true);
        for(std::size_t i=0;i<plan_.size();++i)verify_stage(i);
    }
}
void WindowsPreparedPackage::verify_stage(std::size_t i) const {
    const auto& m=plan_.at(i);
    need(read_offline_member(workspace_/L"old",m.name)==m.original &&
         read_offline_member(workspace_/L"new",m.name)==m.replacement,
         "verified recovery bytes missing or modified");
}
std::size_t WindowsPreparedPackage::member_count() const{return plan_.size();}
UpdatePhase WindowsPreparedPackage::phase(){require_tc_stopped();return journal_->phase();}
void WindowsPreparedPackage::persist(UpdatePhase next){require_tc_stopped();journal_->persist(next);}
MemberState WindowsPreparedPackage::observe(std::size_t i) {
    require_tc_stopped();
    (void)journal_->phase();
    const auto& m=plan_.at(i);
    verify_stage(i);
    const auto actual=read_offline_member(install_,m.name);
    const bool a=actual==m.original,b=actual==m.replacement;
    return a?(b?MemberState::identical:MemberState::original):
             b?MemberState::replacement:MemberState::unexpected;
}
void WindowsPreparedPackage::replace(std::size_t i) {
    require_tc_stopped();
    (void)journal_->phase();
    verify_stage(i);
    const auto& m=plan_.at(i);
    change_offline_member(install_,m.name,m.original,m.replacement);
}
void WindowsPreparedPackage::restore(std::size_t i) {
    require_tc_stopped();
    (void)journal_->phase();
    verify_stage(i);
    const auto& m=plan_.at(i);
    change_offline_member(install_,m.name,m.replacement,m.original);
}
}
#endif
