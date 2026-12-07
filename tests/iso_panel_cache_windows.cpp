#include "iso_wcx/disc.hpp"
#include "iso_wcx/optical_panel_cache.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
namespace fs=std::filesystem;
using iso_wcx::Disc;
constexpr std::size_t block=2048;
void need(bool ok,const char* reason) {
    if(!ok)throw std::runtime_error(reason);
}
void both(std::vector<unsigned char>& b,std::size_t at,
          unsigned value,unsigned width=4) {
    for(unsigned i=0;i<width;++i) {
        b.at(at+i)=static_cast<unsigned char>(value>>(8*i));
        b.at(at+width+i)=static_cast<unsigned char>(value>>(8*(width-1-i)));
    }
}
std::vector<unsigned char> record(unsigned lba,unsigned bytes,
                                 unsigned flags,const std::string& name) {
    const auto n=33+name.size()+(name.size()%2==0);
    std::vector<unsigned char> r(n);
    r[0]=static_cast<unsigned char>(n);
    both(r,2,lba);both(r,10,bytes);
    r[18]=126;r[19]=1;r[20]=1;
    r[25]=static_cast<unsigned char>(flags);
    both(r,28,1,2);
    r[32]=static_cast<unsigned char>(name.size());
    std::copy(name.begin(),name.end(),r.begin()+33);
    return r;
}
void write_iso(const fs::path& path,const std::string& name,
               const std::string& payload) {
    std::vector<unsigned char> image(36*block);
    auto vd=16*block;
    image[vd]=1;
    std::copy_n("CD001",5,image.begin()+vd+1);
    image[vd+6]=1;image[vd+881]=1;
    both(image,vd+80,36);both(image,vd+120,1,2);
    both(image,vd+124,1,2);both(image,vd+128,block,2);
    auto dot=record(20,block,2,std::string(1,'\0'));
    auto up=record(20,block,2,std::string(1,'\1'));
    auto file=record(21,static_cast<unsigned>(payload.size()),0,name+";1");
    std::copy(dot.begin(),dot.end(),image.begin()+vd+156);
    vd=17*block;
    image[vd]=255;image[vd+6]=1;
    std::copy_n("CD001",5,image.begin()+vd+1);
    auto out=image.begin()+20*block;
    out=std::copy(dot.begin(),dot.end(),out);
    out=std::copy(up.begin(),up.end(),out);
    std::copy(file.begin(),file.end(),out);
    std::copy(payload.begin(),payload.end(),image.begin()+21*block);
    std::ofstream f(path,std::ios::binary|std::ios::trunc);
    f.write(reinterpret_cast<const char*>(image.data()),image.size());
    need(bool(f),"write ISO fixture");
}
int main() {
    const auto root=fs::temp_directory_path()/
        (L"iso-panel-cache-"+std::to_wstring(GetCurrentProcessId())+L"-"+
         std::to_wstring(GetTickCount64()));
    try {
        fs::create_directory(root);
        const auto original=root/L"original.iso";
        const auto replacement=root/L"replacement.iso";
        write_iso(original,"FIRST.TXT","first");
        write_iso(replacement,"OTHER.TXT","other");
        need(iso_wcx::optical_panel::local_ntfs(original),"test needs local NTFS");
        auto report=[](const auto&){return true;};
        Disc cold(original,report);
        need(cold.items().size()==1 && cold.items()[0].path=="FIRST.TXT",
             "cold listing mismatch");
        std::shared_ptr<const iso_wcx::optical_panel::Listing> before;
        {
            std::lock_guard lock(iso_wcx::optical_panel::cache_mutex);
            before=iso_wcx::optical_panel::cache;
        }
        need(bool(before),"cold listing did not publish cache");
        Disc warm(original,report);
        {
            std::lock_guard lock(iso_wcx::optical_panel::cache_mutex);
            need(iso_wcx::optical_panel::cache==before,"warm open rescanned instead of reusing cache");
        }
        need(warm.items()[0].path=="FIRST.TXT","warm listing mismatch");
        need(warm.copy(0,{}, {},true),"cached readback failed");
        Disc independent(original);
        {
            std::lock_guard lock(iso_wcx::optical_panel::cache_mutex);
            need(iso_wcx::optical_panel::cache==before,"independent reader modified cache");
        }
        bool cancelled=false;
        try{Disc abort(original,[](const auto&){return false;});}
        catch(const iso_wcx::ArchiveOpenCancelled&){cancelled=true;}
        need(cancelled,"cached opening ignored cancellation");
        need(MoveFileExW(replacement.c_str(),original.c_str(),
            MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0,
            "idle ISO panel blocked replacement");
        bool stale=false;
        try{warm.copy(0,{}, {},true);}
        catch(const std::runtime_error&){stale=true;}
        need(stale,"stale ISO panel allowed reading replaced image");
        Disc updated(original,report);
        need(updated.items().size()==1 && updated.items()[0].path=="OTHER.TXT",
             "cache reused metadata after atomic replacement");
        need(updated.copy(0,{}, {},true),"updated readback failed");
        {
            std::lock_guard lock(iso_wcx::optical_panel::cache_mutex);
            need(iso_wcx::optical_panel::cache!=before,"replacement failed to invalidate cache");
        }
        // Same-size in-place rewrite with restored last-write timestamp.
        const auto old_time=fs::last_write_time(original);
        write_iso(original,"THIRD.TXT","third");
        fs::last_write_time(original,old_time);
        stale=false;
        try{updated.copy(0,{}, {},true);}
        catch(const std::runtime_error&){stale=true;}
        need(stale,"same-size edit with restored timestamp bypassed identity check");
        Disc fresh(original,report);
        need(fresh.items()[0].path=="THIRD.TXT","same-size rewrite reused stale listing");
        fs::remove_all(root);
        std::cout<<"PASS ISO cold/warm cache, replacement, changed identity, cancellation and extraction\n";
        return 0;
    }catch(const std::exception& e){
        std::error_code ec;fs::remove_all(root,ec);
        std::cerr<<"FAIL "<<e.what()<<"\n";return 1;
    }
}
