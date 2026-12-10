#pragma once
// Total Commander Unicode WM_COPYDATA queries: GW -> RW.
// https://www.ghisler.ch/wiki/index.php?title=List_of_changes_(version_7.56a_-_8.0)
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace iso_wcx::tc_image_selection {
struct Selection {
    std::filesystem::path directory;
    std::filesystem::path image;
};

inline bool image_extension(std::wstring ext) {
    for(auto& c:ext)if(c>=L'A' && c<=L'Z')c+=L'a'-L'A';
    constexpr std::wstring_view allowed[]={
        L".iso",L".udf",L".wim",L".esd",L".swm",L".vhd",L".vhdx",
        L".img",L".ima",L".bif",L".mds",L".ccd",L".nrg",L".cue",
        L".cso",L".zso",L".chd"};
    return std::any_of(std::begin(allowed),std::end(allowed),
                       [&](auto e){return ext==e;});
}

inline Selection resolve(std::wstring_view path,std::wstring_view leaf) {
    Selection result;
    if(path.empty() || path.find(L'\0')!=path.npos ||
       path.find_first_of(L"*?")!=path.npos)return result;
    std::error_code ec;
    const std::filesystem::path directory(path);
    if(!directory.is_absolute() ||
       !std::filesystem::is_directory(directory,ec) || ec)return result;
    result.directory=directory;
    if(leaf.empty() || leaf==L"." || leaf==L".." ||
       leaf.find_first_of(L"\\/:*?\"<>|")!=leaf.npos ||
       std::any_of(leaf.begin(),leaf.end(),[](wchar_t c){return c<32;}))
        return result;
    const std::filesystem::path filename(leaf);
    if(!image_extension(filename.extension().wstring()))return result;
    auto candidate=directory/filename;
    if(std::filesystem::is_regular_file(candidate,ec) && !ec)
        result.image=std::move(candidate);
    return result;
}

namespace detail {
constexpr wchar_t receiver_class[]=L"ISO-WCX.ImageSelection.Reply.1";
constexpr ULONG_PTR query_id='G'+256u*'W', reply_id='R'+256u*'W';
struct Reply {
    HWND host=nullptr;
    std::array<wchar_t,32768> chars{};
    std::size_t length=0;
    bool received=false;
};
inline LRESULT CALLBACK receive(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg==WM_NCCREATE) {
        const auto* create=reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,
                         reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    if(msg==WM_COPYDATA) {
        auto* reply=reinterpret_cast<Reply*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        const auto* data=reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if(!reply || reply->received || reinterpret_cast<HWND>(wp)!=reply->host ||
           !data || data->dwData!=reply_id || !data->lpData ||
           !data->cbData || data->cbData%sizeof(wchar_t) ||
           data->cbData>sizeof(reply->chars))return FALSE;
        std::memcpy(reply->chars.data(),data->lpData,data->cbData);
        auto count=static_cast<std::size_t>(data->cbData)/sizeof(wchar_t);
        if(count && reply->chars[count-1]==0)--count;
        if(std::find(reply->chars.begin(),reply->chars.begin()+count,L'\0')!=
           reply->chars.begin()+count)return FALSE;
        reply->length=count;
        reply->received=true;
        return TRUE;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
struct Receiver {
    HINSTANCE module;
    ATOM atom=0;
    HWND window=nullptr;
    Reply reply;
    Receiver(HWND host,HINSTANCE instance):module(instance) {
        reply.host=host;
        WNDCLASSW wc{};
        wc.lpfnWndProc=receive;
        wc.hInstance=module;
        wc.lpszClassName=receiver_class;
        atom=RegisterClassW(&wc);
        if(atom)window=CreateWindowExW(0,receiver_class,L"",0,0,0,0,0,
                                       HWND_MESSAGE,nullptr,module,&reply);
    }
    ~Receiver() {
        if(window)DestroyWindow(window);
        if(atom)UnregisterClassW(receiver_class,module);
    }
    Receiver(const Receiver&)=delete;
    Receiver& operator=(const Receiver&)=delete;
    std::wstring query(char first,char second=0) {
        if(!window)return {};
        reply.received=false;
        reply.length=0;
        char command[]={first,second,0};
        // TC expects an ANSI command string including its terminating NUL,
        // even for the Unicode response variant.
        COPYDATASTRUCT data{query_id,second?3u:2u,command};
        DWORD_PTR ignored=0;
        if(!SendMessageTimeoutW(reply.host,WM_COPYDATA,
            reinterpret_cast<WPARAM>(window),reinterpret_cast<LPARAM>(&data),
            SMTO_ABORTIFHUNG|SMTO_ERRORONEXIT,1000,&ignored) ||
            !reply.received)return {};
        return std::wstring(reply.chars.data(),reply.length);
    }
};
} // namespace detail

inline Selection capture(HWND owner,HINSTANCE instance) noexcept {
    try {
        if(!owner || !instance)return {};
        HWND host=GetAncestor(owner,GA_ROOT);
        // A configuration dialog can be owned by TC; Delphi may also
        // have a hidden application window above the visible TC window.
        // Follow only the supplied owner chain, never FindWindow.
        for(unsigned depth=0;host && depth<16;++depth) {
            wchar_t name[64]{};
            if(GetClassNameW(host,name,64) &&
               std::wstring_view(name)==L"TTOTAL_CMD")break;
            host=GetWindow(host,GW_OWNER);
        }
        wchar_t name[64]{};
        if(!host || !GetClassNameW(host,name,64) ||
           std::wstring_view(name)!=L"TTOTAL_CMD")return {};
        DWORD pid=0;
        const auto thread=GetWindowThreadProcessId(host,&pid);
        if(pid!=GetCurrentProcessId() || thread!=GetCurrentThreadId())return {};
        detail::Receiver receiver(host,instance);
        const auto active=receiver.query('A');
        if(active!=L"L" && active!=L"R")return {};
        const auto panel=static_cast<char>(active[0]);
        const auto directory=receiver.query(panel,'P');
        const auto filename=receiver.query(panel,'N');
        if(receiver.query('A')!=active)return {};
        return resolve(directory,filename);
    } catch(...) {
        return {};
    }
}
} // namespace iso_wcx::tc_image_selection
#endif
