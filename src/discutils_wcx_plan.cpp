#include "iso_wcx/discutils_wcx_plan.hpp"
#include "iso_wcx/virtual_disk.hpp"
#include "iso_wcx/partition_map.hpp"
#include "iso_wcx/fat_volume.hpp"
#include "iso_wcx/ntfs_volume.hpp"
#include <charconv>
#include <map>
#include <set>
#include <string_view>

namespace iso_wcx::discutils {
namespace fs=std::filesystem;
namespace {
[[noreturn]] void reject(const char* why) { throw EditUnsupported(why); }
std::string fold(std::string s) {
    for(auto& c:s) if(c>='A' && c<='Z') c=static_cast<char>(c-'A'+'a');
    return s;
}
struct Target { std::uint32_t partition; std::string guest; };
Target target(const std::string& path) {
    const auto clean=edit_path(path);
    const auto slash=clean.find('/');
    if(slash==std::string::npos || !clean.starts_with("partition"))
        reject("virtual edit requires partitionN/guest");
    const auto number=std::string_view(clean).substr(9,slash-9);
    std::uint32_t index=0;
    const auto [end,ec]=std::from_chars(number.data(),number.data()+number.size(),index);
    if(ec!=std::errc{} || end!=number.data()+number.size() || !index ||
       number!=std::to_string(index) || slash+1==clean.size())
        reject("invalid virtual edit partition or guest root");
    auto guest=clean.substr(slash+1);
    if(guest.size()>32767) reject("guest path too long");
    // Limit this initial planner to unambiguous ASCII requested names. The
    // DLL still owns Unicode case/alias checks and filesystem write policy.
    for(unsigned char c:guest)
        if(c<32 || c>=127 || c==':' || c=='*' || c=='?' || c=='"' ||
           c=='<' || c=='>' || c=='|') reject("unsupported guest name");
    return {index-1,std::move(guest)};
}
struct Entry { std::string path; bool directory; std::uint32_t attrs; };
}
WcxEditPlan plan_vhdx_wcx_edit(const fs::path& image,
                              const std::vector<ArchiveChange>& changes) {
    if(changes.empty() || changes.size()>1024) reject("invalid virtual edit batch size");
    std::vector<Target> targets;
    for(const auto& change:changes) {
        auto t=target(change.path);
        if(!targets.empty() && t.partition!=targets.front().partition)
            reject("virtual edit batch crosses partitions");
        targets.push_back(std::move(t));
    }
    VirtualDiskReader disk(image);
    if(disk.format()!=VirtualDiskFormat::vhdx) reject("experimental planner requires VHDX");
    WcxEditPlan plan;
    plan.capacity=disk.size(); plan.sector=disk.logical_sector_size();
    plan.partition=targets.front().partition;
    for(const auto& p:inspect_partition_table(disk,plan.sector)) {
        if(!plan.sector || p.first_lba>plan.capacity/plan.sector ||
           p.sector_count>plan.capacity/plan.sector-p.first_lba)
            reject("invalid virtual partition range");
        plan.ranges.push_back({p.first_lba*plan.sector,p.sector_count*plan.sector});
    }
    if(!match_partition(plan.ranges,plan.ranges,plan.partition,plan.capacity,plan.sector))
        reject("invalid virtual partition table");
    const auto range=plan.ranges[plan.partition];
    const auto boot=disk.read(range.offset,512);
    const std::string_view oem(reinterpret_cast<const char*>(boot.data()+3),8);
    std::vector<VolumeFile> files;
    if(oem=="NTFS    ") {
        NtfsVolume volume(disk,range.offset,range.length);
        files=volume.list(); plan.filesystem=1;
    } else {
        FatVolume volume(disk,range.offset,range.length);
        files=volume.list(); plan.filesystem=2;
    }
    std::map<std::string,Entry> entries;
    for(const auto& file:files)
        if(!entries.emplace(fold(file.path),Entry{file.path,file.directory,file.attributes}).second)
            reject("ambiguous native guest names");
    std::set<std::string> seen;
    for(std::size_t i=0;i<changes.size();++i) {
        const auto& change=changes[i]; const auto& guest=targets[i].guest;
        const auto key=fold(guest);
        if(!seen.insert(key).second) reject("duplicate guest edit target");
        // Check every ancestor, not only the immediate parent.
        for(auto pos=guest.find('/');pos!=std::string::npos;pos=guest.find('/',pos+1)) {
            const auto prefix=guest.substr(0,pos);
            const auto parent=entries.find(fold(prefix));
            if(parent==entries.end() || !parent->second.directory ||
               parent->second.path!=prefix || (parent->second.attrs&0x400))
                reject("missing or unsafe guest ancestor");
        }
        auto old=entries.find(key);
        if(old!=entries.end() && (old->second.path!=guest ||
            old->second.directory!=change.directory || (old->second.attrs&0x400)))
            reject("guest target type, case or reparse mismatch");
        PlannedOperation op; op.guest_path=guest;
        if(change.remove) {
            if(!change.source.empty() || old==entries.end()) reject("invalid guest deletion");
            if(change.directory) {
                const auto prefix=key+"/";
                const auto child=entries.lower_bound(prefix);
                if(child!=entries.end() && child->first.starts_with(prefix))
                    reject("guest directory is not empty");
            }
            op.code=change.directory?4:3; entries.erase(old);
        } else if(change.directory) {
            if(old!=entries.end()) reject("guest directory already exists");
            if(!change.source.empty() &&
               (!fs::is_directory(fs::symlink_status(change.source)) || !fs::is_empty(change.source)))
                reject("only empty source directories supported");
            op.code=2; entries.emplace(key,Entry{guest,true,0});
        } else {
            if(change.source.empty() || !fs::is_regular_file(fs::symlink_status(change.source)))
                reject("guest payload must be a regular host file");
            op.code=1; op.payload=fs::absolute(change.source);
            if(old==entries.end()) entries.emplace(key,Entry{guest,false,0});
        }
        plan.operations.push_back(std::move(op));
    }
    return plan;
}
}
