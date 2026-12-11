#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

namespace iso_wcx::update {
// Native handoff for the future offline WCX worker. No downloaded module
// is loaded. The caller MUST supply a separately pinned, trusted copy of
// its own installed WCX, in a protected directory. No elevation, no shell,
// no arbitrary entrypoint, and no inherited writable package mapping.
// This transport is not a trust boundary against code in the same token.
// Only four handles are inherited: read-only request, original process,
// readiness acknowledgement and a separate read-only authorization event.
// The parent must explicitly authorize AFTER a successful preflight. A
// timeout, parent exit or abandoned request must never authorize writes.
// Payload authentication and installation policy belong to the worker,
// not the command line.
struct WorkerProcess {
    HANDLE process=nullptr;
    HANDLE ready=nullptr;
    HANDLE permission=nullptr;
    WorkerProcess()=default;
    ~WorkerProcess();
    WorkerProcess(WorkerProcess&&) noexcept;
    WorkerProcess& operator=(WorkerProcess&&)=delete;
    WorkerProcess(const WorkerProcess&)=delete;
    WorkerProcess& operator=(const WorkerProcess&)=delete;
    // True only after the worker explicitly acknowledges its preflight.
    bool wait_ready(DWORD timeout_ms) const;
    // Must be called only when the operator's decision and worker
    // preflight are both valid. No implicit authorization on destruction.
    void authorize() const;
};
WorkerProcess launch_update_worker(const std::filesystem::path& trusted_worker,
                                   std::span<const std::uint8_t> payload);
struct WorkerRequest {
    std::vector<std::uint8_t> payload;
    HANDLE parent=nullptr;
    HANDLE ready=nullptr;
    HANDLE permission=nullptr;
    WorkerRequest()=default;
    ~WorkerRequest();
    WorkerRequest(WorkerRequest&&) noexcept;
    WorkerRequest& operator=(WorkerRequest&&)=delete;
    WorkerRequest(const WorkerRequest&)=delete;
    WorkerRequest& operator=(const WorkerRequest&)=delete;
    DWORD parent_pid() const;
    // Call only after authentication and all preflight checks succeed.
    void acknowledge() const;
    // False on abandoned request, original process exit before
    // authorization, or timeout. No installed writes before true.
    bool wait_authorized(DWORD timeout_ms) const;
    // Does not terminate or send messages to any process.
    bool wait_parent_exit(DWORD timeout_ms) const;
};
// Parse the exact numeric rundll32 argument fragment. Read and copy a
// bounded, immutable section; validate inherited handle types/rights.
// Do not acknowledge, interpret payload paths, or write installed files.
WorkerRequest receive_update_worker(std::wstring_view arguments);
}
#endif
