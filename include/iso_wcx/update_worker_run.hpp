#pragma once
#ifdef _WIN32
#include "iso_wcx/update_worker_package.hpp"
#include "iso_wcx/update_worker_transport.hpp"
#include "iso_wcx/update_prepared_windows.hpp"
#include <functional>

namespace iso_wcx::update {
// A bounded, versioned, path-free request. The proof views returned by
// decode borrow the immutable inherited payload; retain it until verified.
struct WorkerUpgradeFrame {
    ApprovedUpgrade approval;
    ReleaseProof previous,candidate;
};
std::vector<std::uint8_t> encode_worker_upgrade(const WorkerUpgradeFrame& frame);
WorkerUpgradeFrame decode_worker_upgrade(std::span<const std::uint8_t> bytes);

// Context must come from the trusted worker's own build/host/path
// validation, NOT from an arbitrary request or untrusted manifest.
// Only the dedicated QA worker constructs this context for now.
// Caller must own protected, local NTFS directories and ensure that
// the worker module is a pinned copy of trusted existing code.
struct OfflineWorkerContext {
    std::filesystem::path installation,recovery;
    std::string installed_tag,embedded_pin;
    bool active_x64=false;
};
enum class WorkerRunOutcome { committed,rolled_back,recovery_required,cancelled };
struct WorkerRunResult {WorkerRunOutcome outcome;std::string detail;};

// Reauthenticate both archives before acknowledgement, require separate
// authorization, wait for the original process and refuse any live TC.
// Only then prepare the old/new transaction and commit it. This never
// terminates TC, modifies associations, launches a downloaded DLL or
// automatically restarts an application. A failed/partial journal is
// retained. Production launch/context validation and recovery UX are
// still required before exposing this from ConfigurePacker.
WorkerRunResult execute_worker_upgrade(WorkerRequest& request,
    const OfflineWorkerContext& context,DWORD authorization_ms,DWORD shutdown_ms,
    const std::function<void()>& on_authorized = {});
// Recovery-only entry for a NEW offline process after the original
// worker was interrupted. The caller independently reauthorizes the
// exact old/new package proofs, validates protected directory identity
// and ensures the context belongs to the original installation.
// Never trust a mutable request on disk as authorization. Never resume
// forward installation from an applying or merely prepared journal.
// No host shutdown, restart or cleanup is performed here.
WorkerRunResult recover_verified_worker_upgrade(
    const WorkerUpgradeFrame& separately_approved,const OfflineWorkerContext& context);
}
#endif
