#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "iso_wcx/optical_edit_guard.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
void need(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
double median(std::vector<double> v){std::sort(v.begin(),v.end());return v.at(v.size()/2);}
int main(){
    const auto root=fs::temp_directory_path()/
        ("iso-wcx-async-bench-"+std::to_string(GetCurrentProcessId())+"-"+
         std::to_string(GetTickCount64()));
    try{
        fs::create_directory(root);
        constexpr std::uint64_t size=2ull*1024*1024*1024;
        constexpr std::size_t chunk=4u*1024*1024;
        const auto a=root/"source.iso",b=root/"stage.iso";
        need(fs::space(root).available>size*3,"insufficient benchmark space");
        std::vector<char> bytes(chunk);
        std::uint32_t rng=0x1534a1u;
        {
            std::ofstream x(a,std::ios::binary),y(b,std::ios::binary);
            for(std::uint64_t at=0;at<size;at+=chunk){
                for(auto& c:bytes){
                    rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;
                    c=static_cast<char>(rng&255u);
                }
                x.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));
                y.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));
                need(bool(x)&&bool(y),"fixture write failed");
            }
            x.close();y.close();need(bool(x)&&bool(y),"fixture close failed");
        }
        iso_wcx::OpticalEditGuard guard(size);
        guard.protect(0,size);
        std::vector<double> serial,async;
        auto measure=[&](bool native){
            need(SetEnvironmentVariableW(L"ISO_WCX_OPTICAL_ASYNC_VERIFY",
                    native?L"1":nullptr)!=0,"cannot set verification mode");
            if(native){
                // Call the native routine directly to forbid a silent
                // setup fallback during the timed measurement.
                const auto t=Clock::now();
                need(iso_wcx::optical_async_detail::verify(a,b,{{0,size}},{}),
                     "native async verifier unavailable");
                const auto sec=std::chrono::duration<double>(Clock::now()-t).count();
                async.push_back(sec);std::cout<<"BENCH async "<<sec<<"\n";
            }else{
                const auto t=Clock::now();
                guard.verify(a,b);
                const auto sec=std::chrono::duration<double>(Clock::now()-t).count();
                serial.push_back(sec);std::cout<<"BENCH serial "<<sec<<"\n";
            }
        };
        for(int pair=0;pair<3;++pair){
            measure(pair%2!=0);measure(pair%2==0);
        }
        std::cout<<"RESULT bytes="<<size
                 <<" serial_median="<<median(serial)
                 <<" async_median="<<median(async)
                 <<" speedup="<<median(serial)/median(async)<<"\n";
        SetEnvironmentVariableW(L"ISO_WCX_OPTICAL_ASYNC_VERIFY",nullptr);
        fs::remove_all(root);
        return 0;
    }catch(const std::exception& e){
        SetEnvironmentVariableW(L"ISO_WCX_OPTICAL_ASYNC_VERIFY",nullptr);
        std::error_code ec;fs::remove_all(root,ec);
        std::cerr<<"FAIL "<<e.what()<<"\n";return 1;
    }
}
