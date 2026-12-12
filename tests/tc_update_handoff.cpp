#include "iso_wcx/tc_update_handoff.hpp"
#include <iostream>
int main(){
    using iso_wcx::tc_update_handoff::select_archive_arguments;
    if(select_archive_arguments(L"C:\\A space\\ISO-WCX-v0.21.5.zip")!=
       L"/O0 /T /A /P=L /L=\"C:\\A space\\ISO-WCX-v0.21.5.zip\"")return 1;
    for(auto path:{L"relative.zip",L"C:relative.zip",L"C:\\x.dll",L"C:\\a\".zip",
                   L"C:\\a\n.zip",L"\\\\server\\file.zip"}){
        try{(void)select_archive_arguments(path);return 2;}
        catch(const std::runtime_error&){}
    }
    std::cout<<"PASS: exact existing-instance ZIP selection and invalid path refusal\n";
}
