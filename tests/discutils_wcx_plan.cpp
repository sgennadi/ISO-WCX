#include "iso_wcx/discutils_wcx_plan.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
namespace fs=std::filesystem;
using namespace iso_wcx;
using namespace iso_wcx::discutils;
void check(bool value) { if(!value) throw std::runtime_error("planner assertion"); }
template<class F> void refused(F action) {
    try { action(); } catch(const EditUnsupported&) { return; }
    throw std::runtime_error("unsafe plan accepted");
}
void exercise(const fs::path& image,const fs::path& payload,
              const std::string& existing,const std::string& nonempty,std::uint32_t filesystem) {
    std::cout<<"Checking planner fixture "<<image.filename().string()<<std::endl;
    const std::string root="partition1/";
    auto plan=plan_vhdx_wcx_edit(image,{{root+"NEW_DIR",{},false,true},
        {root+"NEW_DIR/NEW.TXT",payload},{root+existing,payload}});
    check(plan.filesystem==filesystem && plan.partition==0 && !plan.ranges.empty());
    check(!verify_vhdx_wcx_stage(image,plan));
    check(plan.operations.size()==3 && plan.operations[0].code==2 &&
        plan.operations[1].code==1 && plan.operations[1].payload.is_absolute());
    auto del=plan_vhdx_wcx_edit(image,{{root+existing,{},true,false}});
    check(del.operations.size()==1 && del.operations[0].code==3);
    refused([&]{plan_vhdx_wcx_edit(image,{{root+nonempty,{},true,true}});});
    refused([&]{plan_vhdx_wcx_edit(image,{{root+"ABSENT/FILE.TXT",payload}});});
    refused([&]{plan_vhdx_wcx_edit(image,{{root+"NEW.TXT",payload},{root+"new.txt",payload}});});
    refused([&]{plan_vhdx_wcx_edit(image,{{root+"NEW.TXT",payload},{"partition2/NEW.TXT",payload}});});
    refused([&]{plan_vhdx_wcx_edit(image,{{"partition1",{},true,true}});});
    refused([&]{plan_vhdx_wcx_edit(image,{{root+"../ESCAPE.TXT",payload}});});
}
bool stage_refused(const fs::path& image,const WcxEditPlan& plan) {
    try { return !verify_vhdx_wcx_stage(image,plan); }
    catch(const std::exception&) { return true; }
}
void verify_generated(const fs::path& root) {
    const auto plan=plan_vhdx_wcx_edit(root/"before.vhdx",
        {{"partition1/README.TXT",root/"payload.bin"}});
    check(stage_refused(root/"before.vhdx",plan));
    check(verify_vhdx_wcx_stage(root/"after.vhdx",plan));
    check(stage_refused(root/"wrong.vhdx",plan));
    std::cout<<"PASS native VHDX verification and wrong same-size payload refusal\n";
}
int main(int argc,char** argv) {
    try {
        if(argc==3 && std::string_view(argv[1])=="--verify") {
            verify_generated(fs::path(argv[2]));
            return 0;
        }
        if(argc!=2) return 2;
        fs::path root=argv[1],payload=root/"planner-payload.txt";
        { std::ofstream out(payload); out<<"planner payload"; }
        for(const auto* kind:{"fat16","fat32"})
            exercise(root/(std::string(kind)+".vhdx"),payload,"README.TXT","TESTDIR",2);
        exercise(root/"ntfs-gpt.vhdx",payload,"Reports/KEEP.TXT","Reports",1);
        std::cout<<"PASS independent FAT16/FAT32/NTFS WCX preflight\n";
        return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
