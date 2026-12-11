#pragma once
#ifdef _WIN32
#include "iso_wcx/update_member_windows.hpp"
#include "iso_wcx/update_package.hpp"
#include <set>
#include <string>

namespace iso_wcx::update {
struct VerifiedUpgradeMember {
    std::wstring name;
    MemberBytes original,replacement;
};
using VerifiedUpgradePlan=std::vector<VerifiedUpgradeMember>;

// Both decoded archives MUST already be authenticated by the caller.
// Only replace members actually installed from the previous package;
// preserve absent architecture/docs and all foreign files. Require the
// active architecture's WCX and runtime. Never infer trust from filenames.
VerifiedUpgradePlan make_verified_upgrade_plan(
    const std::vector<PackageMember>& previous,
    const std::vector<PackageMember>& candidate,
    const std::set<std::string>& installed_names,bool active_x64);

// Reconstruct a lost plan from separately authenticated old/new packages
// and the retained staging directories. No installed writes. A presence
// set inferred from staging is NOT authoritative until the journal's
// immutable installation/plan binding has also been checked by Open::recover.
VerifiedUpgradePlan reconstruct_verified_upgrade_plan(
    const std::vector<PackageMember>& previous,
    const std::vector<PackageMember>& candidate,
    const std::filesystem::path& workspace,bool active_x64);

// Composes the native member and phase primitives into a complete
// package transaction. The caller must supply an independently verified,
// immutable plan (including the original presence set) on every reopen,
// ensure all TC hosts are closed and own the trusted local NTFS install
// and recovery directories/ancestors. This backend holds an exclusive
// installation-wide lock as well as the separate journal lock.
// Workspace must be newly created and empty for prepare. No automatic
// process shutdown/restart, trust decisions or INI changes are made here.
// Recovery data is deliberately retained. Do not expose this backend to
// a live plugin until the worker, trust, lock and host checks are wired.
class WindowsPreparedPackage final : public OfflineUpdateBackend {
    std::filesystem::path install_,workspace_;
    VerifiedUpgradePlan plan_;
    std::unique_ptr<WindowsInstallationLock> install_lock_;
    std::unique_ptr<WindowsUpdateJournal> journal_;
    void verify_stage(std::size_t i) const;
public:
    enum class Open { prepare,recover };
    WindowsPreparedPackage(const std::filesystem::path& install,
        const std::filesystem::path& workspace,VerifiedUpgradePlan plan,Open mode);
    std::size_t member_count() const override;
    UpdatePhase phase() override;
    void persist(UpdatePhase next) override;
    MemberState observe(std::size_t i) override;
    void replace(std::size_t i) override;
    void restore(std::size_t i) override;
};
}
#endif
