#pragma once
#ifdef _WIN32
#include "iso_wcx/update_worker_run.hpp"
namespace iso_wcx::update {
// Stage only the already installed WCX, never a candidate DLL.
// No elevation or installed writes before separate authorization.
WorkerProcess start_live_update(HINSTANCE module,const WorkerUpgradeFrame& frame);
void run_live_update_worker(HINSTANCE module,std::wstring_view arguments) noexcept;
}
#endif
