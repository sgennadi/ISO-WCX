#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "iso_wcx/discutils_bridge.hpp"
#include "iso_wcx/discutils_wcx_plan.hpp"
#include "iso_wcx/virtual_disk.hpp"
#include <fstream>
#include <array>
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <set>

namespace fs=std::filesystem;
using namespace iso_wcx;
using namespace iso_wcx::discutils;
namespace {
void require(bool ok,const char* message) {
    if(!ok) throw std::runtime_error(message);
}
void write(const fs::path& path,const std::string& bytes) {
    std::ofstream out(path,std::ios::binary|std::ios::trunc);
    out.write(bytes.data(),static_cast<std::streamsize>(bytes.size()));
    out.close();
    require(bool(out),"write fixture payload");
}
struct LockProbe {
    fs::path source,payload;
    bool attempted=false,blocked=false;
};
bool denies_write(const fs::path& path) {
    const auto handle=CreateFileW(path.c_str(),GENERIC_WRITE,
        FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    if(handle==INVALID_HANDLE_VALUE) return GetLastError()==ERROR_SHARING_VIOLATION;
    CloseHandle(handle); return false;
}
int32_t __cdecl cancellation(uint32_t phase,uint32_t,uint32_t,uint64_t,uint64_t,intptr_t context) {
    auto& probe=*reinterpret_cast<LockProbe*>(context);
    if(phase==1) {
        probe.attempted=true;
        probe.blocked=denies_write(probe.source)&&denies_write(probe.payload);
        return 1;
    }
    return 0;
}
int32_t __cdecl cancel_protected_readback(uint32_t phase,uint32_t index,uint32_t,
                                         uint64_t done,uint64_t,intptr_t context) {
    // The managed DLL's phase 3 has a concrete operation index. Only the
    // subsequent transaction-wide native readback uses UINT32_MAX.
    if(phase==3 && index==UINT32_MAX && done>0) {
        *reinterpret_cast<bool*>(context)=true;
        return 1;
    }
    return 0;
}
struct LateReadbackProbe {
    std::uint64_t cancel_after{};
    bool reached=false;
};
int32_t __cdecl cancel_during_ads(uint32_t phase,uint32_t index,uint32_t,
                                  uint64_t done,uint64_t,intptr_t context) {
    auto& probe=*reinterpret_cast<LateReadbackProbe*>(context);
    if(phase==3 && index==UINT32_MAX && done>probe.cancel_after) {
        probe.reached=true;
        return 1;
    }
    return 0;
}
bool identical(const fs::path& a,const fs::path& b) {
    if(fs::file_size(a)!=fs::file_size(b)) return false;
    std::ifstream x(a,std::ios::binary),y(b,std::ios::binary);
    std::array<char,65536> left{},right{};
    while(x && y) {
        x.read(left.data(),left.size()); y.read(right.data(),right.size());
        auto n=x.gcount();
        if(n!=y.gcount() || !std::equal(left.begin(),left.begin()+n,right.begin())) return false;
    }
    return x.eof()&&y.eof()&&!x.bad()&&!y.bad();
}
struct CollisionProbe {
    fs::path backup;
    bool created=false;
};
int32_t __cdecl collide(uint32_t phase,uint32_t,uint32_t,uint64_t,uint64_t,intptr_t context) {
    auto& probe=*reinterpret_cast<CollisionProbe*>(context);
    if(phase==1&&!probe.created) {
        // Competing destination after preflight. No exceptions cross the ABI.
        HANDLE h=CreateFileW(probe.backup.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,0,nullptr);
        if(h==INVALID_HANDLE_VALUE) return 1;
        CloseHandle(h);
        probe.created=true;
    }
    return 0;
}
void exercise_replacement(const Api& api,const fs::path& root) {
    const auto fixture=root/L"fat16.vhdx",source=root/L"wcx-replace-source.vhdx",
        stage=root/L"wcx-replace-stage.vhdx",backup=root/L"wcx-replace-backup.vhdx",
        payload=root/L"wcx-replace-payload.bin";
    require(fs::copy_file(fixture,source),"copy replacement source");
    write(payload,std::string(12345,'R'));
    const std::vector<ArchiveChange> changes={{"partition1/README.TXT",payload}};
    const auto plan=plan_vhdx_wcx_edit(source,changes);
    LockProbe lock{source,payload};
    const auto stop=replace_wcx_batch(api,source,stage,backup,changes,cancellation,
        reinterpret_cast<intptr_t>(&lock));
    require(stop.status==DU_CANCELLED&&lock.attempted&&lock.blocked&&
        !stop.published&&!fs::exists(stage)&&!fs::exists(backup)&&identical(source,fixture),
        "replace cancellation and source lock");
    bool readback_cancelled=false;
    const auto native_stop=replace_wcx_batch(api,source,stage,backup,changes,
        cancel_protected_readback,reinterpret_cast<intptr_t>(&readback_cancelled));
    require(readback_cancelled&&native_stop.status==DU_CANCELLED&&!native_stop.published&&
        native_stop.staged_retained&&!native_stop.backup_retained&&fs::exists(stage)&&
        !fs::exists(backup)&&identical(source,fixture),
        "native protected-readback cancellation must not publish");
    fs::remove(stage);
    CollisionProbe collision{backup};
    const auto conflict=replace_wcx_batch(api,source,stage,backup,changes,collide,
        reinterpret_cast<intptr_t>(&collision));
    require(collision.created&&conflict.status==DU_IO&&!conflict.published&&
        conflict.staged_retained&&!conflict.backup_retained&&identical(source,fixture)&&
        fs::file_size(backup)==0&&verify_vhdx_wcx_stage(stage,plan),
        "replace late backup collision");
    fs::remove(backup); fs::remove(stage);
    const auto success=replace_wcx_batch(api,source,stage,backup,changes);
    require(success.status==DU_OK&&success.published&&success.backup_retained&&
        !success.staged_retained&&!fs::exists(stage)&&identical(backup,fixture)&&
        verify_vhdx_wcx_stage(source,plan),"replace verified publication");
    for(const auto& path:{source,backup,payload}) require(fs::remove(path),"replace cleanup");
    std::cout<<"PASS verified WCX publication, cancellation, backup collision and recovery"<<std::endl;
}
void exercise_ads_readback_cancellation(const Api& api,const fs::path& root) {
    const auto fixture=root/L"ntfs-gpt.vhdx",source=root/L"wcx-ads-source.vhdx",
        stage=root/L"wcx-ads-stage.vhdx",backup=root/L"wcx-ads-backup.vhdx",
        payload=root/L"wcx-ads-payload.bin";
    require(fs::copy_file(fixture,source),"copy ADS source");
    write(payload,std::string(7777,'A'));
    const std::vector<ArchiveChange> changes={
        {"partition1/Reports/KEEP.TXT",payload}};
    const auto plan=plan_vhdx_wcx_edit(source,changes);
    require(!plan.expected_named_streams.empty(),"replacement target ADS missing");
    std::set<std::string> written;
    for(const auto& op:plan.operations)
        if(op.code==1) written.insert(op.guest_path);
    auto ads_begin=plan.capacity-plan.ranges[plan.partition].length;
    for(const auto& entry:plan.expected_entries)
        if(!entry.directory&&!written.contains(entry.path))
            ads_begin+=2*entry.size;
    std::uint64_t ads_bytes=0;
    for(const auto& stream:plan.expected_named_streams)
        ads_bytes+=2*stream.size;
    require(ads_bytes>0,"empty ADS readback regression");
    LateReadbackProbe probe{ads_begin};
    const auto stopped=replace_wcx_batch(api,source,stage,backup,changes,
        cancel_during_ads,reinterpret_cast<intptr_t>(&probe));
    require(probe.reached&&stopped.status==DU_CANCELLED&&!stopped.published&&
        stopped.staged_retained&&!stopped.backup_retained&&fs::exists(stage)&&
        !fs::exists(backup)&&identical(source,fixture),
        "ADS readback cancellation must not publish");
    {
        VirtualDiskReader original(source),prepared(stage);
        require(verify_vhdx_wcx_stage(original,prepared,plan),
            "retained ADS cancellation stage failed independent readback");
    }
    for(const auto& path:{source,stage,payload})
        require(fs::remove(path),"ADS cancellation cleanup");
    std::cout<<"PASS cancellation during ADS readback retains stage and original"<<std::endl;
}
void expect_success(const StageResult& result,const char* action);
void exercise_unicode_target(const Api& api,const fs::path& root) {
    const auto fixture=root/L"ntfs-gpt.vhdx",
        stage=root/L"wcx-unicode-stage.vhdx",
        deleted=root/L"wcx-unicode-deleted.vhdx",
        baseline=root/L"wcx-unicode-baseline.vhdx",
        payload=root/L"wcx-unicode-payload.bin";
    require(fs::copy_file(fixture,baseline),"copy Unicode baseline");
    write(payload,"real UTF-8 to UTF-16 bridge replacement");
    const std::string unicode="partition1/Reports/"
        "\xd7\xa9\xd7\x9c\xd7\x95\xd7\x9d-"
        "\xd0\xb4\xd0\xb0\xd0\xbd\xd0\xbd\xd1\x8b\xd0\xb5.txt";
    const std::vector<ArchiveChange> replacement={{unicode,payload}};
    const auto replacement_plan=plan_vhdx_wcx_edit(fixture,replacement);
    expect_success(stage_wcx_batch(api,fixture,stage,replacement),
        "stage exact existing Unicode replacement");
    require(verify_vhdx_wcx_stage(stage,replacement_plan),
        "Unicode replacement independent readback");
    const std::vector<ArchiveChange> removal={{unicode,{},true,false}};
    const auto removal_plan=plan_vhdx_wcx_edit(stage,removal);
    expect_success(stage_wcx_batch(api,stage,deleted,removal),
        "stage exact existing Unicode deletion");
    require(verify_vhdx_wcx_stage(deleted,removal_plan)&&identical(fixture,baseline),
        "Unicode deletion independent readback/source changed");
    for(const auto& path:{stage,deleted,baseline,payload})
        require(fs::remove(path),"Unicode target cleanup");
    std::cout<<"PASS exact existing NTFS Unicode replace/delete through UTF-16 bridge"<<std::endl;
}
void expect_success(const StageResult& result,const char* action) {
    if(result.status!=DU_OK || !result.staged_retained || !result.verified ||
       result.failed_index!=UINT32_MAX)
        throw std::runtime_error(std::string(action)+" status="+std::to_string(result.status)+
            " index="+std::to_string(result.failed_index)+
            " stage="+std::to_string(result.staged_retained)+
            " verified="+std::to_string(result.verified));
}
void exercise(const Api& api,const fs::path& root,const fs::path& source,
              const std::string& prefix,const std::string& existing,uint32_t kind) {
    std::cout<<"Stage fixture: "<<source.filename().string()<<std::endl;
    const auto payload=root/L"wcx-stage-payload.bin",stage=root/L"wcx-stage-result.vhdx",
        deleted=root/L"wcx-stage-deleted.vhdx",rejected=root/L"wcx-stage-rejected.vhdx";
    const std::string content(128*1024+13,'X');
    write(payload,content);
    auto changes=std::vector<ArchiveChange>{
        {prefix+"NEW_DIR",{},false,true},
        {prefix+"NEW_DIR/NEW.TXT",payload},
        {prefix+existing,payload}};
    // Diagnose native parser errors before the wrapper converts them to DU_IO.
    const auto plan=plan_vhdx_wcx_edit(source,changes);
    require(plan.filesystem==kind,"unexpected planner filesystem");
    if(source.filename()==L"ntfs-large.vhdx")
        require(plan.partition==1&&plan.ranges.size()==2,"multi-partition plan");
    require(!verify_vhdx_wcx_stage(source,plan),"original mistaken for result");
    const auto invalid=stage_wcx_batch(api,source,rejected,{{prefix+"MISSING/FILE.BIN",payload}});
    require(invalid.status==DU_UNSUPPORTED&&!invalid.staged_retained&&!fs::exists(rejected),
        "invalid ancestor did not fail before clone");
    LockProbe probe{source,payload};
    const auto stopped=stage_wcx_batch(api,source,rejected,changes,cancellation,
        reinterpret_cast<intptr_t>(&probe));
    require(stopped.status==DU_CANCELLED&&probe.attempted&&probe.blocked&&
        !stopped.staged_retained&&!fs::exists(rejected),"cancel/lock failure");
    write(rejected,"DO NOT OVERWRITE");
    const auto conflict=stage_wcx_batch(api,source,rejected,changes);
    require(conflict.status==DU_INVALID&&!conflict.staged_retained&&
        fs::file_size(rejected)==16,"destination collision");
    fs::remove(rejected);
    expect_success(stage_wcx_batch(api,source,stage,changes),"stage add/replace/mkdir");
    require(verify_vhdx_wcx_stage(stage,plan),"native independent verification");
    write(payload,std::string(content.size(),'Y'));
    bool rejected_bytes=false;
    try { rejected_bytes=!verify_vhdx_wcx_stage(stage,plan); }
    catch(const std::exception&) { rejected_bytes=true; }
    require(rejected_bytes,"same-size wrong content accepted");
    write(payload,content);
    const std::vector<ArchiveChange> removals={
        {prefix+"NEW_DIR/NEW.TXT",{},true,false},
        {prefix+"NEW_DIR",{},true,true}};
    const auto removal_plan=plan_vhdx_wcx_edit(stage,removals);
    expect_success(stage_wcx_batch(api,stage,deleted,removals),"stage delete/rmdir");
    require(verify_vhdx_wcx_stage(deleted,removal_plan),"native delete readback");
    require(verify_vhdx_wcx_stage(stage,plan),"intermediate source changed");
    for(const auto& path:{payload,stage,deleted}) require(fs::remove(path),"fixture cleanup");
    for(const auto& item:fs::directory_iterator(root))
        require(item.path().filename().wstring().rfind(L".du-edit-",0)!=0,"temporary clone leak");
    std::cout<<"PASS locked checked WCX staging, exact native namespace and payload readback"<<std::endl;
}
}
int wmain(int argc,wchar_t** argv) {
    try {
        require(argc==3,"usage: stage-test DLL_DIR FIXTURES");
        auto api=load(fs::canonical(argv[1]));
        require(api.has_value(),"load Native DLL");
        const auto root=fs::canonical(argv[2]);
        exercise(*api,root,root/L"fat16.vhdx","partition1/","README.TXT",2);
        exercise(*api,root,root/L"fat32.vhdx","partition1/","README.TXT",2);
        // Prove the FAT publication path even if a later NTFS fixture fails.
        exercise_replacement(*api,root);
        exercise_ads_readback_cancellation(*api,root);
        exercise_unicode_target(*api,root);
        exercise(*api,root,root/L"ntfs-gpt.vhdx","partition1/","Reports/KEEP.TXT",1);
        exercise(*api,root,root/L"ntfs-large.vhdx","partition2/","KEEP.TXT",1);
        std::cout<<"PASS native WCX stage "<<sizeof(void*)*8<<"-bit"<<std::endl;
        return 0;
    } catch(const std::exception& e) { std::cerr<<e.what()<<'\n'; return 1; }
}
