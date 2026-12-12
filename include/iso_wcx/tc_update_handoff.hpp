#pragma once
#include <stdexcept>
#include <string>
#include <string_view>
namespace iso_wcx::tc_update_handoff {
// TC 10.52+: /O0 prevents creating an additional TC instance.
// /A places the caret on the archive rather than navigating inside it;
// /T opens a new tab, preserving the existing left-panel contents.
// The user must press Enter.
// https://ghisler.ch/wiki/index.php?title=Command_line_parameters
inline std::wstring select_archive_arguments(std::wstring_view zip) {
    if(zip.size()<8 ||
       !((zip[0]>=L'A' && zip[0]<=L'Z') || (zip[0]>=L'a' && zip[0]<=L'z')) ||
       zip[1]!=L':' || (zip[2]!=L'\\' && zip[2]!=L'/') ||
       zip.substr(zip.size()-4)!=L".zip" ||
       zip.find_first_of(L"\"\r\n")!=std::wstring_view::npos ||
       zip.find(L'\0')!=std::wstring_view::npos)
        throw std::runtime_error("invalid absolute update ZIP path");
    return L"/O0 /T /A /P=L /L=\""+std::wstring(zip)+L"\"";
}
}
