#include "iso_wcx/discutils_wcx_plan.hpp"
#include "iso_wcx/virtual_disk.hpp"
#include "iso_wcx/partition_map.hpp"
#include "iso_wcx/fat_volume.hpp"
#include "iso_wcx/ntfs_volume.hpp"
#include "iso_wcx/boot_profile_sha256.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <cstring>
#include <limits>
#include <memory>
#include <ostream>
#include <streambuf>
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
std::size_t utf8_units(std::string_view text) {
    std::size_t units=0;
    for(std::size_t at=0;at<text.size();) {
        const auto lead=static_cast<unsigned char>(text[at++]);
        std::uint32_t value=0,minimum=0;
        unsigned continuation=0;
        if(lead<0x80) value=lead;
        else if((lead&0xe0)==0xc0) {value=lead&0x1f;continuation=1;minimum=0x80;}
        else if((lead&0xf0)==0xe0) {value=lead&0x0f;continuation=2;minimum=0x800;}
        else if((lead&0xf8)==0xf0) {value=lead&0x07;continuation=3;minimum=0x10000;}
        else reject("invalid UTF-8 guest name");
        if(continuation>text.size()-at) reject("truncated UTF-8 guest name");
        for(unsigned i=0;i<continuation;++i) {
            const auto byte=static_cast<unsigned char>(text[at++]);
            if((byte&0xc0)!=0x80) reject("invalid UTF-8 continuation");
            value=(value<<6)|(byte&0x3f);
        }
        if(value<minimum || value>0x10ffff || (value>=0xd800&&value<=0xdfff) ||
           value==0 || value<32 || value==127)
            reject("invalid UTF-8 guest scalar");
        units+=value>0xffff?2:1;
        if(units>32767) reject("guest path too long");
    }
    return units;
}
bool unicode_leaf(std::string_view path) {
    const auto slash=path.rfind('/');
    const auto leaf=path.substr(slash==std::string_view::npos?0:slash+1);
    return std::any_of(leaf.begin(),leaf.end(),
        [](unsigned char c){return c>=0x80;});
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
    (void)utf8_units(guest);
    // Independent stage readback checks final exact names. New Unicode leaf
    // names remain refused until native filesystem collation is modelled;
    // exact existing Unicode targets can be replaced or deleted safely.
    for(unsigned char c:guest)
        if(c<32 || c==127 || c==':' || c=='*' || c=='?' || c=='"' ||
           c=='<' || c=='>' || c=='|') reject("unsupported guest name");
    return {index-1,std::move(guest)};
}
struct Entry {
    std::string path;
    bool directory;
    std::uint32_t attrs, dos_time;
    std::uint64_t size;
    std::array<std::uint64_t,4> filesystem_times;
    std::vector<VolumeNamedStream> named_streams;
};
std::vector<PartitionRange> ranges(VirtualDiskReader& disk) {
    const auto capacity=disk.size();
    const auto sector=disk.logical_sector_size();
    if(sector!=512 && sector!=4096) reject("invalid virtual sector size");
    std::vector<PartitionRange> result;
    for(const auto& p:inspect_partition_table(disk,sector)) {
        if(p.first_lba>capacity/sector || p.sector_count>capacity/sector-p.first_lba)
            reject("invalid virtual partition range");
        result.push_back({p.first_lba*sector,p.sector_count*sector});
    }
    return result;
}
std::unique_ptr<VolumeReader> open_volume(VirtualDiskReader& disk,PartitionRange range,
                                         std::uint32_t& filesystem) {
    const auto boot=disk.read(range.offset,512);
    const std::string_view oem(reinterpret_cast<const char*>(boot.data()+3),8);
    if(oem=="NTFS    ") {
        filesystem=1; return std::make_unique<NtfsVolume>(disk,range.offset,range.length);
    }
    filesystem=2; return std::make_unique<FatVolume>(disk,range.offset,range.length);
}
void sort_entries(std::vector<PlannedEntry>& entries) {
    std::sort(entries.begin(),entries.end(),[](const PlannedEntry& a,const PlannedEntry& b){
        return a.path<b.path;
    });
}
// Bound native verification memory even for large streams. A mismatch makes
// the ostream fail, which causes the existing extractors to abort.
class CompareBuffer final : public std::streambuf {
public:
    explicit CompareBuffer(const fs::path& path):input_(path,std::ios::binary) {}
    bool opened() const {return input_.is_open();}
    bool complete() {return equal_ && input_.peek()==traits_type::eof() && input_.eof() && !input_.bad();}
protected:
    std::streamsize xsputn(const char* data,std::streamsize size) override {
        std::streamsize done=0;
        while(done<size) {
            const auto take=(std::min)(size-done,static_cast<std::streamsize>(buffer_.size()));
            if(!input_.read(buffer_.data(),take) ||
               !std::equal(buffer_.data(),buffer_.data()+take,data+done)) {
                equal_=false; return done;
            }
            done+=take;
        }
        return done;
    }
    int_type overflow(int_type c) override {
        if(traits_type::eq_int_type(c,traits_type::eof())) return traits_type::not_eof(c);
        const char ch=traits_type::to_char_type(c);
        return xsputn(&ch,1)==1?c:traits_type::eof();
    }
private:
    std::ifstream input_;
    std::array<char,64*1024> buffer_{};
    bool equal_=true;
};

 // Independent stream fingerprint with fixed 64-KiB boundaries, regardless
 // of the extractors' write sizes. Chain SHA-256(previous digest || block);
 // compare the exact declared length separately. This is deliberately not
 // advertised as a conventional whole-file SHA-256.
class StreamFingerprint final : public std::streambuf {
public:
    StreamFingerprint(std::uint64_t size,const std::function<void(std::uint64_t)>& progress)
        :remaining_(size),progress_(progress) {}
    bool finish(boot_profile::Digest& digest) {
        if(remaining_!=0 || !valid_) return false;
        if(used_) flush_block();
        digest=digest_;
        return true;
    }
protected:
    std::streamsize xsputn(const char* data,std::streamsize count) override {
        if(count<0 || static_cast<std::uint64_t>(count)>remaining_) {
            valid_=false; return 0;
        }
        std::streamsize done=0;
        while(done<count) {
            const auto take=(std::min)(static_cast<std::size_t>(count-done),chunk_size-used_);
            std::memcpy(buffer_.data()+digest_.size()+used_,data+done,take);
            used_+=take;
            done+=static_cast<std::streamsize>(take);
            remaining_-=take;
            if(used_==chunk_size) flush_block();
        }
        return done;
    }
    int_type overflow(int_type c) override {
        if(traits_type::eq_int_type(c,traits_type::eof())) return traits_type::not_eof(c);
        const char ch=traits_type::to_char_type(c);
        return xsputn(&ch,1)==1?c:traits_type::eof();
    }
private:
    void flush_block() {
        std::copy(digest_.begin(),digest_.end(),buffer_.begin());
        digest_=boot_profile::sha256(std::span<const std::uint8_t>(buffer_.data(),digest_.size()+used_));
        const auto bytes=used_;
        used_=0;
        progress_(bytes);
    }
    static constexpr std::size_t chunk_size=64*1024;
    boot_profile::Digest digest_{};
    std::array<std::uint8_t,32+chunk_size> buffer_{};
    std::uint64_t remaining_;
    const std::function<void(std::uint64_t)>& progress_;
    std::size_t used_=0;
    bool valid_=true;
};
bool fingerprint(VolumeReader& volume,const PlannedEntry& entry,
                 const std::function<void(std::uint64_t)>& progress,
                 boot_profile::Digest& digest) {
    StreamFingerprint buffer(entry.size,progress);
    std::ostream output(&buffer);
    // Propagate EditCancelled from streambuf; otherwise ostream swallows it.
    output.exceptions(std::ios::badbit);
    volume.extract(entry.path,output);
    return bool(output) && buffer.finish(digest);
}
bool fingerprint(VolumeReader& volume,const PlannedNamedStream& entry,
                 const std::function<void(std::uint64_t)>& progress,
                 boot_profile::Digest& digest) {
    StreamFingerprint buffer(entry.size,progress);
    std::ostream output(&buffer);
    output.exceptions(std::ios::badbit);
    if(!volume.extract_named_stream(entry.path,entry.name,output)) return false;
    return bool(output) && buffer.finish(digest);
}

}
WcxEditPlan plan_vhdx_wcx_edit(const fs::path& image,
                              const std::vector<ArchiveChange>& changes,bool infer_delete_type) {
    VirtualDiskReader disk(image);
    return plan_vhdx_wcx_edit(disk,changes,infer_delete_type);
}
WcxEditPlan plan_vhdx_wcx_edit(VirtualDiskReader& disk,
                              const std::vector<ArchiveChange>& changes,bool infer_delete_type) {
    if(changes.empty() || changes.size()>1024) reject("invalid virtual edit batch size");
    std::vector<Target> targets;
    for(const auto& change:changes) {
        auto t=target(change.path);
        if(!targets.empty() && t.partition!=targets.front().partition)
            reject("virtual edit batch crosses partitions");
        targets.push_back(std::move(t));
    }
    if(disk.format()!=VirtualDiskFormat::vhdx) reject("experimental planner requires VHDX");
    WcxEditPlan plan;
    plan.capacity=disk.size(); plan.sector=disk.logical_sector_size();
    plan.partition=targets.front().partition;
    plan.ranges=ranges(disk);
    if(!match_partition(plan.ranges,plan.ranges,plan.partition,plan.capacity,plan.sector))
        reject("invalid virtual partition table");
    auto volume=open_volume(disk,plan.ranges[plan.partition],plan.filesystem);
    const auto files=volume->list();
    std::map<std::string,Entry> entries;
    for(const auto& file:files)
        if(!entries.emplace(fold(file.path),Entry{file.path,file.directory,
                file.attributes,file.dos_time,file.directory?0:file.size,
                file.filesystem_times,file.named_streams}).second)
            reject("ambiguous native guest names");
    std::set<std::string> seen;
    std::set<std::string> mutable_metadata;
    for(std::size_t i=0;i<changes.size();++i) {
        const auto& change=changes[i]; const auto& guest=targets[i].guest;
        const auto key=fold(guest);
        if(!seen.insert(key).second) reject("duplicate guest edit target");
        mutable_metadata.insert(key);
        // Check every ancestor, not only the immediate parent.
        for(auto pos=guest.find('/');pos!=std::string::npos;pos=guest.find('/',pos+1)) {
            const auto prefix=guest.substr(0,pos);
            mutable_metadata.insert(fold(prefix));
            const auto parent=entries.find(fold(prefix));
            if(parent==entries.end() || !parent->second.directory ||
               parent->second.path!=prefix || (parent->second.attrs&0x400))
                reject("missing or unsafe guest ancestor");
        }
        auto old=entries.find(key);
        if(old==entries.end() && !change.remove && unicode_leaf(guest))
            reject("new Unicode guest name requires collation support");
        if(old!=entries.end() && (old->second.path!=guest ||
            (!(change.remove && infer_delete_type) && old->second.directory!=change.directory) || (old->second.attrs&0x400)))
            reject("guest target type, case or reparse mismatch");
        PlannedOperation op; op.guest_path=guest;
        if(change.remove) {
            if(!change.source.empty() || old==entries.end()) reject("invalid guest deletion");
            const bool directory=old->second.directory;
            if(directory) {
                const auto prefix=key+"/";
                const auto child=entries.lower_bound(prefix);
                if(child!=entries.end() && child->first.starts_with(prefix))
                    reject("guest directory is not empty");
            }
            op.code=directory?4:3; entries.erase(old);
        } else if(change.directory) {
            if(old!=entries.end()) reject("guest directory already exists");
            if(!change.source.empty() &&
               (!fs::is_directory(fs::symlink_status(change.source)) || !fs::is_empty(change.source)))
                reject("only empty source directories supported");
            op.code=2; entries.emplace(key,Entry{guest,true,0,0,0,{},{}});
        } else {
            if(change.source.empty() || !fs::is_regular_file(fs::symlink_status(change.source)))
                reject("guest payload must be a regular host file");
            op.code=1; op.payload=fs::absolute(change.source);
            const auto bytes=fs::file_size(op.payload);
            if(old==entries.end()) entries.emplace(key,Entry{guest,false,0,0,bytes,{},{}});
            else old->second.size=bytes;
        }
        plan.operations.push_back(std::move(op));
    }
    for(const auto& pair:entries) {
        const auto& entry=pair.second;
        plan.expected_entries.push_back({entry.path,entry.size,entry.directory});
        if(!mutable_metadata.contains(pair.first))
            plan.unchanged_metadata.push_back({entry.path,entry.dos_time,
                entry.attrs,entry.filesystem_times});
        for(const auto& stream:entry.named_streams)
            plan.expected_named_streams.push_back(
                {entry.path,stream.name,stream.size});
    }
    sort_entries(plan.expected_entries);
    std::sort(plan.expected_named_streams.begin(),plan.expected_named_streams.end(),
        [](const PlannedNamedStream& a,const PlannedNamedStream& b) {
            return a.path<b.path || (a.path==b.path && a.name<b.name);
        });
    return plan;
}
bool verify_vhdx_wcx_stage(const fs::path& image,const WcxEditPlan& plan) {
    VirtualDiskReader disk(image);
    return verify_vhdx_wcx_stage(disk,plan);
}
bool verify_vhdx_wcx_stage(VirtualDiskReader& disk,const WcxEditPlan& plan) {
    if(disk.format()!=VirtualDiskFormat::vhdx || disk.size()!=plan.capacity ||
       disk.logical_sector_size()!=plan.sector || ranges(disk)!=plan.ranges ||
       plan.partition>=plan.ranges.size()) return false;
    std::uint32_t filesystem=0;
    auto volume=open_volume(disk,plan.ranges[plan.partition],filesystem);
    if(filesystem!=plan.filesystem) return false;
    std::vector<PlannedEntry> actual;
    for(const auto& file:volume->list())
        actual.push_back({file.path,file.directory?0:file.size,file.directory});
    sort_entries(actual);
    if(actual!=plan.expected_entries) return false;
    for(const auto& op:plan.operations) {
        if(op.code!=1) continue;
        CompareBuffer buffer(op.payload);
        if(!buffer.opened()) return false;
        std::ostream output(&buffer);
        volume->extract(op.guest_path,output);
        if(!output || !buffer.complete()) return false;
    }
    return true;
}
bool verify_vhdx_wcx_stage(VirtualDiskReader& original,VirtualDiskReader& staged,
                          const WcxEditPlan& plan,const ProtectedReadbackProgress& progress) {
    if(original.format()!=VirtualDiskFormat::vhdx || original.size()!=plan.capacity ||
       original.logical_sector_size()!=plan.sector || ranges(original)!=plan.ranges ||
       !match_partition(plan.ranges,plan.ranges,plan.partition,plan.capacity,plan.sector))
        return false;
    if(!verify_vhdx_wcx_stage(staged,plan)) return false;
    const auto selected=plan.ranges[plan.partition];
    // Full complement of the selected partition, including boot code,
    // partition tables, unallocated gaps and every other guest partition.
    std::set<std::string> written;
    for(const auto& op:plan.operations) if(op.code==1) written.insert(op.guest_path);
    // Deleted entries are absent from expected_entries; written files are
    // already compared to the locked host payload by the single-reader gate.
    std::vector<const PlannedEntry*> untouched;
    auto total=plan.capacity-selected.length;
    for(const auto& entry:plan.expected_entries) {
        if(entry.directory || written.contains(entry.path)) continue;
        if(entry.size>((std::numeric_limits<std::uint64_t>::max)()-total)/2) return false;
        total+=entry.size*2;
        untouched.push_back(&entry);
    }
    for(const auto& stream:plan.expected_named_streams) {
        if(stream.size>((std::numeric_limits<std::uint64_t>::max)()-total)/2)
            return false;
        total+=stream.size*2;
    }
    std::uint64_t done=0;
    auto report=[&] {
        if(progress && !progress(done,total)) throw EditCancelled();
    };
    auto compare=[&](std::uint64_t begin,std::uint64_t end) {
        while(begin<end) {
            constexpr std::uint64_t chunk=1024*1024;
            const auto count=static_cast<std::size_t>((std::min)(chunk,end-begin));
            const auto before=original.read(begin,count);
            const auto after=staged.read(begin,count);
            if(before.size()!=count || after.size()!=count || before!=after) return false;
            done+=count;
            begin+=count;
            report();
        }
        return true;
    };
    report();
    if(!compare(0,selected.offset) ||
       !compare(selected.offset+selected.length,plan.capacity)) return false;
    std::uint32_t source_fs=0,stage_fs=0;
    auto source_volume=open_volume(original,selected,source_fs);
    auto stage_volume=open_volume(staged,selected,stage_fs);
    if(source_fs!=plan.filesystem || stage_fs!=plan.filesystem) return false;
    auto metadata=[](VolumeReader& volume) {
        std::map<std::string,PlannedMetadata> result;
        for(const auto& entry:volume.list())
            result.emplace(entry.path,PlannedMetadata{entry.path,entry.dos_time,
                entry.attributes,entry.filesystem_times});
        return result;
    };
    const auto source_metadata=metadata(*source_volume);
    const auto stage_metadata=metadata(*stage_volume);
    for(const auto& expected:plan.unchanged_metadata) {
        const auto before=source_metadata.find(expected.path);
        const auto after=stage_metadata.find(expected.path);
        if(before==source_metadata.end() || after==stage_metadata.end() ||
           before->second!=expected || after->second!=expected) return false;
    }
    std::set<std::string> remaining_paths;
    for(const auto& entry:plan.expected_entries)
        remaining_paths.insert(entry.path);
    auto named=[&](VolumeReader& volume) {
        std::vector<PlannedNamedStream> result;
        for(const auto& entry:volume.list()) {
            if(!remaining_paths.contains(entry.path)) continue;
            for(const auto& stream:entry.named_streams)
                result.push_back({entry.path,stream.name,stream.size});
        }
        std::sort(result.begin(),result.end(),
            [](const PlannedNamedStream& a,const PlannedNamedStream& b) {
                return a.path<b.path || (a.path==b.path && a.name<b.name);
            });
        return result;
    };
    if(named(*source_volume)!=plan.expected_named_streams ||
       named(*stage_volume)!=plan.expected_named_streams) return false;
    const std::function<void(std::uint64_t)> advance=[&](std::uint64_t bytes) {
        done+=bytes;
        report();
    };
    for(const auto* entry:untouched) {
        report();
        boot_profile::Digest before{},after{};
        if(!fingerprint(*source_volume,*entry,advance,before) ||
           !fingerprint(*stage_volume,*entry,advance,after) || before!=after) return false;
    }
    for(const auto& entry:plan.expected_named_streams) {
        report();
        boot_profile::Digest before{},after{};
        if(!fingerprint(*source_volume,entry,advance,before) ||
           !fingerprint(*stage_volume,entry,advance,after) || before!=after)
            return false;
    }
    return done==total;
}
}
