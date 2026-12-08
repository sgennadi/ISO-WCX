#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "iso_wcx/optical_async_verify.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
namespace fs=std::filesystem;
namespace detail=iso_wcx::optical_async_detail;
using Ranges=std::vector<std::pair<std::uint64_t,std::uint64_t>>;
void need(bool good,const char* reason){if(!good)throw std::runtime_error(reason);}
void put(const fs::path& file,const std::string& bytes) {
    std::ofstream out(file,std::ios::binary|std::ios::trunc);
    out.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));
    out.close();need(bool(out),"write fixture");
}
template<class E,class F> void rejects(F call,const char* why){
    bool caught=false;
    try{call();}catch(const E&){caught=true;}
    need(caught,why);
}
int main(){
    const auto root=fs::temp_directory_path()/
        ("iso-wcx-overlapped-"+std::to_string(GetCurrentProcessId())+"-"+
         std::to_string(GetTickCount64()));
    try{
        fs::create_directory(root);
        const auto a=root/"original.iso",b=root/"stage.iso";
        constexpr std::size_t chunk=4u*1024u*1024u;
        std::string data(2*chunk+37,'x');
        for(std::size_t i=0;i<data.size();++i)
            data[i]=static_cast<char>((i*19u+i/251u)%251u);
        put(a,data);put(b,data);
        Ranges full{{0,data.size()}};
        need(detail::verify(a,b,full,{}),"native async backend unavailable");
        unsigned calls=0;
        need(detail::verify(a,b,full,[&]{++calls;return true;}),"full read failed");
        need(calls>=3,"missing async cancellation checkpoints");
        rejects<iso_wcx::EditCancelled>([&]{
            unsigned n=0;detail::verify(a,b,full,[&]{return ++n<2;});
        },"mid-stream cancellation accepted");
        for(const auto offset:{chunk-1,chunk,data.size()-1}){
            auto changed=data;changed[offset]^=1;put(b,changed);
            rejects<iso_wcx::EditUnsupported>([&]{
                detail::verify(a,b,full,{});
            },"protected byte mismatch accepted");
        }
        auto gap=data;gap[0]^=1;put(b,gap);
        need(detail::verify(a,b,{{1,data.size()-1}},{}),
             "unprotected byte mismatch incorrectly rejected");
        put(b,data.substr(0,data.size()-1));
        rejects<iso_wcx::EditUnsupported>([&]{
            detail::verify(a,b,full,{});
        },"short read of staged file accepted");
        // The peer's initial submission may succeed before the other read
        // fails at EOF. Exercise both orders so unwinding must drain it.
        put(b,data);
        const Ranges past_eof{{data.size(),16}};
        rejects<iso_wcx::EditUnsupported>([&]{
            detail::verify(a,b,past_eof,{});
        },"read past EOF accepted");
        put(a,data.substr(0,chunk));
        rejects<iso_wcx::EditUnsupported>([&]{
            detail::verify(a,b,full,{});
        },"short read of original accepted");
        put(a,data);
        need(!detail::verify(a,root/"missing.iso",full,{}),
             "reader setup failure did not request serial fallback");
        need(detail::verify(a,b,full,{}),"verification failed after error unwind");
        // Every operation must close native handles even after errors.
        need(fs::remove(a)&&fs::remove(b),"async reader leaked handles");
        fs::remove(root);
        std::cout<<"PASS native paired reads, exact comparisons, gaps, cancellation, EOF, fallback, handle cleanup\n";
        return 0;
    }catch(const std::exception& e){
        std::error_code ec;fs::remove_all(root,ec);
        std::cerr<<"FAIL "<<e.what()<<"\n";return 1;
    }
}
