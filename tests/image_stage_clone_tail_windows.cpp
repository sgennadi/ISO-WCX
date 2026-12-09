// Verify the unaligned tail independently of filesystem clone support.
#include "iso_wcx/image_stage_clone.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

namespace fs=std::filesystem;
void require(bool ok,const char* why) {
    if(!ok)throw std::runtime_error(why);
}
void put(const fs::path& p,const std::string& bytes) {
    std::ofstream out(p,std::ios::binary|std::ios::trunc);
    out.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));
    out.close();
    require(bool(out),"write fixture");
}
std::string get(const fs::path& p) {
    std::ifstream in(p,std::ios::binary);
    require(bool(in),"read fixture");
    return {std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>()};
}
struct Handle {
    HANDLE value;
    ~Handle(){if(value!=INVALID_HANDLE_VALUE)CloseHandle(value);}
};
int main() {
    auto root=fs::temp_directory_path()/("iso-wcx-clone-tail-"+
        std::to_string(GetCurrentProcessId())+"-"+
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        require(fs::create_directory(root),"create fixture directory");
        const auto source=root/"source.iso",stage=root/"stage.iso";
        constexpr std::size_t prefix=2*iso_wcx::image_stage_detail::clone_alignment;
        unsigned cloned=0;
        for(const std::size_t tail:{0u,1u,2048u,65535u}) {
            const std::string original=std::string(prefix,'A')+std::string(tail,'B');
            put(source,original);
            put(stage,std::string(prefix,'C')+std::string(tail,'D'));
            {
                Handle in{CreateFileW(source.c_str(),GENERIC_READ,FILE_SHARE_READ,
                    nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
                Handle out{CreateFileW(stage.c_str(),GENERIC_WRITE,0,nullptr,
                    OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
                require(in.value!=INVALID_HANDLE_VALUE && out.value!=INVALID_HANDLE_VALUE,
                    "open native fixture handles");
                require(iso_wcx::image_stage_detail::copy_clone_tail(in.value,out.value,prefix,
                    prefix+tail),"copy aligned-prefix tail");
                require(!iso_wcx::image_stage_detail::copy_clone_tail(in.value,out.value,prefix,prefix+65536u),
                    "reject oversized tail");
                require(!iso_wcx::image_stage_detail::copy_clone_tail(in.value,out.value,
                    prefix+tail,prefix+tail+1),"reject truncated tail");
            }
            require(get(stage)==std::string(prefix,'C')+std::string(tail,'B'),
                "tail changed prefix or copied wrong bytes");
            require(!iso_wcx::try_clone_image_stage(source,stage,original.size()),
                "existing destination must never be replaced");
            require(get(stage)==std::string(prefix,'C')+std::string(tail,'B'),
                "existing stage changed");
            fs::remove(stage);
            if(iso_wcx::try_clone_image_stage(source,stage,original.size())) {
                ++cloned;
                require(get(stage)==original,"clone bytes differ");
                put(stage,std::string(original.size(),'X'));
                require(get(source)==original,"stage write affected original");
                fs::remove(stage);
            } else {
                require(!fs::exists(stage),"failed clone leaked stage");
            }
            require(get(source)==original,"source bytes changed");
        }
        fs::remove_all(root);
        std::cout<<"PASS native tail copy, bounds, exclusive creation, source isolation; "
                 <<"filesystem clones="<<cloned<<"/4 (unsupported volume may report 0)\n";
        return 0;
    }catch(const std::exception& e) {
        std::error_code ec;fs::remove_all(root,ec);
        std::cerr<<"FAIL "<<e.what()<<"\n";return 1;
    }
}
