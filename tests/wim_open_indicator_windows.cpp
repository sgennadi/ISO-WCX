// Exercise the real fallback HWND and its stop-event-driven message pump.
#include "iso_wcx/wim_open_indicator.hpp"
#include <chrono>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

namespace {
using namespace std::chrono_literals;
using iso_wcx::ArchiveOpenStatus;
using iso_wcx::WimOpenIndicator;
constexpr ArchiveOpenStatus scanning{
    ArchiveOpenStatus::Phase::enumerating, 2, 4, 12345
};
struct WindowQuery { HWND found{}; };
BOOL CALLBACK find_window(HWND hwnd, LPARAM data) {
    DWORD process{};
    GetWindowThreadProcessId(hwnd, &process);
    if(process != GetCurrentProcessId()) return TRUE;
    wchar_t name[128]{};
    if(!GetClassNameW(hwnd,name,128))return TRUE;
    if(!std::wstring_view(name).starts_with(L"ISO_WCX_WimProgress_"))return TRUE;
    if(!IsWindowVisible(hwnd))return TRUE;
    reinterpret_cast<WindowQuery*>(data)->found=hwnd;
    return FALSE;
}
HWND window_now() {
    WindowQuery q;
    EnumWindows(find_window,reinterpret_cast<LPARAM>(&q));
    return q.found;
}
template<class Predicate>
bool until(Predicate pred, std::chrono::milliseconds duration=8s) {
    const auto end=std::chrono::steady_clock::now()+duration;
    do {
        if(pred())return true;
        std::this_thread::sleep_for(20ms);
    }while(std::chrono::steady_clock::now()<end);
    return false;
}
bool require(bool condition,const char* label) {
    if(!condition)std::cerr<<"FAIL: "<<label<<"\n";
    return condition;
}
bool run_slow(bool cancel, bool close_button) {
    const auto begin=std::chrono::steady_clock::now();
    HWND window{};
    auto finished=begin;
    {
        WimOpenIndicator indicator(L"fixture-install.wim");
        if(!require(indicator.report(scanning),"initial progress"))return false;
        if(!require(until([&]{return (window=window_now())!=nullptr;}),
                    "real fallback window not visible (Windows desktop required)"))return false;
        if(!require(GetDlgItem(window,IDCANCEL)!=nullptr,"Cancel control missing"))return false;
        if(!require(GetDlgItem(window,1001)!=nullptr,"status control missing"))return false;
        if(cancel) {
            if(!require(PostMessageW(window,close_button?WM_CLOSE:WM_COMMAND,
                      close_button?0:MAKEWPARAM(IDCANCEL,BN_CLICKED),0)!=FALSE,
                      "queue cancellation"))return false;
            if(!require(until([&]{return !indicator.report(scanning);}),
                        "cancellation not observed by progress callback"))return false;
            if(!require(IsWindow(window)!=FALSE,"cancel destroyed window before safe unwind"))return false;
        } else if(!require(indicator.report(scanning),"spurious cancellation"))return false;
        finished=std::chrono::steady_clock::now();
    }
    if(!require(std::chrono::steady_clock::now()-finished<3s,
                "fallback destructor did not join promptly"))return false;
    if(!require(!IsWindow(window)&&window_now()==nullptr,"orphan fallback window"))return false;
    return true;
}
}
int main() {
    // A non-WIM path never starts a progress thread.
    {
        WimOpenIndicator indicator(L"fixture.iso");
        if(!require(indicator.report(scanning),"non-WIM progress refused"))return 1;
    }
    // Fast open and immediate destruction must not flash/leak a window.
    for(int i=0;i<8;++i) {
        WimOpenIndicator indicator(L"fixture.wim");
        if(!require(indicator.report(scanning),"fast open cancelled"))return 2;
    }
    if(!require(window_now()==nullptr,"unexpected fast-open window"))return 3;
    if(!run_slow(false,false))return 4;
    if(!run_slow(true,false))return 5;
    if(!run_slow(true,true))return 6;
    if(!run_slow(false,false))return 7;
    std::cout<<"PASS: forced fallback fast/slow opens, Cancel/Close and stop-event shutdown\n";
    return 0;
}
