#include "iso_wcx/tc_image_selection.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
using namespace iso_wcx::tc_image_selection;
namespace {
std::wstring directory, left_file=L"left.iso", right_file=L"right.WIM";
wchar_t active=L'L';
bool respond=true, malformed=false;
void need(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}
LRESULT CALLBACK host_proc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    if(msg!=WM_COPYDATA)return DefWindowProcW(hwnd,msg,wp,lp);
    const auto* data=reinterpret_cast<const COPYDATASTRUCT*>(lp);
    if(!respond || !data || data->dwData!='G'+256u*'W' ||
       !data->lpData || data->cbData<2 || data->cbData>3)return FALSE;
    const auto* chars=static_cast<const char*>(data->lpData);
    if(chars[data->cbData-1]!='\0')return FALSE;
    const auto command=std::string_view(chars,data->cbData-1);
    std::wstring answer;
    if(command=="A")answer=active;
    else if(command=="LP" || command=="RP")answer=directory;
    else if(command=="LN")answer=left_file;
    else if(command=="RN")answer=right_file;
    else return FALSE;
    COPYDATASTRUCT reply{'R'+256u*'W',
        static_cast<DWORD>((answer.size()+1)*sizeof(wchar_t)),answer.data()};
    if(malformed)reply.cbData=1;
    return SendMessageW(reinterpret_cast<HWND>(wp),WM_COPYDATA,
                        reinterpret_cast<WPARAM>(hwnd),reinterpret_cast<LPARAM>(&reply));
}
}
int main() {
    const auto module=GetModuleHandleW(nullptr);
    const auto root=std::filesystem::temp_directory_path()/
        (L"iso-wcx-selection-"+std::to_wstring(GetCurrentProcessId()));
    HWND host=nullptr;
    bool registered=false;
    try {
        need(std::filesystem::create_directory(root),"cannot create test directory");
        directory=root.wstring();
        left_file=L"\u05d3\u05dc.iso";
        std::ofstream(root/left_file,std::ios::binary).put('L');
        std::ofstream(root/right_file,std::ios::binary).put('R');
        std::ofstream(root/L"notes.txt",std::ios::binary).put('N');
        std::filesystem::create_directory(root/L"folder.iso");
        WNDCLASSW wc{};
        wc.hInstance=module;wc.lpfnWndProc=host_proc;wc.lpszClassName=L"TTOTAL_CMD";
        registered=RegisterClassW(&wc)!=0;
        need(registered,"cannot register host test class");
        host=CreateWindowExW(0,wc.lpszClassName,L"test",WS_OVERLAPPED,0,0,0,0,
                            nullptr,nullptr,module,nullptr);
        need(host!=nullptr,"cannot create host test window");
        need(capture(host,module).image==root/left_file,"Unicode left caret not selected");
        active=L'R';
        need(capture(host,module).image==root/right_file,"right caret not selected");
        for(const auto* invalid:{L"notes.txt",L"..",L"..\\left.iso",
                                 L"missing.iso",L"folder.iso",L"X:other.iso"}) {
            right_file=invalid;
            const auto result=capture(host,module);
            need(result.image.empty() && result.directory==root,"invalid image preselected");
        }
        respond=false;
        need(capture(host,module).image.empty(),"missing reply must allow manual browse");
        respond=true;malformed=true;
        need(capture(host,module).image.empty(),"malformed reply must not preselect");
        need(capture(nullptr,module).image.empty(),"null owner must not preselect");
        DestroyWindow(host);host=nullptr;
        UnregisterClassW(wc.lpszClassName,module);registered=false;
        std::filesystem::remove_all(root);
        std::cout<<"PASS: TC caret selection, Unicode, both panels and safe fallbacks\n";
        return 0;
    }catch(const std::exception& e) {
        if(host)DestroyWindow(host);
        if(registered)UnregisterClassW(L"TTOTAL_CMD",module);
        std::error_code ec;std::filesystem::remove_all(root,ec);
        std::cerr<<e.what()<<'\n';return 1;
    }
}
