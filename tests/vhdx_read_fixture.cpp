// Test-only bounded logical VHDX/raw/VHD sector reader.
// No mounts or external libraries. Nonzero exit status means comparison failed.
#include "iso_wcx/virtual_disk.hpp"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
#include <stdexcept>
#include <string>

int main(int argc,char** argv) {
    if(argc==4 && (std::string(argv[1])=="--compare-4kn" ||
                   std::string(argv[1])=="--compare-5gib")) {
        const bool large=std::string(argv[1])=="--compare-5gib";
        constexpr std::uint64_t mib=1024u*1024u;
        const auto capacity=large ? 5120*mib : 128*mib;
        try {
            iso_wcx::VirtualDiskReader disk{std::filesystem::path(argv[2])};
            std::ifstream reference(argv[3],std::ios::binary);
            if(!reference || disk.format()!=iso_wcx::VirtualDiskFormat::vhdx ||
               disk.logical_sector_size()!=(large ? 512u : 4096u) || disk.size()!=capacity)
                throw std::runtime_error("unexpected VHDX fixture geometry or reference");
            std::vector<std::uint8_t> expected(1024u*1024u);
            for(std::uint64_t pos=0; pos<disk.size(); pos+=expected.size()) {
                if(!reference.read(reinterpret_cast<char*>(expected.data()),
                                   static_cast<std::streamsize>(expected.size())))
                    throw std::runtime_error("short VHDX reference");
                const auto actual=disk.read(pos,expected.size());
                if(actual.size()!=expected.size())
                    throw std::runtime_error("short native VHDX read");
                const auto diff=std::mismatch(expected.begin(),expected.end(),actual.begin());
                if(diff.first!=expected.end()) {
                    const auto offset=pos+static_cast<std::uint64_t>(diff.first-expected.begin());
                    throw std::runtime_error("byte mismatch at "+std::to_string(offset));
                }
            }
            if(reference.peek()!=std::char_traits<char>::eof() || reference.bad())
                throw std::runtime_error("unexpected VHDX reference tail");
            return 0;
        } catch(const std::exception& error) {
            std::cerr<<"VHDX compare: "<<error.what()<<"\n";
            return 1;
        }
    }
    if(argc!=5) {
        std::cerr<<"Usage: vhdx_read_fixture IMAGE OFFSET LENGTH EXPECT_BYTE_0_TO_255\n";
        return 2;
    }
    try {
        const auto parse=[](const char* value)->std::uint64_t {
            std::size_t end=0;
            const std::string text(value);
            const auto out=std::stoull(text,&end,10);
            if(end!=text.size())throw std::runtime_error("not a decimal integer");
            return out;
        };
        const auto start=parse(argv[2]);
        const auto length=parse(argv[3]);
        const auto expected=parse(argv[4]);
        if(length>4u*1024u*1024u || expected>255)
            throw std::runtime_error("length / expected byte is out of range");
        iso_wcx::VirtualDiskReader disk{std::filesystem::path(argv[1])};
        const auto bytes=disk.read(start,static_cast<std::size_t>(length));
        if(!std::all_of(bytes.begin(),bytes.end(),
            [&](std::uint8_t byte){return byte==expected;}))
            throw std::runtime_error("logical byte content mismatch");
        return 0;
    }catch(const std::exception& error) {
        std::cerr<<"VHDX read test: "<<error.what()<<"\n";
        return 1;
    }
}
