#include "iso_wcx/update_worker_run.hpp"
#ifdef _WIN32
#include "iso_wcx/update_tc_process_guard.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

namespace iso_wcx::update {
namespace {
namespace fs=std::filesystem;
using Bytes=std::span<const std::uint8_t>;
constexpr std::size_t zip_limit=64u*1024u*1024u;
constexpr std::size_t frame_limit=132u*1024u*1024u;
constexpr std::array<std::uint8_t,8> magic={'I','W','U','P','G','R','D',1};
void need(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
void field(std::vector<std::uint8_t>& out,Bytes v,std::size_t minimum,std::size_t maximum) {
    need(v.size()>=minimum && v.size()<=maximum && out.size()<=frame_limit-4 &&
         v.size()<=frame_limit-4-out.size(),"invalid worker frame field length");
    const auto n=static_cast<std::uint32_t>(v.size());
    for(unsigned i=0;i<4;++i)out.push_back(static_cast<std::uint8_t>(n>>(8*i)));
    out.insert(out.end(),v.begin(),v.end());
}
void text(std::vector<std::uint8_t>& out,std::string_view v,std::size_t min,std::size_t max) {
    need(std::all_of(v.begin(),v.end(),[](unsigned char c){return c>=33 && c<=126;}),
         "invalid worker frame text");
    field(out,{reinterpret_cast<const std::uint8_t*>(v.data()),v.size()},min,max);
}
void proof(std::vector<std::uint8_t>& out,ReleaseProof p) {
    field(out,p.zip,1,zip_limit);field(out,p.manifest,1,16384);
    need(p.signature.empty() || p.signature.size()==64,"invalid signature length");
    field(out,p.signature,0,64);
}
struct Reader {
    Bytes bytes;
    std::size_t at=0;
    Bytes take(std::size_t n) {
        need(at<=bytes.size() && n<=bytes.size()-at,"truncated worker frame");
        auto v=bytes.subspan(at,n);at+=n;return v;
    }
    Bytes field(std::size_t min,std::size_t max) {
        const auto v=take(4);
        std::uint32_t n=0;
        for(unsigned i=0;i<4;++i)n|=static_cast<std::uint32_t>(v[i])<<(8*i);
        need(n>=min && n<=max,"invalid worker frame field size");
        return take(n);
    }
    std::string text(std::size_t min,std::size_t max) {
        auto v=field(min,max);
        need(std::all_of(v.begin(),v.end(),[](unsigned char c){return c>=33 && c<=126;}),
             "invalid worker frame text");
        return {reinterpret_cast<const char*>(v.data()),v.size()};
    }
    ReleaseProof proof() {
        ReleaseProof p;
        p.zip=field(1,zip_limit);p.manifest=field(1,16384);p.signature=field(0,64);
        need(p.signature.empty() || p.signature.size()==64,"invalid worker signature size");
        return p;
    }
};
}
std::vector<std::uint8_t> encode_worker_upgrade(const WorkerUpgradeFrame& f) {
    std::vector<std::uint8_t> out(magic.begin(),magic.end());
    out.push_back(f.approval.checksum_only_consent?1:0);
    text(out,f.approval.previous_tag,6,28);text(out,f.approval.candidate_tag,6,28);
    text(out,f.approval.previous_sha256,64,64);text(out,f.approval.candidate_sha256,64,64);
    proof(out,f.previous);proof(out,f.candidate);
    return out;
}
WorkerUpgradeFrame decode_worker_upgrade(Bytes bytes) {
    need(bytes.size()<=frame_limit,"oversized worker frame");
    Reader r{bytes};
    const auto header=r.take(magic.size());
    need(std::equal(magic.begin(),magic.end(),header.begin()),"wrong worker frame version");
    const auto consent=r.take(1)[0];need(consent<=1,"invalid worker consent flag");
    WorkerUpgradeFrame f;
    f.approval.checksum_only_consent=consent==1;
    f.approval.previous_tag=r.text(6,28);f.approval.candidate_tag=r.text(6,28);
    f.approval.previous_sha256=r.text(64,64);f.approval.candidate_sha256=r.text(64,64);
    f.previous=r.proof();f.candidate=r.proof();
    need(r.at==bytes.size(),"unexpected trailing worker frame bytes");
    return f;
}
WorkerRunResult execute_worker_upgrade(WorkerRequest& request,
    const OfflineWorkerContext& c,DWORD authorization_ms,DWORD shutdown_ms,
    const std::function<void()>& on_authorized) {
    // No local filesystem writes or acknowledgment until verification.
    const auto frame=decode_worker_upgrade(request.payload);
    auto verified=verify_worker_packages(frame.approval,c.installed_tag,c.embedded_pin,
                                        frame.previous,frame.candidate);
    need(c.active_x64==(sizeof(void*)==8),"worker context architecture mismatch");
    need(c.installation.is_absolute() && c.recovery.is_absolute() &&
         c.installation==c.installation.lexically_normal() &&
         c.recovery==c.recovery.lexically_normal() &&
         fs::is_directory(c.installation) && fs::is_directory(c.recovery.parent_path()) &&
         !fs::exists(c.recovery),"invalid trusted worker context");
    request.acknowledge();
    if(!request.wait_authorized(authorization_ms))
        return {WorkerRunOutcome::cancelled,"update authorization not received"};
    if(on_authorized)on_authorized();
    if(!request.wait_parent_exit(shutdown_ms))
        return {WorkerRunOutcome::cancelled,"original host did not exit"};
    const auto deadline=GetTickCount64()+shutdown_ms;
    while(total_commander_running() && GetTickCount64()<deadline)Sleep(250);
    require_tc_stopped();
    // Derive the installed subset only from exact verified previous
    // release bytes; never overwrite customized or unknown members.
    std::set<std::string> installed;
    for(const auto& member:verified.previous) {
        require_tc_stopped();
        const auto current=read_offline_member(c.installation,
            std::wstring(member.name.begin(),member.name.end()));
        if(current) {
            need(*current==member.bytes,"installed member differs from approved previous release");
            installed.insert(member.name);
        }
    }
    auto plan=make_verified_upgrade_plan(verified.previous,verified.candidate,installed,c.active_x64);
    require_tc_stopped();
    need(fs::create_directory(c.recovery),"cannot create unique recovery directory");
    // Constructor acquires install-wide lock and rechecks the original
    // bytes before recording prepared; subsequent mutations check TC.
    WindowsPreparedPackage txn(c.installation,c.recovery,std::move(plan),
        WindowsPreparedPackage::Open::prepare);
    const auto result=apply_offline_update(txn);
    switch(result.outcome) {
    case UpdateOutcome::committed:return {WorkerRunOutcome::committed,result.detail};
    case UpdateOutcome::rolled_back:return {WorkerRunOutcome::rolled_back,result.detail};
    case UpdateOutcome::recovery_required:return {WorkerRunOutcome::recovery_required,result.detail};
    }
    throw std::runtime_error("unknown worker transaction outcome");
}

WorkerRunResult recover_verified_worker_upgrade(
    const WorkerUpgradeFrame& frame,const OfflineWorkerContext& c) {
    require_tc_stopped();
    need(c.active_x64==(sizeof(void*)==8),"recovery worker architecture mismatch");
    auto verified=verify_worker_packages(frame.approval,c.installed_tag,c.embedded_pin,
        frame.previous,frame.candidate);
    // This reconstruction reads ONLY exact staged backups and the
    // independently authenticated releases, never the possibly mixed
    // installed files. The backend then pins installation identity and
    // checks the immutable journal binding before permitting recovery.
    auto plan=reconstruct_verified_upgrade_plan(verified.previous,verified.candidate,
        c.recovery,c.active_x64);
    WindowsPreparedPackage txn(c.installation,c.recovery,std::move(plan),
        WindowsPreparedPackage::Open::recover);
    const auto result=recover_offline_update(txn);
    switch(result.outcome) {
    case UpdateOutcome::committed:return {WorkerRunOutcome::committed,result.detail};
    case UpdateOutcome::rolled_back:return {WorkerRunOutcome::rolled_back,result.detail};
    case UpdateOutcome::recovery_required:return {WorkerRunOutcome::recovery_required,result.detail};
    }
    throw std::runtime_error("unknown worker recovery outcome");
}
}
#endif
