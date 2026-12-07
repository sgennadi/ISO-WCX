// QA-only: call the production clone helper on the actual benchmark volume.
#include "iso_wcx/image_stage_clone.hpp"
#include <iostream>
int wmain(int argc,wchar_t** argv) {
    namespace fs=std::filesystem;
    try {
        if(argc!=3)throw std::runtime_error("expected source and new stage");
        const fs::path source(argv[1]),stage(argv[2]);
        if(!fs::is_regular_file(fs::symlink_status(source)) || fs::exists(stage))
            throw std::runtime_error("invalid probe paths");
        const auto size=fs::file_size(source);
        if(iso_wcx::try_clone_image_stage(source,stage,size)) {
            std::cout<<"CLONE_OK bytes="<<size<<" tail="<<size%65536u<<"\n";
            return 0;
        }
        if(fs::exists(stage))throw std::runtime_error("failed clone leaked stage");
        std::cout<<"CLONE_UNAVAILABLE bytes="<<size<<" tail="<<size%65536u<<"\n";
        return 2;
    }catch(const std::exception& e) {
        std::cerr<<"FAIL "<<e.what()<<"\n";return 1;
    }
}
