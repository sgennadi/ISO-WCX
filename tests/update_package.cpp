#include "iso_wcx/update_package.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
int main(int argc,char** argv) {
    if(argc!=3)return 2;
    try {
        std::ifstream in(argv[1],std::ios::binary|std::ios::ate);
        const std::streamoff size=in.tellg();
        if(size<22 || size>64*1024*1024)throw std::runtime_error("bad fixture size");
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
        in.seekg(0);
        if(!in.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(size)))
            throw std::runtime_error("fixture read failure");
        const auto files=iso_wcx::update::decode_stable_package(bytes,argv[2]);
        if(files.size()!=15)throw std::runtime_error("missing member");
        std::cout<<"PASS: strict Stable ZIP preflight\n";
        return 0;
    }catch(const std::exception& ex){
        std::cerr<<ex.what()<<'\n';return 1;
    }
}
