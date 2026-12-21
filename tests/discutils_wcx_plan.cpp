#include "iso_wcx/discutils_wcx_plan.hpp"
#include "iso_wcx/virtual_disk.hpp"
#include "iso_wcx/vhdx_reader.hpp"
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
    // Each image has the intended file bytes and exact same partition
    // geometry. Only the two-reader gate detects damage outside it.
    VirtualDiskReader original(root/"before.vhdx"),correct(root/"after.vhdx");
    std::uint64_t last=0;
    const auto outside=plan.capacity-plan.ranges[plan.partition].length;
    auto total=outside;
    for(const auto& e:plan.expected_entries)
        if(!e.directory && e.path!="README.TXT") total+=2*e.size;
    std::uint64_t named_bytes=0;
    for(const auto& stream:plan.expected_named_streams) {
        named_bytes+=2*stream.size;
        total+=2*stream.size;
    }
    check(plan.expected_named_streams.size()==2 && named_bytes>2*64*1024);
    unsigned reports=0;
    check(verify_vhdx_wcx_stage(original,correct,plan,[&](auto done,auto all) {
        check(done>=last && done<=all && all==total);
        last=done; ++reports; return true;
    }));
    check(last==total && reports>=3);
    for(const auto* name:{"boot-change","prefix-end","suffix-start","neighbor-change","last-byte"}) {
        VirtualDiskReader mutated(root/(std::string(name)+".vhdx"));
        check(verify_vhdx_wcx_stage(mutated,plan));
        check(!verify_vhdx_wcx_stage(original,mutated,plan));
    }
    bool cancelled=false;
    try {
        verify_vhdx_wcx_stage(original,correct,plan,[](auto done,auto) {return done==0;});
    } catch(const EditCancelled&) {cancelled=true;}
    check(cancelled);
    std::cout<<"PASS protected logical bytes, boot code, gaps, neighbor and cancellation\n";
    for(const auto* name:{"untouched-resident","untouched-unicode","untouched-sparse"}) {
        VirtualDiskReader mutated(root/(std::string(name)+".vhdx"));
        check(verify_vhdx_wcx_stage(mutated,plan)); // intended edit and namespace still match
        check(!verify_vhdx_wcx_stage(original,mutated,plan));
    }
    for(const auto* name:{"metadata-attributes","metadata-created","metadata-modified",
                          "metadata-mft-change","metadata-accessed"}) {
        VirtualDiskReader mutated(root/(std::string(name)+".vhdx"));
        check(verify_vhdx_wcx_stage(mutated,plan));
        check(!verify_vhdx_wcx_stage(original,mutated,plan));
    }
    for(const auto* name:{"ads-resident","ads-nonresident-first",
                          "ads-nonresident-last","ads-name"}) {
        VirtualDiskReader mutated(root/(std::string(name)+".vhdx"));
        check(verify_vhdx_wcx_stage(mutated,plan));
        check(!verify_vhdx_wcx_stage(original,mutated,plan));
    }
    bool stream_cancelled=false;
    try {
        verify_vhdx_wcx_stage(original,correct,plan,[&](auto done,auto) {return done<=outside;});
    } catch(const EditCancelled&) {stream_cancelled=true;}
    check(stream_cancelled);
    bool ads_cancelled=false;
    try {
        const auto default_stream_end=total-named_bytes;
        verify_vhdx_wcx_stage(original,correct,plan,[&](auto done,auto) {
            return done<=default_stream_end;
        });
    } catch(const EditCancelled&) {ads_cancelled=true;}
    check(ads_cancelled);
    const std::string unicode="partition1/Welcome \xf0\x9f\x93\xa6.txt";
    const auto unicode_plan=plan_vhdx_wcx_edit(root/"before.vhdx",
        {{unicode,root/"payload.bin"}});
    check(unicode_plan.operations.size()==1 &&
          unicode_plan.operations.front().guest_path=="Welcome \xf0\x9f\x93\xa6.txt");
    const auto unicode_delete=plan_vhdx_wcx_edit(root/"before.vhdx",
        {{unicode,{},true,false}});
    check(unicode_delete.operations.size()==1 &&
          unicode_delete.operations.front().code==3 &&
          unicode_delete.operations.front().guest_path=="Welcome \xf0\x9f\x93\xa6.txt");
    refused([&]{plan_vhdx_wcx_edit(root/"before.vhdx",
        {{"partition1/New-\xd7\xa9.txt",root/"payload.bin"}});});
    for(const std::string_view bytes:{std::string_view("\xc0\xaf",2),
             std::string_view("\xed\xa0\x80",3),std::string_view("\xf4\x90\x80\x80",4),
             std::string_view("\xe2\x82",2)}) {
        std::string invalid="partition1/Invalid-";
        invalid.append(bytes);
        refused([&]{plan_vhdx_wcx_edit(root/"before.vhdx",
            {{invalid,root/"payload.bin"}});});
    }
    std::cout<<"PASS NTFS unchanged default streams, ADS, attributes, timestamps, resident Unicode, sparse and cancellation\n";
    std::cout<<"PASS exact existing Unicode target and invalid/new Unicode refusals\n";
    // Exercise the same native parser using a caller-owned physical stream.
    for(const auto* name:{"before.vhdx","after.vhdx","wrong.vhdx"}) {
        const auto image=root/name;
        std::ifstream in(image,std::ios::binary);
        VirtualDiskReader disk(std::make_unique<VhdxReader>(fs::file_size(image),
            [&](std::uint64_t offset,std::size_t count) {
                std::vector<std::uint8_t> bytes(count);
                in.clear();
                in.seekg(static_cast<std::streamoff>(offset));
                in.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(count));
                check(bool(in));
                return bytes;
            }));
        if(std::string_view(name)=="after.vhdx") check(verify_vhdx_wcx_stage(disk,plan));
        else {
            bool rejected=false;
            try { rejected=!verify_vhdx_wcx_stage(disk,plan); }
            catch(const std::exception&) { rejected=true; }
            check(rejected);
        }
    }
    bool short_refused=false;
    try {
        VhdxReader short_read(fs::file_size(root/"before.vhdx"),
            [](std::uint64_t,std::size_t count) { return std::vector<std::uint8_t>(count-1); });
    } catch(const std::exception&) { short_refused=true; }
    check(short_refused);
    const auto fixture=root/"before.vhdx";
    const std::vector<ArchiveChange> untyped={
        {"partition1/Folder/NESTED.TXT",{},true,false},
        {"partition1/Folder",{},true,false}};
    refused([&]{plan_vhdx_wcx_edit(fixture,untyped);});
    refused([&]{plan_vhdx_wcx_edit(fixture,{{"partition1/Folder",{},true,false}},true);});
    const auto inferred=plan_vhdx_wcx_edit(fixture,untyped,true);
    check(inferred.operations.size()==2&&inferred.operations[0].code==3&&inferred.operations[1].code==4);
    std::cout<<"PASS locked tree delete-type inference and nonempty directory refusal\n";
    std::cout<<"PASS native VHDX verification and wrong same-size payload refusal\n";
}
void verify_fat_untouched(const fs::path& root) {
    auto plan=plan_vhdx_wcx_edit(root/"before.vhdx",
        {{"partition1/README.TXT",root/"payload.bin"}});
    check(plan.filesystem==2);
    VirtualDiskReader original(root/"before.vhdx"),correct(root/"after.vhdx");
    const auto outside=plan.capacity-plan.ranges[plan.partition].length;
    check(verify_vhdx_wcx_stage(original,correct,plan));
    for(const auto* name:{"untouched-lfn","untouched-first-block","untouched-last-block"}) {
        VirtualDiskReader mutated(root/(std::string(name)+".vhdx"));
        check(verify_vhdx_wcx_stage(mutated,plan));
        check(!verify_vhdx_wcx_stage(original,mutated,plan));
    }
    for(const auto* name:{"metadata-attributes","metadata-time"}) {
        VirtualDiskReader mutated(root/(std::string(name)+".vhdx"));
        check(verify_vhdx_wcx_stage(mutated,plan));
        check(!verify_vhdx_wcx_stage(original,mutated,plan));
    }
    bool cancelled=false;
    try {
        // Pass the short LFN and cancel during the first full chunk of the
        // multi-chunk nested stream, testing propagation through ostream.
        verify_vhdx_wcx_stage(original,correct,plan,[&](auto done,auto) {
            return done<outside+64*1024;
        });
    } catch(const EditCancelled&) {cancelled=true;}
    check(cancelled);
    std::cout<<"PASS unchanged FAT default streams, attributes, timestamp, multi-chunk and cancellation "<<root.filename().string()<<"\n";
}
int main(int argc,char** argv) {
    try {
        // The real TC GUI test provides immutable before/after image copies
        // and the expected operation. Reuse the independent native planner
        // and exact payload comparison, never the DLL's own readback.
        if((argc==6 || argc==7) && std::string_view(argv[1])=="--verify-ui") {
            const fs::path before=argv[2],after=argv[3];
            const std::string_view op=argv[4];
            ArchiveChange change;
            change.path=argv[5];
            if(op=="add" && argc==7) change.source=fs::path(argv[6]);
            else if(op=="mkdir" && argc==6) change.directory=true;
            else if(op=="delete" && argc==6) change.remove=true;
            else throw std::runtime_error("invalid real TC verification operation");
            const auto plan=plan_vhdx_wcx_edit(before,{change});
            VirtualDiskReader original(before),staged(after);
            check(verify_vhdx_wcx_stage(original,staged,plan));
            std::cout<<"PASS independent native verification of real TC edit\n";
            return 0;
        }
        if(argc==3 && std::string_view(argv[1])=="--verify") {
            const fs::path root=argv[2];
            verify_generated(root);
            for(const auto* kind:{"fat16","fat32"}) verify_fat_untouched(root/kind);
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
