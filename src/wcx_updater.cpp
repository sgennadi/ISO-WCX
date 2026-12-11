// Built-in ISO-WCX update settings for the Total Commander WCX ConfigurePacker ABI.
// Uses only Windows system WinHTTP, BCrypt and ShellExecute. No helper EXE,
// bundled DLL, mount service or write to a loaded WCX image.
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "iso_wcx/wcx_updater.hpp"
#include "iso_wcx/image_report.hpp"
#include "iso_wcx/update_policy.hpp"
#include "iso_wcx/signed_update.hpp"
#include "iso_wcx/preview_update_policy.hpp"
#include "iso_wcx/tc_registration_repair.hpp"
#include "iso_wcx/operation_diagnostics.hpp"
#include "iso_wcx/tc_registration_audit.hpp"
#include "iso_wcx/universal_diagnostics.hpp"
#include "iso_wcx/modern_dialog.hpp"
#include "iso_wcx/settings_command.hpp"
#include "iso_wcx/tc_image_selection.hpp"
#include "iso_wcx/tc_update_handoff.hpp"
#include "iso_wcx/update_live_worker.hpp"

#include <bcrypt.h>
#include <commdlg.h>
#include <winhttp.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <memory>
#include <type_traits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifndef ISO_WCX_VERSION_MAJOR
#define ISO_WCX_VERSION_MAJOR 0
#define ISO_WCX_VERSION_MINOR 18
#define ISO_WCX_VERSION_PATCH 0
#endif
#ifndef ISO_WCX_RC_NUMBER
#define ISO_WCX_RC_NUMBER 0
#endif
#ifndef ISO_WCX_BUILD_NUMBER
#define ISO_WCX_BUILD_NUMBER 0
#endif
#ifndef ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX
#define ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX ""
#endif

namespace iso_wcx {
namespace {
constexpr wchar_t registry_path[] = L"Software\\ISO-WCX\\Updates";
constexpr wchar_t github_api[] =
    L"https://api.github.com/repos/sgennadi/ISO-WCX/releases/latest";
constexpr wchar_t github_preview_api[] =
    L"https://api.github.com/repos/sgennadi/ISO-WCX/actions/workflows/"
    L"wcx-preview.yml/runs?status=success&per_page=6";
constexpr int id_never=4101, id_check=4102, id_install=4103, id_status=4104, id_export=4105;
constexpr int id_diag_export=4106, id_diag_github=4107;
constexpr int id_universal_save=4108, id_universal_type=4109, id_tc_assoc_check=4110;
constexpr int id_channel=4111, id_stable_version=4112, id_preview_version=4113,
              id_tc_assoc_fix=4114;
constexpr UINT check_later=WM_APP+191;
constexpr std::size_t max_response=64u*1024u;
constexpr std::size_t max_package=64u*1024u*1024u;
constexpr std::uint64_t seconds_per_day=86400;
constexpr update::Version installed{
    ISO_WCX_VERSION_MAJOR, ISO_WCX_VERSION_MINOR, ISO_WCX_VERSION_PATCH};

using Internet=std::unique_ptr<std::remove_pointer_t<HINTERNET>,
                  decltype(&WinHttpCloseHandle)>;

struct State {
    HINSTANCE module=nullptr;
    tc_image_selection::Selection export_selection;
    bool automatic=true;
    bool russian=false;
    bool preview_channel=false;
    bool stable_newer=false;
    bool preview_newer=false;
    bool stable_checked=false, preview_checked=false;
    std::wstring latest_tag;
    std::optional<std::filesystem::path> verified_handoff;
    std::optional<update::WorkerProcess> pending_worker;
    std::optional<preview_update::Build> latest_preview;
    // Scrolling is only used when DPI or a small monitor reduces the visible
    // work area. Values are dialog-client pixels, never raw monitor pixels.
    int content_width=0,content_height=0;
    int scroll_x=0,scroll_y=0,wheel_remainder=0;
};

void require(bool ok, const char* error) {
    if (!ok) throw std::runtime_error(error);
}
std::wstring widen(std::string_view s) {
    std::wstring result;
    result.reserve(s.size());
    for (const unsigned char c: s) {
        require(c >= 32 && c <= 126, "unexpected non-ASCII update metadata");
        result.push_back(static_cast<wchar_t>(c));
    }
    return result;
}
std::string narrow(std::wstring_view value) {
    std::string out;
    out.reserve(value.size());
    for (const auto c: value) {
        require(c >= 32 && c <= 126, "invalid update version");
        out.push_back(static_cast<char>(c));
    }
    return out;
}
std::wstring version_name(update::Version v) {
    std::wstring version=L"v"+std::to_wstring(v.major)+L"."+std::to_wstring(v.minor)+
                         L"."+std::to_wstring(v.patch);
    // Stable comparisons keep their exact semantic version. Only the
    // installed preview gets its unique RC/build suffix in the GUI.
    if(v==installed && ISO_WCX_RC_NUMBER>0) {
        version+=L" RC"+std::to_wstring(ISO_WCX_RC_NUMBER);
        version+=L" (Build "+std::to_wstring(ISO_WCX_BUILD_NUMBER)+L")";
    }
    return version;
}
bool read_dword(const wchar_t* name, DWORD fallback) {
    DWORD v=fallback;
    DWORD size=sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER,registry_path,name,
                     RRF_RT_REG_DWORD,nullptr,&v,&size)!=ERROR_SUCCESS)
        return fallback!=0;
    return v!=0;
}
std::uint64_t read_check_time() {
    std::uint64_t value=0;
    DWORD size=sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER,registry_path,L"LastCheckUnix",
               RRF_RT_REG_QWORD,nullptr,&value,&size)==ERROR_SUCCESS ? value:0;
}
std::uint64_t unix_now() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER count{};
    count.LowPart=ft.dwLowDateTime;
    count.HighPart=ft.dwHighDateTime;
    constexpr std::uint64_t epoch=116444736000000000ULL;
    if (count.QuadPart<epoch) return 0;
    return (count.QuadPart-epoch)/10000000ULL;
}
void write_reg(const wchar_t* name, DWORD type, const void* p, DWORD bytes) {
    HKEY key=nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,registry_path,0,nullptr,0,
           KEY_SET_VALUE,nullptr,&key,nullptr)!=ERROR_SUCCESS) return;
    RegSetValueExW(key,name,0,type,
                   static_cast<const BYTE*>(p),bytes);
    RegCloseKey(key);
}
void save_automatic(bool allow) {
    const DWORD value=allow?1:0;
    write_reg(L"AutoCheck",REG_DWORD,&value,sizeof(value));
}
void save_channel(bool preview) {
    const DWORD channel=preview?1u:0u;
    write_reg(L"UpdateChannel",REG_DWORD,&channel,sizeof(channel));
}
void save_last_check() {
    const auto time=unix_now();
    write_reg(L"LastCheckUnix",REG_QWORD,&time,sizeof(time));
}
bool due_today() {
    const auto now=unix_now(), last=read_check_time();
    return !last || now<last || now-last>=seconds_per_day;
}
std::vector<std::uint8_t> http_get(const std::wstring& url,
                                    std::size_t maximum) {
    require(url.starts_with(L"https://"),"updater requires HTTPS");
    URL_COMPONENTS u{};
    u.dwStructSize=sizeof(u);
    u.dwSchemeLength=1;
    u.dwHostNameLength=1;
    u.dwUrlPathLength=1;
    u.dwExtraInfoLength=1;
    require(WinHttpCrackUrl(url.c_str(),0,0,&u) &&
            u.nScheme==INTERNET_SCHEME_HTTPS && u.dwHostNameLength,
            "invalid HTTPS release URL");
    const std::wstring host(u.lpszHostName,u.dwHostNameLength);
    std::wstring resource(u.lpszUrlPath,u.dwUrlPathLength);
    if(u.dwExtraInfoLength && u.lpszExtraInfo)
        resource.append(u.lpszExtraInfo,u.dwExtraInfoLength);
    if(resource.empty()) resource=L"/";
    Internet session(WinHttpOpen(L"ISO-WCX-Update/1.0",
                   WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                   WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0),
                   WinHttpCloseHandle);
    require(bool(session),"WinHTTP session unavailable");
    WinHttpSetTimeouts(session.get(),5000,5000,10000,10000);
    // Allow GitHub's HTTPS release-asset redirects, but never downgrade to
    // unencrypted HTTP (including an attacker-controlled redirect chain).
    DWORD policy=WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    require(WinHttpSetOption(session.get(),WINHTTP_OPTION_REDIRECT_POLICY,
              &policy,sizeof(policy))!=FALSE,
            "cannot enforce HTTPS-only update redirects");
    Internet conn(WinHttpConnect(session.get(),host.c_str(),
                  u.nPort,0),WinHttpCloseHandle);
    require(bool(conn),"cannot connect to release host");
    Internet req(WinHttpOpenRequest(conn.get(),L"GET",
                 resource.c_str(),nullptr,WINHTTP_NO_REFERER,
                 WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE),
                 WinHttpCloseHandle);
    require(bool(req),"cannot create release request");
    constexpr wchar_t headers[]=
          L"Accept: application/vnd.github+json\r\n"
          L"User-Agent: ISO-WCX-Native-Updater\r\n";
    require(WinHttpSendRequest(req.get(),headers,
                   static_cast<DWORD>(-1L),
                   WINHTTP_NO_REQUEST_DATA,0,0,0) &&
            WinHttpReceiveResponse(req.get(),nullptr),
            "HTTPS update request failed");
    DWORD status=0;
    DWORD bytes=sizeof(status);
    require(WinHttpQueryHeaders(req.get(),
                   WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
                   WINHTTP_HEADER_NAME_BY_INDEX,&status,&bytes,
                   WINHTTP_NO_HEADER_INDEX) && status==200,
            "GitHub release is unavailable");
    std::vector<std::uint8_t> result;
    for (;;) {
        DWORD available=0;
        require(WinHttpQueryDataAvailable(req.get(),&available)!=FALSE,
                "cannot read release response length");
        if (!available) break;
        require(available<=maximum-result.size(),
                "release download exceeds size limit");
        const auto offset=result.size();
        result.resize(offset+available);
        DWORD read=0;
        require(WinHttpReadData(req.get(),result.data()+offset,
                available,&read)!=FALSE && read>0 && read<=available,
                "truncated GitHub download");
        result.resize(offset+read);
    }
    require(!result.empty(),"empty GitHub release response");
    return result;
}
std::string as_text(const std::vector<std::uint8_t>& data) {
    return {reinterpret_cast<const char*>(data.data()),data.size()};
}
std::string sha256(const std::vector<std::uint8_t>& payload) {
    BCRYPT_ALG_HANDLE algorithm=nullptr;
    BCRYPT_HASH_HANDLE hash=nullptr;
    try {
        require(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,
                nullptr,0)==0,"SHA-256 provider unavailable");
        DWORD length=0,cb=0;
        require(BCryptGetProperty(algorithm,BCRYPT_HASH_LENGTH,
               reinterpret_cast<PUCHAR>(&length),sizeof(length),&cb,0)==0 &&
               length==32,"invalid SHA-256 configuration");
        require(BCryptCreateHash(algorithm,&hash,nullptr,0,nullptr,0,0)==0,
                "cannot initialize SHA-256");
        require(BCryptHashData(hash,const_cast<PUCHAR>(payload.data()),
               static_cast<ULONG>(payload.size()),0)==0,
               "cannot hash update archive");
        std::array<unsigned char,32> digest{};
        require(BCryptFinishHash(hash,digest.data(),32,0)==0,
                "cannot finish archive SHA-256");
        BCryptDestroyHash(hash);hash=nullptr;
        BCryptCloseAlgorithmProvider(algorithm,0);algorithm=nullptr;
        constexpr char hex[]="0123456789abcdef";
        std::string result;
        result.reserve(64);
        for(const auto c:digest){result.push_back(hex[c>>4]);result.push_back(hex[c&15]);}
        return result;
    } catch(...) {
        if(hash) BCryptDestroyHash(hash);
        if(algorithm) BCryptCloseAlgorithmProvider(algorithm,0);
        throw;
    }
}
std::wstring latest_release() {
    const auto response=http_get(github_api,max_response);
    const auto tag=update::release_tag(as_text(response));
    require(bool(tag),"GitHub release has no valid stable semantic version");
    return widen(*tag);
}
std::optional<preview_update::Build> latest_preview_release() {
    // Actions run-list payload is larger than the 64-KiB release metadata cap.
    // GitHub returns roughly 75 KiB for six runs; keep it bounded separately.
    const auto response=http_get(
        github_preview_api,preview_update::max_runs_response_bytes);
    const auto runs=preview_update::runs(as_text(response));
    // Github Actions is not a published Release: only completed successful
    // runs with a non-expired combined installer may be selected.
    // Avoid an unbounded scan or accidentally returning a transient artifact.
    std::optional<preview_update::Build> latest;
    bool responded=false;
    for(std::size_t i=0;i<std::min<std::size_t>(runs.size(),5);++i) {
        const auto url=L"https://api.github.com/repos/sgennadi/ISO-WCX/"
            L"actions/runs/"+std::to_wstring(runs[i].id)+L"/artifacts?per_page=25";
        try {
            const auto data=http_get(url,max_response);
            responded=true;
            preview_update::consider(latest,
                preview_update::artifact(as_text(data),runs[i]));
        }catch(const std::exception&) {
            // One inaccessible or expired workflow must not mask others.
        }
    }
    if(!runs.empty() && !responded)
        throw std::runtime_error("All preview artifact requests failed");
    return latest;
}
bool selected_update_available(const State& state) {
    return state.preview_channel?state.preview_newer:state.stable_newer;
}
std::wstring preview_artifact_page(const preview_update::Build& build) {
    // Numeric IDs only. Never follow an arbitrary URL received from GitHub JSON.
    return L"https://github.com/sgennadi/ISO-WCX/actions/runs/"+
           std::to_wstring(build.run_id)+L"/artifacts/"+
           std::to_wstring(build.artifact_id);
}
void write_all(HANDLE handle,const std::vector<std::uint8_t>& data) {
    std::size_t at=0;
    while(at<data.size()) {
        DWORD written=0;
        const DWORD amount=static_cast<DWORD>(std::min<std::size_t>(
            data.size()-at,1024u*1024u));
        require(WriteFile(handle,data.data()+at,amount,&written,nullptr) &&
                written==amount,"cannot write downloaded update");
        at+=written;
    }
}
bool release_key_configured() noexcept {
    std::array<std::uint8_t,64> key{};
    return signed_update::decode_public_key(ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX,key);
}
struct DownloadedStable {
    std::string tag,digest;
    std::vector<std::uint8_t> zip,manifest,signature;
    update::ReleaseProof proof() const{return {zip,manifest,signature};}
};
DownloadedStable download_verified_stable(const std::wstring& tag,bool explicit_checksum_consent) {
    require(bool(update::parse_version(narrow(tag))),
            "invalid update version from GitHub");
    const auto filename=L"ISO-WCX-"+tag+L".zip";
    const auto base=L"https://github.com/sgennadi/ISO-WCX/releases/download/"+
                    tag+L"/";
    const auto trust=update::stable_download_trust(
        ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX,explicit_checksum_consent);
    require(trust!=update::DownloadTrust::deny,
            "trusted release key unavailable or checksum-only download not authorized");
    auto manifest=http_get(base+L"SHA256SUMS.txt",16384);
    std::vector<std::uint8_t> signature;
    if(trust==update::DownloadTrust::signed_manifest){
        std::array<std::uint8_t,64> public_key{};
        require(signed_update::decode_public_key(
                    ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX,public_key),
                "invalid pinned release key");
        signature=http_get(base+L"SHA256SUMS.txt.sig",1024);
        require(signed_update::verify_p256_sha256(manifest,signature,public_key),
                "release signature invalid; refusing unsigned or modified update");
    }
    // No fallback from a failed signed verification. Checksum-only is a
    // distinct, explicitly confirmed mode, available only with an empty pin.
    const auto expected=update::checksum(as_text(manifest),narrow(filename));
    require(bool(expected),"SHA256SUMS does not identify release ZIP");
    auto zip=http_get(base+filename,max_package);
    require(sha256(zip)==*expected,
            "SHA256 verification failed; refusing untrusted archive");
    return {narrow(tag),*expected,std::move(zip),std::move(manifest),std::move(signature)};
}
std::filesystem::path save_verified_stable(const DownloadedStable& release) {
    const auto filename=L"ISO-WCX-"+widen(release.tag)+L".zip";
    const auto& zip=release.zip;
    std::array<wchar_t,32768> temp{};
    const DWORD count=GetTempPathW(static_cast<DWORD>(temp.size()),temp.data());
    require(count>0 && count<temp.size(),"temporary folder unavailable");
    std::filesystem::path folder;
    for(unsigned retry=0;retry<8;++retry) {
        std::array<std::uint8_t,16> token{};
        require(BCryptGenRandom(nullptr,token.data(),
                static_cast<ULONG>(token.size()),
                BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0,
                "cannot create secure update staging path");
        constexpr wchar_t hex[]=L"0123456789abcdef";
        std::wstring nonce;
        for(const auto b:token){nonce+=hex[b>>4];nonce+=hex[b&15];}
        folder=std::filesystem::path(temp.data())/(L"ISO-WCX-"+nonce);
        if(CreateDirectoryW(folder.c_str(),nullptr))break;
        folder.clear();
    }
    require(!folder.empty(),"cannot create update staging directory");
    const auto file=folder/filename;
    HANDLE raw=CreateFileW(file.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL,nullptr);
    if(raw==INVALID_HANDLE_VALUE) {
        RemoveDirectoryW(folder.c_str());
        throw std::runtime_error("cannot create update archive");
    }
    try {
        write_all(raw,zip);
        require(FlushFileBuffers(raw)!=FALSE,"cannot flush update archive");
        CloseHandle(raw);
    }catch(...) {
        CloseHandle(raw);
        DeleteFileW(file.c_str());
        RemoveDirectoryW(folder.c_str());
        throw;
    }
    return file;
}
std::filesystem::path save_verified_archive(const std::wstring& tag,
                                            bool explicit_checksum_consent=false) {
    return save_verified_stable(download_verified_stable(tag,explicit_checksum_consent));
}
bool totalcmd_path(std::wstring_view path) {
    const auto slash=path.find_last_of(L"\\/");
    std::wstring name(path.substr(slash==std::wstring_view::npos?0:slash+1));
    std::transform(name.begin(),name.end(),name.begin(),
                   [](wchar_t c){return (c>=L'A' && c<=L'Z')?wchar_t(c+32):c;});
    return name==L"totalcmd.exe" || name==L"totalcmd64.exe";
}
// Merely navigating into a ZIP bypasses TC's pluginst.inf installation
// prompt. Select the archive OUTSIDE it, in an existing TC instance.
// ShellExecute success is a dispatch result, not proof of installation.
void select_verified_zip(HWND parent,const std::filesystem::path& zip,bool ru) {
    std::array<wchar_t,32768> exe{};
    const DWORD n=GetModuleFileNameW(nullptr,exe.data(),static_cast<DWORD>(exe.size()));
    try {
        if(n && n<exe.size() && totalcmd_path(std::wstring_view(exe.data(),n))) {
            const auto args=tc_update_handoff::select_archive_arguments(zip.wstring());
            const auto rc=reinterpret_cast<std::intptr_t>(ShellExecuteW(
                      parent,L"open",exe.data(),args.c_str(),nullptr,SW_SHOWNORMAL));
            if(rc>32)return;
        }
    } catch(const std::exception&) {
        // Nonlocal or unrepresentable paths remain manual-install only.
    }
    // Keep the verified archive on disk. Do not claim it was installed.
    const auto message=std::wstring(ru?
        L"Не удалось передать путь в Total Commander. Откройте сохранённый ZIP вручную:\n":
        L"Could not select the ZIP in Total Commander. Open the saved ZIP manually:\n")+zip.wstring();
    MessageBoxW(parent,message.c_str(),L"ISO-WCX Update",MB_OK|MB_ICONWARNING);
}
bool russian() {
    return PRIMARYLANGID(GetUserDefaultUILanguage())==LANG_RUSSIAN;
}
const wchar_t* tr(bool ru,const wchar_t* en,const wchar_t* localized) {
    return ru?localized:en;
}
void put_status(HWND dlg,const std::wstring& text) {
    SetDlgItemTextW(dlg,id_status,text.c_str());
    if(const auto control=GetDlgItem(dlg,id_status))UpdateWindow(control);
}
RECT rect_units(HWND dlg,int x,int y,int w,int h) {
    RECT rect{x,y,x+w,y+h};
    MapDialogRect(dlg,&rect);
    return {rect.left,rect.top,rect.right-rect.left,rect.bottom-rect.top};
}
void add_control(HWND dlg,const wchar_t* cls,const wchar_t* name,
                 DWORD style,int id,int x,int y,int w,int h) {
    const auto r=rect_units(dlg,x,y,w,h);
    // BS_NOTIFY emits focus events so keyboard navigation can reveal
    // off-screen controls when the dialog is scrollable at high DPI.
    if(std::wstring_view(cls)==L"BUTTON")style|=BS_NOTIFY;
    const auto child=CreateWindowExW(0,cls,name,style|WS_CHILD|WS_VISIBLE,
        r.left,r.top,r.right,r.bottom,dlg,reinterpret_cast<HMENU>(
        static_cast<INT_PTR>(id)),GetModuleHandleW(nullptr),nullptr);
    if(child){
        const auto inherited=SendMessageW(dlg,WM_GETFONT,0,0);
        SendMessageW(child,WM_SETFONT,
            inherited?static_cast<WPARAM>(inherited):
                reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)),
            TRUE);
    }
}

// Native scrollbars are a fallback for small work areas or 200% DPI.
// They never change the relative position or size of normal controls.
void adjust_settings_viewport(HWND dlg,State& state) {
    RECT window{};
    if(!GetWindowRect(dlg,&window))return;
    MONITORINFO monitor{sizeof(monitor)};
    if(!GetMonitorInfoW(MonitorFromWindow(dlg,MONITOR_DEFAULTTONEAREST),
                        &monitor))return;
    const auto work=monitor.rcWork;
    const int w=work.right-work.left,h=work.bottom-work.top;
    const UINT dpi=GetDpiForWindow(dlg);
    const int margin=std::max(8,MulDiv(12,static_cast<int>(dpi?dpi:96),96));
    const int wanted_w=window.right-window.left;
    const int wanted_h=window.bottom-window.top;
    const int fitted_w=std::min(wanted_w,std::max(1,w-2*margin));
    const int fitted_h=std::min(wanted_h,std::max(1,h-2*margin));
    const int left=work.left+(w-fitted_w)/2;
    const int top=work.top+(h-fitted_h)/2;
    SetWindowPos(dlg,nullptr,left,top,fitted_w,fitted_h,
                 SWP_NOZORDER|SWP_NOACTIVATE);

    const auto content=rect_units(dlg,0,0,360,378);
    state.content_width=content.right;
    state.content_height=content.bottom;
    bool need_v=false,need_h=false;
    RECT client{};
    for(int pass=0;pass<3;++pass){
        if(!GetClientRect(dlg,&client))return;
        const bool next_v=state.content_height>client.bottom;
        const bool next_h=state.content_width>client.right;
        if(next_v==need_v && next_h==need_h)break;
        need_v=next_v;need_h=next_h;
        const auto current=GetWindowLongPtrW(dlg,GWL_STYLE);
        const auto desired=(current&~static_cast<LONG_PTR>(WS_VSCROLL|WS_HSCROLL))|
                           (need_v?WS_VSCROLL:0)|(need_h?WS_HSCROLL:0);
        if(desired!=current){
            SetWindowLongPtrW(dlg,GWL_STYLE,desired);
            SetWindowPos(dlg,nullptr,0,0,0,0,
                SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|
                SWP_NOACTIVATE|SWP_FRAMECHANGED);
        }
    }
    if(!GetClientRect(dlg,&client))return;
    const auto init_scroll=[&](int bar,int content_size,int viewport_size){
        SCROLLINFO info{};
        info.cbSize=sizeof(info);
        info.fMask=SIF_RANGE|SIF_PAGE|SIF_POS;
        info.nMin=0;
        info.nMax=std::max(0,content_size-1);
        info.nPage=static_cast<UINT>(std::max(1,viewport_size));
        info.nPos=0;
        SetScrollInfo(dlg,bar,&info,TRUE);
    };
    init_scroll(SB_VERT,state.content_height,client.bottom);
    init_scroll(SB_HORZ,state.content_width,client.right);
}

void scroll_settings(HWND dlg,State& state,int bar,int delta) {
    RECT client{};
    if(!GetClientRect(dlg,&client))return;
    const bool vertical=bar==SB_VERT;
    // Win32 RECT coordinates are LONG; MSVC cannot deduce std::max<int>
    // from a mixed int/LONG expression on Win32 or x64.
    const int viewport=static_cast<int>(vertical?client.bottom:client.right);
    const int limit=std::max(0,
        (vertical?state.content_height:state.content_width)-viewport);
    int& current=vertical?state.scroll_y:state.scroll_x;
    const auto position=std::clamp(current+delta,0,limit);
    if(position==current)return;
    const int shift=current-position;
    ScrollWindowEx(dlg,vertical?0:shift,vertical?shift:0,
                   nullptr,nullptr,nullptr,nullptr,
                   SW_SCROLLCHILDREN|SW_INVALIDATE|SW_ERASE);
    current=position;
    SetScrollPos(dlg,bar,current,TRUE);
}

void scroll_control_into_view(HWND dlg,State& state,HWND control) {
    if(!control||!IsChild(dlg,control))return;
    RECT bounds{},client{};
    if(!GetWindowRect(control,&bounds)||!GetClientRect(dlg,&client))return;
    MapWindowPoints(HWND_DESKTOP,dlg,reinterpret_cast<POINT*>(&bounds),2);
    const int margin=8;
    if(bounds.top<margin)scroll_settings(dlg,state,SB_VERT,bounds.top-margin);
    else if(bounds.bottom>client.bottom-margin)
        scroll_settings(dlg,state,SB_VERT,bounds.bottom-client.bottom+margin);
    if(bounds.left<margin)scroll_settings(dlg,state,SB_HORZ,bounds.left-margin);
    else if(bounds.right>client.right-margin)
        scroll_settings(dlg,state,SB_HORZ,bounds.right-client.right+margin);
}
// Background notifications in unprovisioned builds remain manual-page only.
 // An explicitly clicked Settings download is a separate consent path.
void offer_manual_stable(HWND owner,bool ru,const std::wstring& tag) {
    if(!update::parse_version(narrow(tag)))return;
    if(!modern_dialog::confirm(owner,modern_dialog::Tone::information,
            L"ISO-WCX Update",
            tr(ru,L"Manual Stable download",L"Ручная загрузка Stable"),
            tr(ru,L"No trusted release key is configured in this build. "
                  L"The updater cannot authenticate the publisher. "
                  L"Open the official GitHub release page? Use Settings to explicitly request a checksum-only download.",
                  L"В этой сборке не настроен доверенный ключ выпуска. "
                  L"Updater не может проверить издателя. "
                  L"Открыть страницу GitHub? Загрузку только с SHA-256 можно отдельно запросить в настройках."),
            tr(ru,L"Open GitHub",L"Открыть GitHub"),
            tr(ru,L"Later",L"Позже"),
            tr(ru,L"Manual installation only; no archive is opened.",
                  L"Только ручная установка; архив не открывается.")))return;
    const auto url=L"https://github.com/sgennadi/ISO-WCX/releases/tag/"+tag;
    const auto rc=reinterpret_cast<std::intptr_t>(
        ShellExecuteW(owner,L"open",url.c_str(),nullptr,nullptr,SW_SHOWNORMAL));
    if(rc<=32)modern_dialog::notice(owner,modern_dialog::Tone::error,
        L"ISO-WCX Update",
        tr(ru,L"Could not open GitHub",L"Не удалось открыть GitHub"),
        tr(ru,L"The installed plugin was not modified.",
              L"Установленный плагин не изменён."));
}
void update_channel_button(HWND dlg,const State& state){
    SetDlgItemTextW(dlg,id_install,tr(state.russian,
        state.preview_channel?L"Open RC download":
            L"Install update",
        state.preview_channel?L"Открыть RC":
            L"Установить обновление"));
    EnableWindow(GetDlgItem(dlg,id_install),selected_update_available(state));
}
void update_release_labels(HWND dlg,const State& state) {
    const std::wstring stable=state.latest_tag.empty()?
        tr(state.russian,L"Not available / not checked",L"Нет данных / не проверено"):
        state.latest_tag;
    SetDlgItemTextW(dlg,id_stable_version,
        (std::wstring(tr(state.russian,L"Latest Stable: ",L"Последний Stable: "))+stable).c_str());
    std::wstring preview=tr(state.russian,
        L"Not available / not checked",L"Нет данных / не проверено");
    if(state.latest_preview) {
        const auto& b=*state.latest_preview;
        preview=L"v"+std::to_wstring(b.version.major)+L"."+
            std::to_wstring(b.version.minor)+L"."+
            std::to_wstring(b.version.patch)+L" RC"+
            std::to_wstring(b.rc)+L" (Build "+std::to_wstring(b.number)+L")";
    }
    SetDlgItemTextW(dlg,id_preview_version,
        (std::wstring(tr(state.russian,L"Latest Preview: ",L"Последний Preview: "))+preview).c_str());
}
void check_release(HWND dlg,State& state,bool forced) {
    if(!forced && (!state.automatic || !due_today()))return;
    EnableWindow(GetDlgItem(dlg,id_check),FALSE);
    EnableWindow(GetDlgItem(dlg,id_install),FALSE);
    put_status(dlg,tr(state.russian,L"Checking Stable and Preview/RC...",
                              L"Проверка Stable и Preview/RC..."));
    try {
        state.latest_tag=latest_release();
        const auto parsed=update::parse_version(narrow(state.latest_tag));
        state.stable_newer=parsed && (update::newer(*parsed,installed) ||
                           (ISO_WCX_RC_NUMBER>0 && *parsed==installed));
        state.stable_checked=true;
    }catch(...) {
        state.stable_checked=false;
        state.stable_newer=false;
        state.latest_tag.clear();
    }
    try {
        state.latest_preview=latest_preview_release();
        state.preview_newer=state.latest_preview &&
            preview_update::newer(*state.latest_preview,installed,
                                  ISO_WCX_RC_NUMBER,ISO_WCX_BUILD_NUMBER);
        state.preview_checked=true;
    }catch(...) {
        state.latest_preview.reset();
        state.preview_newer=false;
        state.preview_checked=false;
    }
    // Do not suppress tomorrow's automatic retry if the SELECTED channel
    // failed even though its other channel had a successful HTTP response.
    if(state.preview_channel?state.preview_checked:state.stable_checked)
        save_last_check();
    update_release_labels(dlg,state);
    update_channel_button(dlg,state);
    if(selected_update_available(state))
        put_status(dlg,tr(state.russian,
            state.preview_channel?L"New RC build available (manual GitHub download).":
                (release_key_configured()?L"New Stable available; signature verification required.":
                                         L"New Stable available; SHA-256 only with explicit consent."),
            state.preview_channel?L"Доступен новый RC (скачивание через GitHub).":
                (release_key_configured()?L"Доступна Stable-версия; требуется проверка подписи.":
                                         L"Доступна Stable-версия; только SHA-256 с подтверждением.")));
    else if(state.preview_channel && !state.preview_checked)
        put_status(dlg,tr(state.russian,
            L"Preview/RC check failed. Retry; Stable status may still be valid.",
            L"Ошибка проверки Preview/RC. Повторите; данные Stable могут быть актуальны."));
    else if(!state.preview_channel && !state.stable_checked)
        put_status(dlg,tr(state.russian,
            L"Stable check failed. Retry; Preview/RC status may still be valid.",
            L"Ошибка проверки Stable. Повторите; данные Preview/RC могут быть актуальны."));
    else put_status(dlg,tr(state.russian,
            L"No newer update in selected channel.",
            L"В выбранном канале новых версий нет."));
    EnableWindow(GetDlgItem(dlg,id_check),TRUE);
}
void download_and_offer(HWND dlg,State& state) {
    if(!selected_update_available(state))return;
    EnableWindow(GetDlgItem(dlg,id_install),FALSE);
    if(state.preview_channel){
        if(state.latest_preview){
            const auto url=preview_artifact_page(*state.latest_preview);
            const auto message=tr(state.russian,
                L"The Preview/RC ZIP is a GitHub Actions artifact, not a "
                L"SHA-256 checksum-checked Stable Release. Open the GitHub download page "
                L"and install the ZIP manually through Total Commander? "
                L"The running WCX is never overwritten by this dialog.",
                L"Архив Preview/RC находится в GitHub Actions, а не в "
                L"Stable Release с SHA-256. Открыть страницу скачивания "
                L"и вручную установить ZIP через Total Commander?");
            if(modern_dialog::confirm(dlg,modern_dialog::Tone::question,
                    L"ISO-WCX Preview/RC",
                    tr(state.russian,L"Preview build available",L"Доступна тестовая версия"),
                    message,
                    tr(state.russian,L"Open GitHub Actions",L"Открыть GitHub Actions"),
                    tr(state.russian,L"Not now",L"Не сейчас"),
                    tr(state.russian,L"RC ZIP installation is manual.",
                                     L"RC ZIP устанавливается вручную."))){
                const auto rc=reinterpret_cast<std::intptr_t>(
                    ShellExecuteW(dlg,L"open",url.c_str(),nullptr,nullptr,SW_SHOWNORMAL));
                put_status(dlg,rc>32?
                    tr(state.russian,L"GitHub RC artifact page opened. Install the ZIP manually.",
                                     L"Страница RC открыта. Установите ZIP вручную."):
                    tr(state.russian,L"Could not open GitHub RC artifact.",
                                     L"Не удалось открыть архив RC на GitHub."));
            }
        }
    }else if(!state.latest_tag.empty()){
        const bool checksum_only=std::string_view(ISO_WCX_RELEASE_P256_PUBLIC_KEY_HEX).empty();
        if(checksum_only && !modern_dialog::confirm(
                dlg,modern_dialog::Tone::warning,L"ISO-WCX Update",
                tr(state.russian,L"No trusted release key",L"Нет доверенного ключа выпуска"),
                tr(state.russian,
                   L"The ZIP will be checked against SHA-256 from the official GitHub release over HTTPS. "
                   L"This checks integrity, not publisher identity. Install the verified update after closing Total Commander?",
                   L"SHA-256 архива будет проверена по официальному выпуску GitHub через HTTPS. "
                   L"Это проверка целостности, а не подлинности издателя. Установить проверенное обновление после закрытия Total Commander?"),
                tr(state.russian,L"Install and restart",L"Установить и перезапустить"),
                tr(state.russian,L"Cancel",L"Отмена"),
                tr(state.russian,L"SHA-256 only, for this update. TC will close gracefully, update offline and restart. No association changes.",
                                 L"Только SHA-256 для этого обновления. TC штатно закроется, обновится и перезапустится. Привязки не изменяются."))){
            update_channel_button(dlg,state);
            return;
        }
        put_status(dlg,tr(state.russian,
              checksum_only?L"Downloading Stable; verifying SHA-256...":
                            L"Downloading Stable; verifying signature and SHA-256...",
              checksum_only?L"Скачивание Stable; проверка SHA-256...":
                            L"Скачивание Stable; проверка подписи и SHA-256..."));
        try {
            const auto candidate=download_verified_stable(state.latest_tag,checksum_only);
            const bool approved=checksum_only || modern_dialog::confirm(
                dlg,modern_dialog::Tone::success,L"ISO-WCX Update",
                tr(state.russian,L"Stable signature and checksum verified",
                                 L"Подпись и контрольная сумма Stable проверены"),
                tr(state.russian,L"Install the verified update and restart Total Commander?",
                                 L"Установить проверенное обновление и перезапустить Total Commander?"),
                tr(state.russian,L"Install and restart",L"Установить и перезапустить"),
                tr(state.russian,L"Later",L"Позже"),
                tr(state.russian,L"All TC windows must close. Existing associations are preserved.",
                                 L"Все окна TC должны закрыться. Существующие привязки сохраняются."));
            if(approved) {
                try {
                    require(ISO_WCX_RC_NUMBER==0,"automatic update from RC requires normal installer");
                    const auto previous=download_verified_stable(version_name(installed),checksum_only);
                    const update::ApprovedUpgrade approval{previous.tag,candidate.tag,
                        previous.digest,candidate.digest,checksum_only};
                    state.pending_worker.emplace(update::start_live_update(state.module,
                        {approval,previous.proof(),candidate.proof()}));
                    // Authorization is sent only after Settings exits.
                    EndDialog(dlg,0);
                    return;
                }catch(const std::exception& e) {
                    // Failed preflight never authorizes installed writes.
                    // No silent fallback and no concurrent INF install.
                    const auto reason=widen(e.what());
                    if(modern_dialog::confirm(dlg,modern_dialog::Tone::warning,L"ISO-WCX Update",
                        tr(state.russian,L"Direct update unavailable",L"Прямое обновление недоступно"),
                        reason,tr(state.russian,L"Select verified ZIP",L"Выделить проверенный ZIP"),
                        tr(state.russian,L"Cancel",L"Отмена"),
                        tr(state.russian,L"Normal INF installation may ask Associate. Press Enter on ZIP and restart TC.",
                                         L"Обычная INF-установка может запросить Associate. Нажмите Enter на ZIP и перезапустите TC."))){
                        state.verified_handoff=save_verified_stable(candidate);
                        EndDialog(dlg,0);
                        return;
                    }
                }
            }
            put_status(dlg,tr(state.russian,L"Update cancelled. Installed files unchanged.",
                                           L"Обновление отменено. Установленные файлы не изменены."));
        }catch(const std::exception& ex) {
            // Preserve the exact stage/reason locally, rather than presenting
            // every trust-policy or network failure as a bad SHA-256.
            std::wstring reason;
            try { reason=widen(ex.what()); }catch(...) {}
            put_status(dlg,tr(state.russian,
                  L"Stable update failed. See error details.",
                  L"Ошибка обновления Stable. См. подробности."));
            modern_dialog::notice(dlg,modern_dialog::Tone::error,
                L"ISO-WCX Update",
                tr(state.russian,L"Stable update unavailable",
                                 L"Не удалось подготовить Stable"),
                tr(state.russian,
                   L"The download or required verification failed. "
                   L"The installed plugin was not modified.",
                   L"Ошибка скачивания или обязательной проверки. Плагин не изменён."),
                reason);
        }catch(...) {
            put_status(dlg,tr(state.russian,L"Unexpected Stable update failure.",
                                          L"Неизвестная ошибка обновления Stable."));
            modern_dialog::notice(dlg,modern_dialog::Tone::error,L"ISO-WCX Update",
                tr(state.russian,L"Stable update unavailable",L"Не удалось подготовить Stable"),
                tr(state.russian,L"The installed plugin was not modified.",
                                 L"Плагин не изменён."));
        }
    }
    update_channel_button(dlg,state);
}

// The WCX host calls GetPackerCaps while loading its packer associations.
// User-invoked, in-process metadata export. Both dialogs are owned by
// ConfigurePacker; neither an EXE, service, mount nor helper DLL is needed.
// No image bytes are ever written; only a user-selected TXT destination.
std::wstring from_utf8(std::string_view value) {
    if(value.empty())return {};
    if(value.size()>static_cast<std::size_t>(INT_MAX))
        throw std::runtime_error("text is too long");
    const int length=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,
                    value.data(),static_cast<int>(value.size()),nullptr,0);
    if(length<=0)throw std::runtime_error("invalid UTF-8");
    std::wstring result(static_cast<std::size_t>(length),L'\0');
    if(!MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,value.data(),
            static_cast<int>(value.size()),result.data(),length))
        throw std::runtime_error("invalid UTF-8 conversion");
    return result;
}
std::optional<std::filesystem::path> choose_structure_image(
        HWND owner,const tc_image_selection::Selection& selection) {
    std::array<wchar_t,32768> name{};
    const auto initial=selection.directory.wstring();
    const auto selected=selection.image.wstring();
    if(!selected.empty() && selected.size()<name.size())
        std::copy(selected.begin(),selected.end(),name.begin());
    constexpr wchar_t filter[] =
        L"Disk images (*.iso;*.udf;*.wim;*.esd;*.swm;*.vhd;*.vhdx;*.img;*.ima)\0"
        L"*.iso;*.udf;*.wim;*.esd;*.swm;*.vhd;*.vhdx;*.img;*.ima;*.bif;*.mds;*.ccd;*.nrg;*.cue;*.cso;*.zso;*.chd\0"
        L"All files (*.*)\0*.*\0\0";
    OPENFILENAMEW ofn{};
    ofn.lStructSize=sizeof(ofn);
    ofn.hwndOwner=owner;
    ofn.lpstrFile=name.data();
    ofn.nMaxFile=static_cast<DWORD>(name.size());
    ofn.lpstrFilter=filter;
    ofn.lpstrInitialDir=initial.empty()?nullptr:initial.c_str();
    ofn.lpstrTitle=L"ISO-WCX - Select image to inspect";
    ofn.Flags=OFN_EXPLORER|OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|
              OFN_NOCHANGEDIR|OFN_HIDEREADONLY;
    if(!GetOpenFileNameW(&ofn)) {
        if(CommDlgExtendedError()!=0)
            throw std::runtime_error("Windows Open File dialog failed");
        return std::nullopt; // User cancelled.
    }
    return std::filesystem::path(name.data());
}
std::optional<std::filesystem::path> choose_structure_output(
        HWND owner,const std::filesystem::path& image) {
    std::array<wchar_t,32768> name{};
    const auto suggested=image.parent_path()/
                         (image.stem().wstring()+L"-ISO-WCX-Structure.txt");
    const auto txt=suggested.wstring();
    if(txt.size()>=name.size()-1)
        throw std::runtime_error("suggested report path is too long");
    std::copy(txt.begin(),txt.end(),name.begin());
    constexpr wchar_t filter[]=L"Text report (*.txt)\0*.txt\0All files (*.*)\0*.*\0\0";
    OPENFILENAMEW ofn{};
    ofn.lStructSize=sizeof(ofn);
    ofn.hwndOwner=owner;
    ofn.lpstrFile=name.data();
    ofn.nMaxFile=static_cast<DWORD>(name.size());
    ofn.lpstrFilter=filter;
    ofn.lpstrDefExt=L"txt";
    ofn.lpstrTitle=L"ISO-WCX - Export Image Structure";
    ofn.Flags=OFN_EXPLORER|OFN_OVERWRITEPROMPT|OFN_PATHMUSTEXIST|
              OFN_NOCHANGEDIR;
    if(!GetSaveFileNameW(&ofn)) {
        if(CommDlgExtendedError()!=0)
            throw std::runtime_error("Windows Save File dialog failed");
        return std::nullopt;
    }
    // Only text reports may be opened by ShellExecuteW after user approval.
    // Prevent a crafted file name from writing an executable script and
    // launching it from the success prompt.
    const std::filesystem::path output(name.data());
    auto extension=output.extension().wstring();
    for(auto& ch:extension)
        if(ch>=L'A' && ch<=L'Z')ch=static_cast<wchar_t>(ch-L'A'+L'a');
    if(extension!=L".txt")
        throw std::runtime_error("the structure report must be saved as .txt");
    return output;
}
void write_structure_atomically(const std::filesystem::path& image,
                                const std::filesystem::path& dest,
                                const std::string& report) {
    std::error_code ec;
    const bool target_exists=std::filesystem::exists(dest,ec);
    if(ec)throw std::runtime_error("cannot inspect report destination");
    if(target_exists) {
        const bool same=std::filesystem::equivalent(image,dest,ec);
        if(ec)throw std::runtime_error("cannot verify report destination identity");
        if(same)throw std::runtime_error("report destination is the source image");
    }
    const std::string payload=std::string("\xEF\xBB\xBF",3)+report;
    if(payload.size()>static_cast<std::size_t>(MAXDWORD))
        throw std::runtime_error("image structure report too large");
    static std::atomic<unsigned> serial{0};
    std::filesystem::path staged;
    HANDLE file=INVALID_HANDLE_VALUE;
    for(unsigned n=0;n<20;++n) {
        staged=dest;
        staged+=L".iso-wcx-"+
                std::to_wstring(GetCurrentProcessId())+L"-"+
                std::to_wstring(GetTickCount64())+L"-"+
                std::to_wstring(serial.fetch_add(1))+L".tmp";
        file=CreateFileW(staged.c_str(),GENERIC_WRITE,0,nullptr,
                         CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file!=INVALID_HANDLE_VALUE)break;
        const auto code=GetLastError();
        if(code!=ERROR_FILE_EXISTS && code!=ERROR_ALREADY_EXISTS)
            throw std::runtime_error("cannot create report staging file");
    }
    if(file==INVALID_HANDLE_VALUE)
        throw std::runtime_error("cannot reserve a unique report staging file");
    DWORD written=0;
    const bool success=WriteFile(file,payload.data(),
                     static_cast<DWORD>(payload.size()),&written,nullptr)!=FALSE &&
                     written==payload.size() &&
                     FlushFileBuffers(file)!=FALSE;
    CloseHandle(file);
    if(!success) {
        (void)DeleteFileW(staged.c_str());
        throw std::runtime_error("cannot write/flush image structure report");
    }
    if(!MoveFileExW(staged.c_str(),dest.c_str(),
                    MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) {
        (void)DeleteFileW(staged.c_str());
        throw std::runtime_error("cannot atomically finalize structure report");
    }
}
void export_structure_dialog(HWND dlg,bool ru,
                             const tc_image_selection::Selection& selection) {
    try {
        const auto image=choose_structure_image(dlg,selection);
        if(!image)return;
        const auto destination=choose_structure_output(dlg,*image);
        if(!destination)return;
        const auto image_size=std::filesystem::file_size(*image);
        const auto image_modified=std::filesystem::last_write_time(*image);
        put_status(dlg,tr(ru,L"Inspecting image (read-only)...",
                            L"Проверка образа (только чтение)..."));
        const HCURSOR previous=SetCursor(LoadCursorW(nullptr,IDC_WAIT));
        std::string report;
        try {
            report=build_image_structure_report(*image);
        }catch(...) {
            SetCursor(previous);
            throw;
        }
        SetCursor(previous);
        if(std::filesystem::file_size(*image)!=image_size ||
           std::filesystem::last_write_time(*image)!=image_modified)
            throw std::runtime_error("source image changed during export; report discarded");
        write_structure_atomically(*image,*destination,report);
        put_status(dlg,tr(ru,L"Structure report exported.",
                            L"Структура образа сохранена."));
        const std::wstring message=std::wstring(tr(ru,
            L"Structure exported (UTF-8). Image unchanged:\n",
            L"Структура сохранена (UTF-8). Образ не изменён:\n"))+
            destination->wstring()+L"\n\n"+
            tr(ru,L"Open report?",L"Открыть отчёт?");
        if(modern_dialog::confirm(dlg,modern_dialog::Tone::success,
                       L"ISO-WCX Export Image Structure",
                       tr(ru,L"Report exported",L"Отчёт сохранён"),message,
                       tr(ru,L"Open report",L"Открыть отчёт"),
                       tr(ru,L"Close",L"Закрыть"))) {
            (void)ShellExecuteW(dlg,L"open",destination->c_str(),nullptr,
                                nullptr,SW_SHOWNORMAL);
        }
    }catch(const std::exception& ex) {
        // Diagnostics must never throw while handling an exception from the
        // file picker or report writer (filesystem what() may be non-UTF-8).
        std::wstring reason;
        try{reason=from_utf8(ex.what());}catch(...){reason=L"Error detail unavailable";}
        const auto message=std::wstring(tr(ru,
                 L"Image structure export failed:\n",
                 L"Не удалось сохранить структуру образа:\n"))+reason;
        put_status(dlg,tr(ru,L"Structure export failed.",
                            L"Ошибка экспорта структуры."));
        modern_dialog::show(dlg,message.c_str(),L"ISO-WCX",MB_ICONERROR|MB_OK);
    }catch(...) {
        put_status(dlg,L"Structure export failed.");
        modern_dialog::show(dlg,L"Unexpected error while exporting image structure.",
                    L"ISO-WCX",MB_ICONERROR|MB_OK);
    }
}

// Do not block that path on DNS, HTTP, a modal dialog or file downloads.
// Background checks only run in the real Total Commander process.
std::atomic_bool background_started{false};

bool has_notified(const std::wstring& tag) {
    std::array<wchar_t,64> saved{};
    DWORD bytes=static_cast<DWORD>(saved.size()*sizeof(wchar_t));
    return RegGetValueW(HKEY_CURRENT_USER,registry_path,L"LastNotifiedTag",
               RRF_RT_REG_SZ,nullptr,saved.data(),&bytes)==ERROR_SUCCESS &&
           saved.back()==L'\0' && tag==saved.data();
}
void record_notified(const std::wstring& tag) {
    const DWORD bytes=static_cast<DWORD>((tag.size()+1)*sizeof(wchar_t));
    write_reg(L"LastNotifiedTag",REG_SZ,tag.c_str(),bytes);
}

DWORD WINAPI background_worker(LPVOID argument) {
    HMODULE module=static_cast<HMODULE>(argument);
    try {
        if(read_dword(L"UpdateChannel",0)) {
            const auto build=latest_preview_release();
            // Only mark the daily background check after GitHub responded
            // successfully. An offline/proxy failure must be retried when
            // Total Commander starts again, not hidden for 24 hours.
            save_last_check();
            if(build && preview_update::newer(*build,installed,
                             ISO_WCX_RC_NUMBER,ISO_WCX_BUILD_NUMBER)) {
                const std::wstring tag=L"preview-RC"+std::to_wstring(build->rc)+
                                       L"-B"+std::to_wstring(build->number);
                if(!has_notified(tag) && read_dword(L"AutoCheck",1)) {
                    record_notified(tag);
                    const auto message=std::wstring(tr(russian(),
                      L"New ISO-WCX Preview/RC: ",L"Новый ISO-WCX Preview/RC: "))+
                      L"RC"+std::to_wstring(build->rc)+L" Build "+
                      std::to_wstring(build->number)+
                      tr(russian(),L"\nOpen the GitHub Actions download page?",
                                   L"\nОткрыть загрузку на GitHub Actions?");
                    if(modern_dialog::confirm(nullptr,modern_dialog::Tone::information,
                            L"ISO-WCX Preview/RC",
                            tr(russian(),L"New Preview/RC build",L"Новая сборка Preview/RC"),
                            message,
                            tr(russian(),L"Open download page",L"Открыть загрузку"),
                            tr(russian(),L"Later",L"Позже"),
                            tr(russian(),L"No automatic RC installation.",
                                         L"RC не устанавливается автоматически."))){
                        const auto url=preview_artifact_page(*build);
                        (void)ShellExecuteW(nullptr,L"open",url.c_str(),
                                            nullptr,nullptr,SW_SHOWNORMAL);
                    }
                }
            }
        }else{
            const auto tag=latest_release();
            save_last_check();
            const auto parsed=update::parse_version(narrow(tag));
            if(parsed && (update::newer(*parsed,installed) ||
                          (ISO_WCX_RC_NUMBER>0 && *parsed==installed)) &&
               !has_notified(tag) && read_dword(L"AutoCheck",1)) {
                if(!release_key_configured()){
                    record_notified(tag);
                    offer_manual_stable(nullptr,russian(),tag);
                }else{
                const auto message=std::wstring(tr(russian(),
                  L"New Stable ISO-WCX: ",L"Новый ISO-WCX Stable: "))+tag+
                  tr(russian(),
                     L"\nDownload and verify the signature and SHA-256? Confirm install in TC.",
                     L"\nСкачать и проверить подпись и SHA-256? Установка через TC.");
                if(modern_dialog::confirm(nullptr,modern_dialog::Tone::information,
                          L"ISO-WCX Update",
                          tr(russian(),L"New Stable release",L"Новая Stable-версия"),
                          message,
                          tr(russian(),L"Download and verify",L"Скачать и проверить"),
                          tr(russian(),L"Later",L"Позже"),
                          tr(russian(),L"Install through Total Commander with confirmation.",
                                       L"Установка подтверждается в Total Commander."))){
                    try {
                    const auto verified=save_verified_archive(tag);
                    record_notified(tag);
                    // A background "Download and verify" consent is not
                    // consent to open the installer. Escape and Later keep
                    // the verified ZIP on disk without launching anything.
                    if(modern_dialog::confirm(nullptr,modern_dialog::Tone::success,
                            L"ISO-WCX Update",
                            tr(russian(),L"Stable ZIP verified",
                                         L"Stable ZIP проверен"),
                            tr(russian(),
                               L"The archive was downloaded and verified. "
                               L"Select the ZIP in Total Commander?",
                               L"Архив скачан и проверен. "
                               L"Выделить ZIP в Total Commander?"),
                            tr(russian(),L"Select ZIP in TC",L"Выделить ZIP в TC"),
                            tr(russian(),L"Later",L"Позже"),
                            tr(russian(),
                               L"Press Enter on the selected ZIP to start installation in TC. "
                               L"Restart all TC instances afterward.",
                               L"Нажмите Enter на ZIP для установки в TC. "
                               L"Затем перезапустите все окна TC.")))
                        select_verified_zip(nullptr,verified,russian());
                    }catch(const std::exception&){
                        // Keep the tag eligible for a later retry; do not
                        // silently fall back to an unauthenticated installer.
                        modern_dialog::notice(nullptr,modern_dialog::Tone::error,
                            L"ISO-WCX Update",
                            tr(russian(),L"Stable verification failed",L"Ошибка проверки Stable"),
                            tr(russian(),L"Download or signature/checksum verification failed. No installer was opened.",
                                         L"Ошибка скачивания или проверки подписи/контрольной суммы. Установщик не открыт."));
                    }
                }else record_notified(tag);
                }
            }
        }
    }catch(const std::exception&){
        // Network failures or missing/expired RC artifacts must not affect WCX.
    }
    FreeLibraryAndExitThread(module,0);
    return 0;
}

INT_PTR CALLBACK dialog_proc(HWND dlg,UINT msg,WPARAM wp,LPARAM lp) {
    auto* state=reinterpret_cast<State*>(GetWindowLongPtrW(dlg,DWLP_USER));
    switch(msg) {
    case WM_INITDIALOG: {
        state=reinterpret_cast<State*>(lp);
        SetWindowLongPtrW(dlg,DWLP_USER,lp);
        const auto title=L"ISO-WCX "+version_name(installed)+L" - Settings";
        SetWindowTextW(dlg,title.c_str());
        state->russian=russian();
        state->automatic=read_dword(L"AutoCheck",1);
        state->preview_channel=read_dword(L"UpdateChannel",0);
        add_control(dlg,L"STATIC",L"",SS_LEFT,id_status,12,10,340,38);
        add_control(dlg,L"BUTTON",tr(state->russian,
             L"Do not check for updates automatically",
             L"Не проверять обновления автоматически"),
             BS_AUTOCHECKBOX|WS_TABSTOP,id_never,12,53,330,18);
        add_control(dlg,L"STATIC",tr(state->russian,
             L"Update channel:",L"Канал обновлений:"),
             SS_LEFT,0,12,81,97,18);
        add_control(dlg,L"COMBOBOX",L"",
             CBS_DROPDOWNLIST|WS_VSCROLL|WS_TABSTOP,
             id_channel,114,77,238,130);
        if(const auto channel=GetDlgItem(dlg,id_channel)){
            SendMessageW(channel,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(
                tr(state->russian,
                    release_key_configured()?L"Stable (signed verification)":L"Stable (SHA-256 only)",
                    release_key_configured()?L"Stable (проверка подписи)":L"Stable (только SHA-256)")));
            SendMessageW(channel,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(
                tr(state->russian,L"Preview / Release Candidate (RC)",
                                   L"Preview / Release Candidate (RC)")));
            SendMessageW(channel,CB_SETCURSEL,state->preview_channel?1:0,0);
        }
        add_control(dlg,L"STATIC",L"",SS_LEFT,id_stable_version,12,105,340,17);
        add_control(dlg,L"STATIC",L"",SS_LEFT,id_preview_version,12,125,340,17);
        add_control(dlg,L"BUTTON",tr(state->russian,L"Check now",
             L"Проверить сейчас"),BS_PUSHBUTTON|WS_TABSTOP,
             id_check,12,148,105,25);
        add_control(dlg,L"BUTTON",tr(state->russian,L"Install update",
             L"Установить обновление"),BS_PUSHBUTTON|WS_TABSTOP,
             id_install,125,148,117,25);
        add_control(dlg,L"BUTTON",tr(state->russian,L"Close",L"Закрыть"),
             BS_DEFPUSHBUTTON|WS_TABSTOP,IDCANCEL,252,148,100,25);
        add_control(dlg,L"BUTTON",tr(state->russian,
             L"Export Image Structure...",L"Экспорт структуры образа..."),
             BS_PUSHBUTTON|WS_TABSTOP,id_export,12,182,340,26);
        add_control(dlg,L"BUTTON",tr(state->russian,
             L"Export diagnostics...",L"Экспорт диагностики..."),
             BS_PUSHBUTTON|WS_TABSTOP,id_diag_export,12,215,163,26);
        add_control(dlg,L"BUTTON",tr(state->russian,
             L"Review on GitHub...",L"Отправить на GitHub..."),
             BS_PUSHBUTTON|WS_TABSTOP,id_diag_github,181,215,171,26);
        add_control(dlg,L"STATIC",tr(state->russian,
             L"Failed area:",L"Операция:"),SS_LEFT,0,12,248,88,18);
        add_control(dlg,L"COMBOBOX",L"",
             CBS_DROPDOWNLIST|WS_VSCROLL|WS_TABSTOP,
             id_universal_type,102,245,250,140);
        if(const auto types=GetDlgItem(dlg,id_universal_type)) {
            const wchar_t* en[]={
                L"ISO file copy (F5)",L"WIM file copy (F5)",L"ISO/UDF edit",
                L"WIM mount / commit",L"Read / extract",L"Other"
            };
            const wchar_t* ru[]={
                L"ISO копирование (F5)",L"WIM копирование (F5)",L"ISO/UDF изменение",
                L"WIM mount / commit",L"Чтение / извлечение",L"Другое"
            };
            for(unsigned i=0;i<6;++i)
                SendMessageW(types,CB_ADDSTRING,0,
                    reinterpret_cast<LPARAM>(state->russian?ru[i]:en[i]));
            SendMessageW(types,CB_SETCURSEL,0,0);
        }
        add_control(dlg,L"BUTTON",tr(state->russian,
             L"Save in shared diagnostics queue (local)...",
             L"Сохранить в общую очередь диагностики..."),
             BS_PUSHBUTTON|WS_TABSTOP,id_universal_save,12,275,340,26);
        add_control(dlg,L"BUTTON",tr(state->russian,
             L"Check WCX F5 registration (159)...",
             L"Проверить регистрацию F5 (159)..."),
             BS_PUSHBUTTON|WS_TABSTOP,id_tc_assoc_check,12,308,340,26);
        add_control(dlg,L"BUTTON",tr(state->russian,
             L"Check & Fix WCX Associations...",
             L"Проверить и исправить привязки WCX..."),
             BS_PUSHBUTTON|WS_TABSTOP,id_tc_assoc_fix,12,341,340,26);
        adjust_settings_viewport(dlg,*state);
        CheckDlgButton(dlg,id_never,
              state->automatic?BST_UNCHECKED:BST_CHECKED);
        update_release_labels(dlg,*state);
        update_channel_button(dlg,*state);
        put_status(dlg,std::wstring(tr(state->russian,
              L"Installed ISO-WCX ",L"Установлен ISO-WCX "))+
              version_name(installed));
        if(state->automatic && due_today())
            PostMessageW(dlg,check_later,0,0);
        return TRUE;
    }
    case check_later:
        if(state)check_release(dlg,*state,false);
        return TRUE;
    case WM_VSCROLL:
    case WM_HSCROLL: {
        if(!state || lp)return FALSE;
        const int bar=msg==WM_VSCROLL?SB_VERT:SB_HORZ;
        RECT client{};
        if(!GetClientRect(dlg,&client))return FALSE;
        const int page=bar==SB_VERT?client.bottom:client.right;
        const int step=std::max(12,page/16);
        int delta=0;
        switch(LOWORD(wp)){
        case SB_LINEUP: delta=-step;break;
        case SB_LINEDOWN: delta=step;break;
        case SB_PAGEUP: delta=-std::max(step,page-step);break;
        case SB_PAGEDOWN: delta=std::max(step,page-step);break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: {
            SCROLLINFO info{};
            info.cbSize=sizeof(info);
            info.fMask=SIF_TRACKPOS;
            if(GetScrollInfo(dlg,bar,&info))
                delta=info.nTrackPos-(bar==SB_VERT?state->scroll_y:state->scroll_x);
            break;
        }
        case SB_TOP:
            delta=-(bar==SB_VERT?state->scroll_y:state->scroll_x);break;
        case SB_BOTTOM:
            delta=(bar==SB_VERT?state->content_height:state->content_width);break;
        default:break;
        }
        scroll_settings(dlg,*state,bar,delta);
        return TRUE;
    }
    case WM_MOUSEWHEEL: {
        if(!state)return FALSE;
        state->wheel_remainder+=GET_WHEEL_DELTA_WPARAM(wp);
        const int notches=state->wheel_remainder/WHEEL_DELTA;
        state->wheel_remainder-=notches*WHEEL_DELTA;
        if(notches)scroll_settings(dlg,*state,SB_VERT,-notches*40);
        return TRUE;
    }
    case WM_COMMAND: {
        if(!state)return FALSE;
        if(HIWORD(wp)==BN_SETFOCUS || HIWORD(wp)==CBN_SETFOCUS)
            scroll_control_into_view(dlg,*state,reinterpret_cast<HWND>(lp));
        const int cmd=LOWORD(wp);
        // High-DPI focus scrolling uses BS_NOTIFY; that causes BN_SETFOCUS
        // and BN_KILLFOCUS WM_COMMAND events for every button.  These events
        // are NOT button clicks. Treating them as clicks repeatedly opened
        // ISO-WCX-TC-Associations.txt each time Notepad lost focus, and could
        // also re-schedule the association repair after a dialog closed.
        //
        // Only a genuine BN_CLICKED from our own direct child action button
        // can start downloads, exports, repairs or any other side effects.
        const bool action_button=
            cmd==id_check || cmd==id_install || cmd==id_export ||
            cmd==id_diag_export || cmd==id_diag_github ||
            cmd==id_tc_assoc_check || cmd==id_tc_assoc_fix ||
            cmd==id_universal_save;
        if(action_button &&
           !settings_command::is_button_click(
               HIWORD(wp),
               lp!=0 && reinterpret_cast<HWND>(lp)==GetDlgItem(dlg,cmd)))
            return TRUE;
        if(cmd==id_never && HIWORD(wp)==BN_CLICKED) {
            state->automatic=IsDlgButtonChecked(dlg,id_never)!=BST_CHECKED;
            save_automatic(state->automatic);
            return TRUE;
        }
        if(cmd==id_channel && HIWORD(wp)==CBN_SELCHANGE){
            const auto index=SendDlgItemMessageW(dlg,id_channel,CB_GETCURSEL,0,0);
            state->preview_channel=index==1;
            const DWORD value=state->preview_channel?1u:0u;
            write_reg(L"UpdateChannel",REG_DWORD,&value,sizeof(value));
            update_channel_button(dlg,*state);
            put_status(dlg,tr(state->russian,
                state->preview_channel?L"Preview/RC selected. Only manual RC installation is offered.":
                    (release_key_configured()?L"Stable selected. Signature and SHA-256 required.":
                                              L"Stable selected. Explicit consent for SHA-256 only."),
                state->preview_channel?L"Выбран Preview/RC: установка вручную через GitHub.":
                    (release_key_configured()?L"Выбран Stable: обязательная проверка подписи и SHA-256.":
                                              L"Выбран Stable: только SHA-256 с подтверждением.")));
            return TRUE;
        }
        if(cmd==id_check) {check_release(dlg,*state,true);return TRUE;}
        if(cmd==id_install) {download_and_offer(dlg,*state);return TRUE;}
        if(cmd==id_export) {
            export_structure_dialog(dlg,state->russian,state->export_selection);
            return TRUE;
        }
        if(cmd==id_diag_export) {
            const auto report=diagnostics::export_report();
            if(report.empty()) {
                modern_dialog::show(dlg,tr(state->russian,
                    L"Could not export diagnostics to LOCALAPPDATA.",
                    L"Не удалось экспортировать диагностику в LOCALAPPDATA."),
                    L"ISO-WCX Diagnostics",MB_OK|MB_ICONERROR);
            } else {
                ShellExecuteW(dlg,L"open",report.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
                put_status(dlg,tr(state->russian,
                    L"Local diagnostic summary created. Nothing was sent.",
                    L"Локальный отчёт создан. Данные никуда не отправлялись."));
            }
            return TRUE;
        }
        if(cmd==id_diag_github) {
            const auto opened=diagnostics::open_github_issue();
            if(opened)
                modern_dialog::show(dlg,tr(state->russian,
                    L"Review the prefilled, sanitized report in your browser, then submit the GitHub issue yourself. No data was sent by the plugin.",
                    L"Проверьте обезличенный отчёт в браузере и подтвердите создание Issue самостоятельно. Плагин ничего не отправлял."),
                    L"ISO-WCX Diagnostics",MB_OK|MB_ICONINFORMATION);
            else
                modern_dialog::show(dlg,tr(state->russian,
                    L"Could not open GitHub. Use Export diagnostics instead.",
                    L"Не удалось открыть GitHub. Используйте экспорт диагностики."),
                    L"ISO-WCX Diagnostics",MB_OK|MB_ICONWARNING);
            return TRUE;
        }
        if(cmd==id_tc_assoc_fix) {
            std::wstring status;
            if(offer_association_fix(dlg,state->module,state->russian,status))
                put_status(dlg,status);
            return TRUE;
        }
        if(cmd==id_tc_assoc_check) {
            const auto report=export_tc_registration_audit();
            if(report.empty()) {
                modern_dialog::show(dlg,tr(state->russian,
                    L"Cannot read Total Commander registrations or write the report.",
                    L"Не удалось прочитать регистрации Total Commander или записать отчёт."),
                    L"ISO-WCX WCX Registration",MB_OK|MB_ICONWARNING);
            } else {
                ShellExecuteW(dlg,L"open",report.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
                put_status(dlg,tr(state->russian,
                    L"Read-only WCX registration report created. No settings changed.",
                    L"Отчёт о привязках WCX создан. Настройки не изменялись."));
            }
            return TRUE;
        }
        if(cmd==id_universal_save) {
            const auto control=GetDlgItem(dlg,id_universal_type);
            const auto index=control?SendMessageW(control,CB_GETCURSEL,0,0):CB_ERR;
            if(index==CB_ERR || index<0 || index>5)return TRUE;
            const auto category=static_cast<universal_diagnostics::Category>(index);
            const auto prompt=tr(state->russian,
                L"Save a selected operation category to the local "
                L"UniversalDiagnostics queue? Only fixed sanitized metadata "
                L"will be stored. Nothing is transmitted.",
                L"Сохранить категорию операции в локальную очередь "
                L"UniversalDiagnostics? Только обезличенные технические "
                L"поля. Передача по сети не выполняется.");
            if(!modern_dialog::confirm(dlg,modern_dialog::Tone::question,
                           L"ISO-WCX Diagnostics",
                           tr(state->russian,L"Save local diagnostic record?",
                                             L"Сохранить локальную диагностику?"),
                           prompt,
                           tr(state->russian,L"Save locally",L"Сохранить"),
                           tr(state->russian,L"Cancel",L"Отмена")))return TRUE;
            std::wstring message;
            const bool success=universal_diagnostics::capture_local(
                category,installed.major,installed.minor,installed.patch,message);
            put_status(dlg,message);
            modern_dialog::show(dlg,message.c_str(),L"ISO-WCX Diagnostics",
                        MB_OK|(success?MB_ICONINFORMATION:MB_ICONWARNING));
            return TRUE;
        }
        // Esc/Enter can arrive without a child HWND and must keep working.
        // Focus notifications from the native Close pushbutton, however,
        // must not dismiss Configure merely because BS_NOTIFY is enabled.
        if((cmd==IDCANCEL || cmd==IDOK) && lp!=0 &&
           !settings_command::is_button_click(
               HIWORD(wp),
               reinterpret_cast<HWND>(lp)==GetDlgItem(dlg,cmd)))
            return TRUE;
        if(cmd==IDCANCEL || cmd==IDOK) {EndDialog(dlg,0);return TRUE;}
        break;
    }
    case WM_CLOSE:
        EndDialog(dlg,0);return TRUE;
    }
    return FALSE;
}
} // namespace


void schedule_update_check() {
    // WCX methods are called for every archive and possibly in parallel.
    // Decide once per process before opening the registry or allocating the
    // 64-KiB executable-path buffer, so archive I/O stays fast.
    if(background_started.exchange(true,std::memory_order_relaxed))
        return;
    // With a non-TC host (e.g. the DLL loader smoke test), never start an
    // update worker or show unsolicited user-interface dialogs.
    std::array<wchar_t,32768> executable{};
    const DWORD length=GetModuleFileNameW(nullptr,executable.data(),
                                          static_cast<DWORD>(executable.size()));
    if(!length || length>=executable.size() ||
       !totalcmd_path(std::wstring_view(executable.data(),length)) ||
       !read_dword(L"AutoCheck",1) || !due_today())
        return;

    HMODULE module=nullptr;
    // Keep the WCX DLL resident until its own asynchronous code returns.
    // Otherwise a user could unload the plugin during an HTTP request.
    if(!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(&background_started),&module))
        return;
    // A failed network request must not suppress updates for the next day:
    // the detached worker records LastCheckUnix only after HTTP succeeds.
    HANDLE thread=CreateThread(nullptr,0,background_worker,module,0,nullptr);
    if(!thread) {
        FreeLibrary(module);
        return;
    }
    CloseHandle(thread);
}

void configure_updates(HWND parent,HINSTANCE instance) {
    // Zero-child dialog template; dynamically created controls scale with the
    // user's dialog font and avoid maintaining a separate .rc resource file.
    alignas(DWORD) std::array<std::uint8_t,256> raw{};
    const auto store32=[&](std::size_t at,DWORD v){std::memcpy(raw.data()+at,&v,sizeof(v));};
    const auto store16=[&](std::size_t at,WORD v){std::memcpy(raw.data()+at,&v,sizeof(v));};
    // DS_SHELLFONT uses a modern dialog font and consistent DPI-aware dialog
    // units. Child controls inherit that font instead of overriding it.
    store32(0,WS_POPUP|WS_CAPTION|WS_SYSMENU|DS_MODALFRAME|DS_CENTER|DS_SHELLFONT);
    store32(4,0);store16(8,0);store16(10,0);store16(12,0);
    store16(14,367);store16(16,382);store16(18,0);store16(20,0);
    constexpr wchar_t caption[]=L"ISO-WCX Settings";
    constexpr wchar_t face[]=L"Segoe UI";
    std::memcpy(raw.data()+22,caption,sizeof(caption));
    constexpr auto font_offset=22+sizeof(caption);
    static_assert(font_offset+sizeof(WORD)+sizeof(face)<=256);
    store16(font_offset,9);
    std::memcpy(raw.data()+font_offset+sizeof(WORD),face,sizeof(face));
    State state{};
    state.module=instance;
    // Snapshot the owning TC panel before Settings changes focus.
    state.export_selection=tc_image_selection::capture(parent,instance);
    (void)DialogBoxIndirectParamW(instance,
        reinterpret_cast<const DLGTEMPLATE*>(raw.data()),
        parent,dialog_proc,reinterpret_cast<LPARAM>(&state));
    if(state.pending_worker) {
        try {
            state.pending_worker->authorize();
            // Settings can be entered from TC's modal Pack Files dialog.
            // Installation authorization includes abandoning that unstarted
            // packing request. Close ONLY the recognized same-process
            // TDLGZIP owner, never an arbitrary window or a progress dialog.
            // Post, rather than send, so ConfigurePacker can unwind first.
            for(HWND w=parent;w;w=GetParent(w)) {
                DWORD pid=0;
                GetWindowThreadProcessId(w,&pid);
                if(pid!=GetCurrentProcessId())break;
                wchar_t cls[64]{};
                if(GetClassNameW(w,cls,64)>0 &&
                   CompareStringOrdinal(cls,-1,L"TDLGZIP",-1,TRUE)==CSTR_EQUAL &&
                   IsWindowEnabled(w)) {
                    PostMessageW(w,WM_CLOSE,0,0);
                    break;
                }
            }
        }
        catch(const std::exception& e){
            const auto message=widen(e.what());
            MessageBoxW(parent,message.c_str(),L"ISO-WCX Update",MB_OK|MB_ICONWARNING);
        }
    }else if(state.verified_handoff)
        select_verified_zip(parent,*state.verified_handoff,state.russian);
}
} // namespace iso_wcx
#endif
