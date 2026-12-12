#pragma once
#ifdef _WIN32
#include "iso_wcx/update_worker_run.hpp"
namespace iso_wcx::update {
// Stage only the already installed WCX, never a candidate DLL.
// No elevation or installed writes before separate authorization.
WorkerProcess start_live_update(HINSTANCE module,const WorkerUpgradeFrame& frame);
// A rundll32 callback does not reliably supply the loaded DLL's HMODULE.
// Resolve from our own code address. Only the actual rundll32 host may
// exit with the resulting diagnostic status.
DWORD run_live_update_worker(std::wstring_view arguments) noexcept;
bool is_offline_worker_host() noexcept;
}
#endif
