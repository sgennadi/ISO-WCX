#include "iso_wcx/archive_edit.hpp"
#include "iso_wcx/boot_profile_sha256.hpp"
#include "iso_wcx/disc.hpp"
#include "iso_wcx/edit_transaction.hpp"
#include "iso_wcx/image_stage_clone.hpp"
#include "iso_wcx/optical_edit_guard.hpp"
#include "iso_wcx/optical_extent_index.hpp"
#include "iso_wcx/rock_ridge.hpp"
#include "iso_wcx/udf_edit_inspection.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace iso_wcx { namespace {
using Bytes=std::vector<unsigned char>;
constexpr std::uint32_t block=2048;
constexpr std::uint64_t iso_max_section=0xfffff800ull;
// Defined below Image; needed while validating hidden El Torito extents.
bool intersect(std::uint64_t a,std::uint64_t a_bytes,
               std::uint64_t b,std::uint64_t b_bytes) noexcept;
void need(bool ok,const char* message) { if(!ok)throw EditUnsupported(message); }
std::uint32_t le(const Bytes& b,std::size_t p,unsigned n=4) {
    need(p+n<=b.size(),"truncated ISO field");std::uint32_t v=0;
    for(unsigned i=0;i<n;++i)v|=std::uint32_t(b[p+i])<<(8*i);
    return v;
}
std::uint64_t le64(const Bytes& b,std::size_t p) {
    return std::uint64_t(le(b,p))|(std::uint64_t(le(b,p+4))<<32);
}
// UEFI GPT uses the IEEE CRC32 polynomial, not the UDF tag CRC16.
std::uint32_t gpt_crc32(const Bytes& bytes) {
    std::uint32_t crc=0xffffffffu;
    for(const auto value:bytes) {
        crc^=value;
        for(unsigned i=0;i<8;++i)
            crc=(crc>>1)^((crc&1u)?0xedb88320u:0u);
    }
    return ~crc;
}
void put(Bytes& b,std::size_t p,std::uint32_t v,unsigned n=4,bool big=false) {
    for(unsigned i=0;i<n;++i)b.at(p+i)=static_cast<unsigned char>(v>>(8*(big?n-1-i:i)));
}
void both(Bytes& b,std::size_t p,std::uint32_t v,unsigned n=4){put(b,p,v,n);put(b,p+n,v,n,true);}
std::string upper(std::string s){for(auto& c:s)if(c>='a'&&c<='z')c=char(c-32);return s;}
std::u16string utf16(const std::string& text) {
    std::u16string out;
    for(std::size_t i=0;i<text.size();) {
        const auto c=static_cast<unsigned char>(text[i++]);
        unsigned value=c,count=0;
        if(c<128) {
            need(c>=32 && c!=127,"invalid control in Joliet name");
        } else if(c>=0xc2&&c<=0xdf) {
            value=c&31;count=1;
        } else if(c>=0xe0&&c<=0xef) {
            value=c&15;count=2;
        } else if(c>=0xf0&&c<=0xf4) {
            value=c&7;count=3;
        } else {
            throw EditUnsupported("invalid leading UTF-8 byte in Joliet name");
        }
        for(unsigned j=0;j<count;++j) {
            need(i<text.size(),"truncated UTF-8");
            const auto x=static_cast<unsigned char>(text[i++]);
            need((x&0xc0)==0x80,"invalid UTF-8 continuation");
            value=(value<<6)|(x&63);
        }
        need((count!=1||value>=128) &&
             (count!=2||value>=2048) &&
             (count!=3||value>=65536) &&
             value<=0x10ffff &&
             !(value>=0xd800&&value<=0xdfff),"overlong or invalid UTF-8");
        if(value<=0xffff) out.push_back(static_cast<char16_t>(value));
        else {
            value-=0x10000;
            out.push_back(static_cast<char16_t>(0xd800+(value>>10)));
            out.push_back(static_cast<char16_t>(0xdc00+(value&0x3ff)));
        }
    }
    return out;
}
std::string decode(const Bytes& name,bool joliet,bool directory) {
    std::string s;
    if(!joliet) s.assign(name.begin(),name.end());
    else {
        need((name.size()%2)==0,"invalid Joliet UTF-16 byte length");
        for(std::size_t i=0;i<name.size();i+=2) {
            unsigned cp=(unsigned(name[i])<<8)|name[i+1];
            if(cp>=0xd800&&cp<=0xdbff) {
                need(i+3<name.size(),"truncated Joliet surrogate pair");
                const auto low=(unsigned(name[i+2])<<8)|name[i+3];
                need(low>=0xdc00&&low<=0xdfff,"invalid Joliet surrogate pair");
                cp=0x10000+((cp-0xd800)<<10)+(low-0xdc00);i+=2;
            } else {
                need(cp<0xdc00||cp>0xdfff,"isolated Joliet low surrogate");
            }
            if(cp<128) s+=static_cast<char>(cp);
            else if(cp<2048) {
                s+=static_cast<char>(0xc0|(cp>>6));
                s+=static_cast<char>(0x80|(cp&63));
            } else if(cp<65536) {
                s+=static_cast<char>(0xe0|(cp>>12));
                s+=static_cast<char>(0x80|((cp>>6)&63));
                s+=static_cast<char>(0x80|(cp&63));
            } else {
                s+=static_cast<char>(0xf0|(cp>>18));
                s+=static_cast<char>(0x80|((cp>>12)&63));
                s+=static_cast<char>(0x80|((cp>>6)&63));
                s+=static_cast<char>(0x80|(cp&63));
            }
        }
    }
    // ECMA-119 primary file identifiers use a mandatory separator
    // before the extension, even when the extension is empty (README.;1).
    // The Disc reader already displays these names without the separator.
    // Normalize only this on-disc identifier syntax, never an incoming
    // filesystem path, Rock Ridge NM, directory or arbitrary Joliet name.
    if(!directory && s.ends_with(";1")) {
        s.resize(s.size()-2);
        if(!joliet && s.size()>1 && s.back()=='.' &&
           s.find('.')==s.size()-1)
            s.pop_back();
    }
    need(s.find_first_of("/\\\\")==std::string::npos,
         "ISO directory identifier contains a path separator");
    try {
        return edit_path(s);
    } catch(const EditUnsupported& e) {
        throw EditUnsupported(std::string(joliet?"Joliet":"ISO9660")+
            " on-disc identifier: "+e.what());
    }
}
struct FileSection {
    std::uint32_t lba{},length{};
    bool operator==(const FileSection&) const = default;
};
struct Node {
    std::string name,logical;
    Bytes record,identifier,joliet_identifier,joliet_record;
    std::uint64_t record_at=0,joliet_record_at=0;
    Bytes rr_record,rr_dot,rr_parent;
    bool rr=false,rr_uneditable=false;
    std::size_t old_subdirs=0;
    bool directory=false;
    std::uint32_t lba=0;
    std::uint64_t size=0;
    std::vector<FileSection> sections;
    // Retain all original continuation records, not just their extents.
    // The primary and Joliet records may carry distinct attributes.
    std::vector<Bytes> continuation_records,joliet_continuation_records;
    // Fresh Level-3 records are planned before ISO directory sizing.
    // Shared VAT data is supplied by UDF, not by an ISO source stream.
    bool regenerate_sections=false;
    std::filesystem::path source;
    Node* parent=nullptr;
    std::vector<std::unique_ptr<Node>> children;
    std::array<std::uint32_t,2> new_lba{},new_size{};
};
// File sections need not be adjacent on the medium.
template<class F> void each_extent(const Node& n,F&& visit) {
    if(n.directory || n.sections.empty())
        visit(std::uint64_t(n.lba)*block,n.size);
    else for(const auto& part:n.sections)
        visit(std::uint64_t(part.lba)*block,std::uint64_t(part.length));
}
bool iso_item_matches_sections(const Item& item,const Node& node) {
    if(item.size!=node.size || item.extents.size()!=node.sections.size())return false;
    for(std::size_t part=0;part<node.sections.size();++part) {
        const auto& e=item.extents[part];
        const auto& section=node.sections[part];
        if(e.sparse || e.offset!=std::uint64_t(section.lba)*block ||
           e.length!=section.length)return false;
    }
    return !node.sections.empty();
}
// Compare complete logical-to-physical mappings, not allocation
// descriptor boundaries. Merge adjacent runs in logical order, never
// sort the mapping itself (sorting would accept reordered file bytes).
// Newly allocated shared VAT data still requires one contiguous run.
bool shared_physical_mapping(const Item& item,const Node& node,
                             bool require_contiguous=false) {
    if(node.directory || item.directory || !node.size ||
       item.size!=node.size || !item.inline_data.empty() ||
       !item.direct_source.empty() || node.sections.empty() ||
       item.extents.empty() || node.lba!=node.sections.front().lba)return false;
    using Runs=std::vector<std::pair<std::uint64_t,std::uint64_t>>;
    auto append=[](Runs& runs,std::uint64_t at,std::uint64_t length,
                   std::uint64_t& remaining) {
        if(!length || length>remaining ||
           length>std::numeric_limits<std::uint64_t>::max()-at)return false;
        remaining-=length;
        if(!runs.empty() && runs.back().first+runs.back().second==at)
            runs.back().second+=length;
        else runs.emplace_back(at,length);
        return true;
    };
    Runs optical,udf;
    auto remaining=node.size;
    for(const auto& section:node.sections)
        if(!append(optical,std::uint64_t(section.lba)*block,
                   section.length,remaining))return false;
    if(remaining || (require_contiguous && optical.size()!=1))return false;
    remaining=node.size;
    for(const auto& extent:item.extents)
        if(extent.sparse || !append(udf,extent.offset,extent.length,remaining))
            return false;
    if(remaining || optical!=udf)return false;
    // Equality proves both namespaces have identical mappings. Reject
    // self-aliases even if both describe the same overlapping ranges.
    // Sort only a separate physical protection check after equality.
    std::sort(optical.begin(),optical.end());
    for(std::size_t i=1;i<optical.size();++i)
        if(optical[i-1].second>optical[i].first-optical[i-1].first)return false;
    return true;
}
std::string iso_alias(const std::string& name,bool directory,unsigned salt=0);
class Image {
public:
    std::ifstream file;
    std::uint64_t size;
    std::vector<std::pair<std::uint32_t,Bytes>> descriptors;
    std::set<std::uint32_t> boot_lbas;
    std::set<std::uint32_t> boot_descriptor_lbas;
    struct BootEntry {
        std::uint32_t lba=0;
        std::uint8_t media=0;
        std::uint16_t initial_512_sectors=0;
        bool operator==(const BootEntry&) const = default;
    };
    std::vector<BootEntry> boot_entries;
    std::vector<std::pair<std::uint64_t,std::uint64_t>> boot_regions;
    bool boot_regions_bounded=true;
    std::set<std::uint32_t> unbounded_boot_lbas;
    std::vector<std::pair<std::uint64_t,std::uint64_t>> udf_metadata_regions;
    std::set<std::uint64_t> udf_anchor_lbas;
    EditProtectedRanges iso_auxiliary_regions;
    EditProtectedRanges hybrid_protected_regions;
    bool gpt_hybrid=false;
    // Only a proved MBR partition-offset namespace can share writable
    // physical payloads with the primary absolute namespace.
    std::vector<std::pair<std::uint32_t,Bytes>> offset_descriptors;
    std::vector<EditProtectedRanges> offset_payload_views;
    EditProtectedRanges offset_directory_regions;
    struct OffsetRecord {
        std::uint64_t data_at{},data_bytes{},length_at{},parent_at{},parent_bytes{};
        bool operator==(const OffsetRecord&) const = default;
    };
    std::vector<std::vector<OffsetRecord>> offset_file_records;
    std::uint64_t offset_partition_end=0;
    std::uint32_t offset_partition_blocks=0;
    std::uint64_t gpt_first_usable=0,gpt_last_usable=0;
    std::optional<std::uint8_t> susp_skip;
    // Joliet directories may occupy different sectors from Primary ISO.
    // Retain both namespaces' extents when protecting hidden boot media.
    std::vector<std::pair<std::uint64_t,std::uint64_t>> joliet_regions;
    EditProtectedRanges joliet_directory_regions;
    std::uint32_t terminator_lba=0;
    std::unique_ptr<Node> root;
    // RRIP bridges may expose independent primary and Joliet names.
    // Retain the literal supplementary tree for exact record patches.
    std::unique_ptr<Node> rr_bridge_joliet_root;
    bool joliet=false;
    bool udf_bridge=false;
    bool hybrid_system_area=false; // MBR/GPT present; partition-aware edits only
    bool has_multi_extent=false;
    bool iso_system_use=false; // RRIP/SUSP metadata must never be discarded
    // A read-only RRIP envelope proof for independent UDF mutations.
    // Does not authorize rebuilding any optical directory record.
    bool rr_bridge_preservable=true;
    bool rr_bridge_has_hardlinks=false;
    bool rr_rebuild=false;
    // Opt-in strict RRIP remaster; the legacy byte-only patcher still
    // accepts independently named or unmatched Joliet namespaces.
    bool hybrid_rr_strict=false;
    std::uint32_t declared_volume_blocks=0;
    std::uint32_t primary_volume_blocks=0;
    std::uint32_t supplementary_volume_blocks=0;
    std::size_t items=0;
    explicit Image(const std::filesystem::path& p,bool allow_udf_bridge=false,
                   bool strict_hybrid_rr=false,bool allow_hybrid_rr_level3=false)
        :file(p,std::ios::binary),size(std::filesystem::file_size(p)),
         hybrid_rr_strict(strict_hybrid_rr) {
        need(file.good()&&size>=18*block&&size%block==0&&size/block<0xffffffffu,"unsupported ISO size/layout");
        const auto system=read(0,16*block);
        hybrid_system_area=std::any_of(system.begin(),system.end(),
                                     [](auto c){return c!=0;});
        if(hybrid_system_area) {
            // Partition-bearing media may only use the equal-length
            // payload writer. No partition resizing or GPT relocation.
            need(system[510]==0x55 && system[511]==0xaa,
                 "nonzero ISO system area is not a recognized MBR");
            gpt_hybrid=std::memcmp(system.data()+512,"EFI PART",8)==0;
            for(const std::size_t offset:{2048u,4096u})
                need(std::memcmp(system.data()+offset,"EFI PART",8)!=0,
                     "GPT with non-512-byte logical sectors is not yet writable");
            const auto limit=size/512u;
            bool has_partition=false,protective=false;
            for(std::size_t i=0;i<4;++i) {
                const auto at=446u+i*16u;
                const auto type=system[at+4];
                need(system[at]==0 || system[at]==0x80,
                     "isohybrid MBR has an invalid boot status");
                const auto begin=le(system,at+8);
                const auto length=le(system,at+12);
                if(type) {
                    need(length && begin<limit && length<=limit-begin,
                         "isohybrid MBR partition exceeds the image");
                    has_partition=true;
                    if(type==0xee) {
                        need(!protective && gpt_hybrid && system[at]==0 &&
                             begin==1 &&
                             length==std::min<std::uint64_t>(limit-1,0xffffffffull),
                             "invalid protective MBR for GPT hybrid ISO");
                        protective=true;
                    } else if(begin!=0) {
                        // A partition starting at disk LBA 0 is the
                        // traditional whole-ISO isohybrid container.
                        // Every separately addressed MBR partition,
                        // including an ESP or extended container, stays
                        // byte-for-byte immutable.
                        hybrid_protected_regions.emplace_back(
                            std::uint64_t(begin)*512u,std::uint64_t(length)*512u);
                    }
                }else{
                    need(!begin && !length,
                         "isohybrid MBR contains an inconsistent empty partition");
                }
            }
            need(has_partition,"nonzero ISO system area has no valid MBR partition");
            if(gpt_hybrid) {
                need(protective,"GPT hybrid ISO lacks a protective MBR");
                validate_gpt();
            }
        }
        // Detect UDF bridges. General directory rebuilding is still
        // forbidden: only a separately validated equal-length data edit
        // may leave both on-disc ISO and UDF namespaces unchanged.
        for(std::uint32_t lba=16;lba<256&&std::uint64_t(lba+1)*block<=size;++lba) {
            auto b=read(std::uint64_t(lba)*block,8);
            if(!std::memcmp(b.data()+1,"BEA01",5)||
               !std::memcmp(b.data()+1,"NSR02",5)||
               !std::memcmp(b.data()+1,"NSR03",5))
                udf_bridge=true;
        }
        // A damaged or nonstandard bridge can be missing its VRS sequence
        // while still carrying live UDF anchors. Never rewrite only the ISO
        // namespace of an image with a plausible ECMA-167 AVDP.
        const auto sectors=size/block;
        auto avdp=[&](std::uint64_t lba) {
            if(lba>=sectors)return false;
            const auto tag=read(lba*block,16);
            if(le(tag,0,2)!=2 || (le(tag,2,2)!=2 && le(tag,2,2)!=3) ||
               le(tag,12)!=lba)return false;
            unsigned sum=0;
            for(std::size_t i=0;i<tag.size();++i)
                if(i!=4)sum+=tag[i];
            return static_cast<unsigned char>(sum)==tag[4];
        };
        auto add_udf_anchor=[&](std::uint64_t lba) {
            if(!avdp(lba))return false;
            udf_anchor_lbas.insert(lba);
            udf_metadata_regions.emplace_back(lba*block,block);
            // Both descriptor sequences described by the AVDP are immutable
            // when the payload-only bridge patcher is active.
            const auto descriptor=read(lba*block,32);
            for(const std::size_t offset:{std::size_t(16),std::size_t(24)}) {
                const auto length=le(descriptor,offset);
                const auto start=le(descriptor,offset+4);
                if(!length)continue;
                need(start<=sectors && length<=size-std::uint64_t(start)*block,
                     "UDF volume descriptor sequence outside ISO image");
                udf_metadata_regions.emplace_back(
                    std::uint64_t(start)*block,length);
            }
            return true;
        };
        // The UDF reader also accepts a valid AVDP at sector 512. Missing
        // this position would let the ISO writer misclassify a real UDF
        // bridge as plain ISO9660 and rebuild its metadata destructively.
        // Inspect every candidate, even if VRS or an earlier anchor matched,
        // so backup anchor and descriptor extents stay protected too.
        if(add_udf_anchor(256))udf_bridge=true;
        if(sectors>512 && add_udf_anchor(512))udf_bridge=true;
        // ECMA-167 N is the last logical sector, not the sector count.
        // Accept both N-256 and the legacy count-256 probe.
        if(sectors>257 && add_udf_anchor(sectors-257))udf_bridge=true;
        if(sectors>256 && add_udf_anchor(sectors-256))udf_bridge=true;
        if(sectors && add_udf_anchor(sectors-1))udf_bridge=true;
        need(allow_udf_bridge || !udf_bridge,
             "ISO/UDF Bridge directory edits require a synchronized UDF writer");
        Bytes primary,supplementary;bool end=false;
        for(std::uint32_t lba=16;lba<64;++lba){auto b=read(std::uint64_t(lba)*block,block);need(std::memcmp(b.data()+1,"CD001",5)==0&&b[6]==1,"unsupported ISO descriptors");
            if(b[0]==255){end=true;terminator_lba=lba;break;}
            if(b[0]==0){need(std::memcmp(b.data()+7,"EL TORITO SPECIFICATION",23)==0,"unsupported boot descriptor");boot_descriptor_lbas.insert(lba);boot_catalog(le(b,71));continue;}
            need(b[0]==1||b[0]==2,"unsupported ISO descriptor type");
            if(b[0]==1){need(primary.empty(),"multiple primary descriptors");primary=b;}
            else {need(supplementary.empty()&&b[88]=='%'&&b[89]=='/'&&(b[90]=='@'||b[90]=='C'||b[90]=='E'),"unsupported supplementary descriptor");supplementary=b;joliet=true;}
            need(le(b,128,2)==block&&le(b,120,2)==1&&le(b,124,2)==1,"unsupported volume geometry");
            // Some valid ISO files are padded after the declared ISO9660
            // volume. A strict equality test rejected F5/delete on them,
            // even though none of the ISO metadata or data lives in the pad.
            const auto volume_blocks=le(b,80);
            need(volume_blocks>=18 && volume_blocks<=sectors,
                 "ISO descriptor volume exceeds actual image bounds");
            // Primary and Joliet are independent volume descriptors.
            // Some mastering tools declare different bounded view sizes.
            // Preserve the larger view's complete source prefix; the writer
            // will normalize both descriptors to the rebuilt image size.
            if(b[0]==1)primary_volume_blocks=volume_blocks;
            else supplementary_volume_blocks=volume_blocks;
            declared_volume_blocks=std::max(declared_volume_blocks,volume_blocks);
            descriptors.emplace_back(lba,std::move(b));
        }
        need(end&&!primary.empty(),"missing ISO primary/terminator");
        // Detect any extra descriptor before selecting a write route.
        if(hybrid_system_area) {
            std::vector<std::uint32_t> extra;
            for(std::uint64_t lba=std::uint64_t(terminator_lba)+1;
                lba<std::min<std::uint64_t>(sectors,64u);++lba) {
                const auto vd=read(lba*block,7);
                if(vd[6]==1 && std::memcmp(vd.data()+1,"CD001",5)==0 &&
                   (vd[0]==1 || vd[0]==2))
                    extra.push_back(static_cast<std::uint32_t>(lba));
            }
            if(!extra.empty()) {
                const auto unsupported="additional ISO volume descriptor after first terminator at LBA "+
                    std::to_string(extra.front())+"; partition-offset namespace validation required";
                // Initial profile: non-GPT MBR ISO partition starts at
                // 64 disk sectors = 16 optical blocks. No arbitrary
                // secondary volume or other partition type is unlocked.
                if(gpt_hybrid || udf_bridge || strict_hybrid_rr ||
                   extra.front()!=32 || extra.size()!=(joliet?2u:1u) ||
                   (joliet && extra[1]!=33))
                    throw EditUnsupported(unsupported);
                unsigned candidates=0;
                for(unsigned i=0;i<4;++i) {
                    const auto at=446u+i*16u;
                    const auto type=system[at+4];
                    if(type && !le(system,at+8))
                        throw EditUnsupported(unsupported);
                    // Dell/SUSE-style ISO mastering uses type 0xCD, often
                    // with an appended EFI partition. This only admits a
                    // candidate; all namespace/ownership checks still apply.
                    if((type!=0x17 && type!=0x83 && type!=0xcd) || le(system,at+8)!=64)
                        continue;
                    ++candidates;
                    offset_partition_end=(64ull+le(system,at+12))*512u;
                }
                if(candidates!=1 || offset_partition_end<=35ull*block)
                    throw EditUnsupported(unsupported);
                offset_partition_blocks=16;
                for(const auto lba:extra) {
                    auto vd=read(std::uint64_t(lba)*block,block);
                    need(vd[0]==(lba==32?1:2),
                         "partition-offset descriptor order differs");
                    if(lba!=32)
                        need(vd[88]=='%' && vd[89]=='/' &&
                             (vd[90]=='@'||vd[90]=='C'||vd[90]=='E'),
                             "partition-offset supplementary descriptor is not Joliet");
                    offset_descriptors.emplace_back(lba,std::move(vd));
                }
                const auto terminator=extra.back()+1;
                const auto vd=read(std::uint64_t(terminator)*block,7);
                need(vd[0]==255 && vd[6]==1 &&
                     std::memcmp(vd.data()+1,"CD001",5)==0,
                     "partition-offset descriptor sequence lacks its own terminator");
                // Do not accept a hidden boot/partition/third descriptor
                // sequence between or after the two proved namespaces.
                for(std::uint64_t lba=std::uint64_t(terminator_lba)+1;
                    lba<std::min<std::uint64_t>(sectors,64u);++lba) {
                    const auto candidate=read(lba*block,7);
                    if(candidate[6]!=1 ||
                       std::memcmp(candidate.data()+1,"CD001",5)!=0)continue;
                    need(lba==32 || (joliet && lba==33) || lba==terminator,
                         "unexpected additional partition-offset ISO descriptor");
                }
                iso_auxiliary_regions.emplace_back(
                    16ull*block,std::uint64_t(terminator-15u)*block);
            }
        }
        // Detect UDF anchors relative to the logical volume as well as the
        // physical file end. ISO/UDF bridges may have zero padding after the
        // actual ECMA-167 anchor, and cannot use the plain ISO rebuild path.
        for(const auto volume_blocks:
            {primary_volume_blocks,supplementary_volume_blocks}) {
            if(!volume_blocks || volume_blocks>=sectors)continue;
            if(volume_blocks>257)
                udf_bridge=add_udf_anchor(volume_blocks-257) || udf_bridge;
            if(volume_blocks>256)
                udf_bridge=add_udf_anchor(volume_blocks-256) || udf_bridge;
            udf_bridge=add_udf_anchor(volume_blocks-1) || udf_bridge;
        }
        need(allow_udf_bridge || !udf_bridge,
             "ISO/UDF Bridge directory edits require a synchronized UDF writer");
        need(!offset_partition_blocks || !udf_bridge,
             "partition-offset ISO/UDF bridge is not writable");
        // Inspect UDF anchors before classifying a hybrid MBR image.
        // Hybrid ISO without UDF is parsed only for the strictly
        // same-size, no-metadata writer in edit_iso(). No ISO rebuild
        // or partition-table update is permitted for these images.
        // A non-UDF ISO can have an all-zero sector-aligned trailer. Preserve
        // it during staging, then update the descriptor's volume size when
        // appending changed files/metadata. Never accept hidden nonzero
        // partitions, boot payloads or other data after the declared volume.
        // A detected ISO/UDF bridge takes the separate equal-size-only path,
        // which validates both filesystem namespaces and never moves extents.
        // A validated GPT backup header and entry array may be outside
        // the ISO volume. The hybrid writer never changes that trailer.
        if(!udf_bridge && !gpt_hybrid && declared_volume_blocks<sectors) {
            const auto trailer_bytes=(sectors-declared_volume_blocks)*block;
            constexpr std::uint64_t max_padding=256ull*1024*1024;
            need(trailer_bytes<=max_padding,
                 "ISO trailer exceeds safe zero-padding inspection limit (256 MiB)");
            file.clear();
            file.seekg(static_cast<std::streamoff>(
                std::uint64_t(declared_volume_blocks)*block));
            std::array<char,64*1024> chunk{};
            auto remaining=trailer_bytes;
            while(remaining) {
                const auto n=static_cast<std::streamsize>(
                    std::min<std::uint64_t>(remaining,chunk.size()));
                file.read(chunk.data(),n);
                need(bool(file),"cannot validate ISO trailer");
                need(std::all_of(chunk.begin(),chunk.begin()+n,
                    [](char c){return c==0;}),
                    "nonzero data beyond ISO volume (possible boot/partition metadata)");
                remaining-=static_cast<std::uint64_t>(n);
            }
        }
        if(udf_bridge) {
            // A path table is a separate extent, not a directory record.
            // Its original bytes must survive all UDF-only edits.
            for(const auto& [lba,vd]:descriptors) {
                (void)lba;
                const auto table_bytes=le(vd,132);
                if(!table_bytes)continue;
                for(const std::size_t at:{140u,144u,148u,152u}) {
                    const auto table_lba=(at<148u)?le(vd,at):
                        ((std::uint32_t(vd[at])<<24)|
                         (std::uint32_t(vd[at+1])<<16)|
                         (std::uint32_t(vd[at+2])<<8)|vd[at+3]);
                    if(!table_lba)continue;
                    const auto offset=std::uint64_t(table_lba)*block;
                    need(offset<=size && table_bytes<=size-offset,
                         "ISO/UDF path table exceeds image bounds");
                    iso_auxiliary_regions.emplace_back(offset,table_bytes);
                }
            }
        }
        std::set<std::uint32_t> seen;root=parse(Bytes(primary.begin()+156,primary.begin()+190),false,nullptr,0,seen);
        root->name="";root->logical="";
        if(joliet) {
            seen.clear();
            auto other=parse(Bytes(supplementary.begin()+156,
                                   supplementary.begin()+190),true,nullptr,0,seen);
            if(primary_volume_blocks!=supplementary_volume_blocks &&
               !(hybrid_system_area && iso_system_use && !hybrid_rr_strict)) {
                // A mismatched descriptor is safe to rebuild only when
                // EACH independent namespace fits inside its OWN declared
                // volume. Reject truncated trees and path tables rather than
                // trusting the larger descriptor or physical ISO length.
                const auto validate_view=[&](const Node& view,const Bytes& vd,
                                             std::uint32_t blocks) {
                    const auto limit=std::uint64_t(blocks)*block;
                    std::vector<const Node*> nodes{&view};
                    for(std::size_t i=0;i<nodes.size();++i) {
                        const auto* node=nodes[i];
                        each_extent(*node,[&](std::uint64_t at,std::uint64_t length) {
                            need(at<=limit && length<=limit-at,
                                 "ISO/Joliet view extent exceeds its own declared volume");
                        });
                        for(const auto& child:node->children)
                            nodes.push_back(child.get());
                        need(nodes.size()<=200000,"ISO/Joliet view entry limit exceeded");
                    }
                    const auto be32=[&](std::size_t at) {
                        return (std::uint32_t(vd[at])<<24) |
                               (std::uint32_t(vd[at+1])<<16) |
                               (std::uint32_t(vd[at+2])<<8) |
                                std::uint32_t(vd[at+3]);
                    };
                    need(be32(84)==blocks,
                         "ISO/Joliet volume size byte orders disagree");
                    const auto table_bytes=le(vd,132);
                    if(table_bytes) {
                        for(const std::size_t at:{140u,144u,148u,152u}) {
                            const auto lba=(at==140u||at==144u)?
                                le(vd,at):be32(at);
                            if(!lba)continue;
                            const auto offset=std::uint64_t(lba)*block;
                            need(offset<=limit && table_bytes<=limit-offset,
                                 "ISO/Joliet path table exceeds its own declared volume");
                        }
                    }
                };
                validate_view(*root,primary,primary_volume_blocks);
                validate_view(*other,supplementary,supplementary_volume_blocks);
            }
            // A few RRIP/isohybrid masters intentionally advertise a
            // different Joliet Volume Space Size while their data extents
            // remain physically bounded. On the STRICT unchanged-length
            // patcher, that inconsistency is preserved verbatim rather
            // than normalized or used to authorize new allocation.
            std::vector<const Node*> supplementary_nodes{other.get()};
            for(std::size_t i=0;i<supplementary_nodes.size();++i) {
                const auto* node=supplementary_nodes[i];
                each_extent(*node,[&](std::uint64_t at,std::uint64_t length) {
                    if(length) {
                        joliet_regions.emplace_back(at,length);
                        if(node->directory)joliet_directory_regions.emplace_back(at,length);
                    }
                });
                for(const auto& child:node->children)
                    supplementary_nodes.push_back(child.get());
                need(supplementary_nodes.size()<=200000,
                     "Joliet boot-protection extent limit exceeded");
            }
            // The byte-only path preserves independent namespaces.
            // Strict RRIP remastering requires a provable pairing.
            if(!(hybrid_system_area && iso_system_use && !hybrid_rr_strict))
                pair(*root,*other);
            if(udf_bridge && iso_system_use)
                rr_bridge_joliet_root=std::move(other);
        }
        if(offset_partition_blocks)
            validate_partition_offset(primary,supplementary);
        if(hybrid_rr_strict)
            need(hybrid_system_area && !udf_bridge && rr_rebuild,
                 "hybrid remaster requires recognized Rock Ridge RRIP metadata");
        // Permit hybrid RRIP Level-3 only for the explicitly authorized
        // Sparable UDF writer (and its independent staged readback).
        // Do not admit other hybrid SUSP profiles into a legacy writer.
        if(hybrid_system_area && has_multi_extent && iso_system_use) {
            need(allow_hybrid_rr_level3 && allow_udf_bridge && udf_bridge &&
                 !strict_hybrid_rr && rr_bridge_preservable && susp_skip &&
                 *susp_skip==0 && Disc(p).udf_has_sparable_partition(),
                 "multi-extent hybrid SUSP metadata requires a validated Sparable bridge");
        }
        // Some genuine bootable ISO/UDF bridges set El Torito's 512-byte
        // sector count to zero or to just one boot sector. When the ISO9660
        // namespace independently describes the full boot image extent,
        // protect the WHOLE referenced file, not merely the catalog count.
        // Unknown boot images absent from ISO remain strictly read-only.
        std::set<std::uint32_t> resolved_boot_images;
        std::vector<const Node*> boot_nodes{root.get()};
        std::vector<const Node*> all_boot_nodes;
        while(!boot_nodes.empty()) {
            const Node* node=boot_nodes.back();
            boot_nodes.pop_back();
            all_boot_nodes.push_back(node);
            for(const auto& child:node->children)
                boot_nodes.push_back(child.get());
            if(node->directory || !node->size)continue;
            if(node->sections.size()>1) {
                // El Torito consumes physical sectors, not logical
                // multi-extent streams. Refuse ambiguous boot aliases.
                each_extent(*node,[&](std::uint64_t at,std::uint64_t length) {
                    for(const auto lba:boot_lbas)
                        need(!intersect(at,length,std::uint64_t(lba)*block,block),
                             "multi-extent file contains an El Torito reference");
                    for(const auto& [offset,bytes]:boot_regions)
                        need(!intersect(at,length,offset,bytes),
                             "multi-extent file overlaps El Torito data");
                });
                continue;
            }
            const auto start=std::uint64_t(node->lba)*block;
            const auto end=start+node->size;
            for(const auto lba:boot_lbas) {
                const auto reference=std::uint64_t(lba)*block;
                if(reference>=start && reference<end) {
                    boot_regions.emplace_back(start,node->size);
                    unbounded_boot_lbas.erase(lba);
                    for(const auto& entry:boot_entries) {
                        if(entry.lba!=lba)continue;
                        need(resolved_boot_images.insert(lba).second,
                             "El Torito boot image maps to multiple ISO extents");
                        // No-emulation catalogs created by standard ISO
                        // mastering tools can advertise loader sector counts
                        // that are not the size of their ISO-visible boot file.
                        // They remain byte-protected, as before this change.
                        if(!entry.media)continue; // no-emulation has no disk geometry
                        // For floppy/HDD emulation, verify loader bytes fit
                        // the independently validated disk image extent.
                        need(std::uint64_t(entry.initial_512_sectors)*512<=end-reference,
                             "emulated El Torito initial load exceeds disk image file");
                        need(reference==start,
                             "emulated El Torito image must start at ISO file extent");
                        if(entry.media<=3) {
                            constexpr std::uint32_t floppy_sizes[]={
                                0u,1200u*1024u,1440u*1024u,2880u*1024u};
                            need(node->size==floppy_sizes[entry.media],
                                 "emulated El Torito floppy image size disagrees with media");
                        } else {
                            need(node->size>=1024u && node->size%512u==0,
                                 "emulated El Torito hard disk image is not sector aligned");
                            // A hard-disk-emulated image must be an independently
                            // bounded ISO file with a self-contained MBR.
                            // Reject partitions pointing outside that file;
                            // never infer disk length from SectorCount.
                            const auto mbr=read(start,512);
                            need(mbr[510]==0x55 && mbr[511]==0xaa,
                                 "emulated El Torito hard disk MBR signature missing");
                            const std::uint64_t sectors=node->size/512u;
                            bool has_partition=false;
                            for(unsigned i=0;i<4;++i) {
                                const auto at=446u+i*16u;
                                const auto status=mbr[at],type=mbr[at+4u];
                                const auto first=le(mbr,at+8u);
                                const auto length=le(mbr,at+12u);
                                need(status==0 || status==0x80,
                                     "emulated El Torito hard disk partition flag invalid");
                                if(type) {
                                    need(type!=0xee && first && length &&
                                         first<sectors && length<=sectors-first,
                                         "emulated El Torito hard disk partition outside image");
                                    has_partition=true;
                                } else need(!first && !length,
                                            "emulated El Torito hard disk empty partition invalid");
                            }
                            need(has_partition,
                                 "emulated El Torito hard disk has no bounded MBR partition");
                        }
                    }
                }
            }
        }
        // Floppy emulation has an exact size defined by El Torito media
        // type (1.2/1.44/2.88 MiB). Even when the floppy is not a named
        // ISO9660 file, its FULL extent can be independently bounded and
        // byte-protected. HDD emulation has no such geometry: keep a hidden
        // HDD strictly read-only rather than guessing its last sector.
        std::set<std::uint32_t> resolved_hidden_floppies;
        for(const auto& entry:boot_entries) {
            if(!entry.media || resolved_boot_images.contains(entry.lba))continue;
            need(entry.media<=3,
                 "emulated El Torito hard disk is not an ISO-visible file");
            constexpr std::uint32_t floppy_sizes[]={
                0u,1200u*1024u,1440u*1024u,2880u*1024u};
            const auto bytes=std::uint64_t(floppy_sizes[entry.media]);
            // Validate EVERY catalog entry, including duplicate references
            // to the same floppy LBA with a different initial load count.
            need(std::uint64_t(entry.initial_512_sectors)*512<=bytes,
                 "hidden El Torito floppy load exceeds media geometry");
            if(!resolved_hidden_floppies.insert(entry.lba).second)continue;
            const auto start=std::uint64_t(entry.lba)*block;
            const auto volume=std::uint64_t(declared_volume_blocks)*block;
            need(start<=size && bytes<=size-start &&
                 start<=volume && bytes<=volume-start,
                 "hidden El Torito floppy extent exceeds ISO volume");
            for(const auto* node:all_boot_nodes) {
                each_extent(*node,[&](std::uint64_t at,std::uint64_t length) {
                    need(!intersect(start,bytes,at,length),
                         "hidden El Torito floppy overlaps an ISO file or directory");
                });
            }
            for(const auto& [offset,length]:joliet_regions)
                need(!intersect(start,bytes,offset,length),
                     "hidden El Torito floppy overlaps Joliet file or directory");
            need(terminator_lba>=16 &&
                 !intersect(start,bytes,16ull*block,
                            std::uint64_t(terminator_lba-15u)*block),
                 "hidden El Torito floppy overlaps ISO descriptor sequence");
            for(const auto other_lba:boot_lbas)
                if(other_lba!=entry.lba)
                    need(!intersect(start,bytes,
                                    std::uint64_t(other_lba)*block,block),
                         "hidden El Torito floppy overlaps another boot resource");
            for(const auto lba:boot_descriptor_lbas)
                need(!intersect(start,bytes,std::uint64_t(lba)*block,block),
                     "hidden El Torito floppy overlaps boot descriptor");
            for(const auto& [offset,length]:boot_regions)
                if(offset!=start)
                    need(!intersect(start,bytes,offset,length),
                         "hidden El Torito floppy overlaps protected boot data");
            for(const auto& [offset,length]:udf_metadata_regions)
                need(!intersect(start,bytes,offset,length),
                     "hidden El Torito floppy overlaps UDF metadata");
            for(const auto& [lba,vd]:descriptors) {
                need(!intersect(start,bytes,std::uint64_t(lba)*block,block),
                     "hidden El Torito floppy overlaps volume descriptor");
                const auto table_bytes=le(vd,132);
                if(!table_bytes)continue;
                const auto be32=[&](std::size_t at) {
                    return (std::uint32_t(vd[at])<<24) |
                           (std::uint32_t(vd[at+1])<<16) |
                           (std::uint32_t(vd[at+2])<<8) |
                            std::uint32_t(vd[at+3]);
                };
                for(const std::size_t at:{140u,144u,148u,152u}) {
                    const auto table_lba=(at==140u||at==144u)?
                        le(vd,at):be32(at);
                    if(!table_lba)continue;
                    const auto offset=std::uint64_t(table_lba)*block;
                    need(offset<=size && table_bytes<=size-offset,
                         "hidden El Torito floppy has invalid ISO path table");
                    need(!intersect(start,bytes,offset,table_bytes),
                         "hidden El Torito floppy overlaps ISO path table");
                }
            }
            boot_regions.emplace_back(start,bytes);
            unbounded_boot_lbas.erase(entry.lba);
        }
        if(offset_partition_blocks) {
            // A hidden boot image must be bounded by a separate EFI
            // partition, not merely a possibly short BIOS load count.
            for(const auto& entry:boot_entries) {
                if(resolved_boot_images.contains(entry.lba) ||
                   resolved_hidden_floppies.contains(entry.lba))continue;
                const auto at=std::uint64_t(entry.lba)*block;
                unsigned matches=0;
                for(unsigned i=0;i<4;++i) {
                    const auto p=446u+i*16u;
                    if(system[p+4]!=0xef || std::uint64_t(le(system,p+8))*512u!=at)
                        continue;
                    const auto bytes=std::uint64_t(le(system,p+12))*512u;
                    if(!entry.media && entry.initial_512_sectors &&
                       std::uint64_t(entry.initial_512_sectors)*512u<=bytes)
                        ++matches;
                }
                need(matches==1,
                     "partition-offset ISO has an unbounded hidden boot image");
            }
        }
        boot_regions_bounded=unbounded_boot_lbas.empty();
    }
    Bytes read(std::uint64_t at,std::size_t count){need(at<=size&&count<=size-at,"ISO extent outside image");Bytes b(count);file.clear();file.seekg(static_cast<std::streamoff>(at));file.read(reinterpret_cast<char*>(b.data()),static_cast<std::streamsize>(count));need(bool(file),"ISO read failed");return b;}

    // Independently traverse each ECMA-119 tree using its OWN LBA base.
    // Protect directory blocks, both path tables and every SUSP CE extent.
    // Compare corresponding raw filename paths and physical file mappings.
    // Explicit bytewise ordering avoids GCC 13's unbounded memcmp
    // optimization in std::vector<unsigned char>::operator<=>. ISO
    // identifiers are bounded but retain their exact binary spelling.
    struct OffsetIdentifierLess {
        bool operator()(const Bytes& a,const Bytes& b) const noexcept {
            const auto common=std::min(a.size(),b.size());
            for(std::size_t i=0;i<common;++i) {
                if(a[i]!=b[i])return a[i]<b[i];
            }
            return a.size()<b.size();
        }
    };
    using OffsetPath=std::vector<Bytes>;
    struct OffsetPathLess {
        bool operator()(const OffsetPath& a,const OffsetPath& b) const noexcept {
            const auto common=std::min(a.size(),b.size());
            const OffsetIdentifierLess less;
            for(std::size_t i=0;i<common;++i) {
                if(less(a[i],b[i]))return true;
                if(less(b[i],a[i]))return false;
            }
            return a.size()<b.size();
        }
    };
    using OffsetFileMap=std::map<OffsetPath,std::pair<std::uint64_t,std::uint64_t>,
                                 OffsetPathLess>;
    OffsetFileMap prove_offset_view(const Bytes& vd,std::uint32_t base,bool j) {
        const auto be=[](const Bytes& b,std::size_t at,unsigned n=4) {
            need(at+n<=b.size(),"truncated partition-offset big-endian field");
            std::uint32_t value=0;
            for(unsigned i=0;i<n;++i)value=(value<<8)|b[at+i];
            return value;
        };
        const auto mirror=[&](const Bytes& b,std::size_t at,unsigned n=4) {
            const auto value=le(b,at,n);
            need(value==be(b,at+n,n),"partition-offset both-endian fields disagree");
            return value;
        };
        const auto blocks=mirror(vd,80);
        const auto start=std::uint64_t(base)*block;
        need(blocks>=18 && mirror(vd,128,2)==block &&
             mirror(vd,120,2)==1 && mirror(vd,124,2)==1 &&
             start<=size && std::uint64_t(blocks)*block<=size-start,
             "partition-offset volume geometry is invalid");
        const auto limit=start+std::uint64_t(blocks)*block;
        need(!base || limit<=offset_partition_end,
             "partition-relative ISO volume exceeds its MBR partition");
        const auto extent=[&](std::uint32_t lba,std::uint64_t bytes) {
            const auto at=start+std::uint64_t(lba)*block;
            need(at<=limit && bytes<=limit-at,
                 "partition-offset extent exceeds its own volume");
            need(!bytes || at>=start+16ull*block,
                 "partition-offset extent overlaps its reserved system area");
            return at;
        };
        auto protect=[&](std::uint64_t at,std::uint64_t bytes) {
            need(at>=start && at<=limit && bytes<=limit-at &&
                 iso_auxiliary_regions.size()<800000,
                 "partition-offset metadata extent or count exceeds bounds");
            if(bytes)iso_auxiliary_regions.emplace_back(at,bytes);
        };
        const auto check_record=[&](const Bytes& rec) {
            need(rec.size()>=34 && rec[0]==rec.size() && !rec[1] &&
                 !rec[26] && !rec[27] && mirror(rec,28,2)==1 &&
                 !(rec[25]&~3u),
                 "partition-offset directory record uses unsupported geometry or flags");
            const auto id=std::size_t(rec[32]);
            need(id && 33+id+(id%2==0?1u:0u)<=rec.size(),
                 "partition-offset directory identifier is truncated");
            (void)mirror(rec,2);(void)mirror(rec,10);
        };
        // The PVD root record is exactly 34 bytes. Validate the
        // identifier locally rather than constructing an iterator range
        // from an untrusted length (GCC 14 -Warray-bounds).
        const auto record_identifier=[](const Bytes& rec) {
            need(rec.size()>=34,"truncated partition-offset directory identifier");
            const auto n=std::size_t(rec[32]);
            need(n && n<=rec.size()-33,
                 "partition-offset directory identifier exceeds record");
            Bytes result;
            result.reserve(n);
            for(std::size_t i=0;i<n;++i)result.push_back(rec.at(33+i));
            return result;
        };
        // Reject geometry-bearing SUSP extensions we cannot interpret.
        // Follow CE relative to THIS view and protect special/hard-linked
        // files from payload replacement even when their extents match.
        std::optional<std::uint8_t> skip;
        const auto protect_system_use=[&](const Bytes& rec,bool root_dot) {
            const auto id=std::size_t(rec[32]);
            const auto pos=33+id+(id%2==0?1u:0u);
            const bool nonzero=std::any_of(rec.begin()+static_cast<std::ptrdiff_t>(pos),
                rec.end(),[](auto c){return c!=0;});
            if(root_dot && !j) {
                skip=rock_ridge_skip(rec);
                if(skip)need(*skip==0,"partition-offset SUSP skip is unsupported");
            }
            if(!nonzero)return true;
            need(!j && skip && *skip==0,
                 "partition-offset namespace has unrecognized System Use bytes");
            Bytes area(rec.begin()+static_cast<std::ptrdiff_t>(pos),rec.end());
            std::set<std::pair<std::uint64_t,std::uint64_t>> visited;
            std::uint64_t total=0;
            bool regular=true;
            for(unsigned hop=0;;++hop) {
                std::optional<std::pair<std::uint64_t,std::uint64_t>> next;
                for(std::size_t p=0;p<area.size();) {
                    if(!area[p]) {
                        need(std::all_of(area.begin()+static_cast<std::ptrdiff_t>(p),
                            area.end(),[](auto c){return c==0;}),
                            "nonzero bytes after partition-offset SUSP padding");
                        break;
                    }
                    need(area.size()-p>=4,"truncated partition-offset SUSP header");
                    const auto n=std::size_t(area[p+2]);
                    need(n>=4 && n<=area.size()-p && area[p+3]==1,
                         "invalid partition-offset SUSP entry");
                    const std::string_view sig(
                        reinterpret_cast<const char*>(area.data()+p),2);
                    need(sig=="SP" || sig=="ST" || sig=="CE" || sig=="ER" ||
                         sig=="ES" || sig=="PD" || sig=="RR" || sig=="PX" ||
                         sig=="NM" || sig=="TF" || sig=="SL" || sig=="PN",
                         "partition-offset SUSP extension needs a specialized writer");
                    if(sig=="ST"){need(n==4,"invalid SUSP terminator");break;}
                    if(sig=="CE") {
                        need(n==28 && !next,"invalid partition-offset SUSP continuation");
                        const auto lba=mirror(area,p+4);
                        const auto off=mirror(area,p+12);
                        const auto length=mirror(area,p+20);
                        need(off<block && length && length<=65536,
                             "partition-offset SUSP continuation exceeds budget");
                        next=std::make_pair(extent(lba,std::uint64_t(off)+length)+off,
                                            std::uint64_t(length));
                    }
                    if(sig=="SL" || sig=="PN")regular=false;
                    if(sig=="PX") {
                        need(n==36 || n==44,"invalid partition-offset PX record");
                        const auto kind=mirror(area,p+4)&0170000u;
                        const auto links=mirror(area,p+12);
                        if(kind!=0 && kind!=0100000u)regular=false;
                        if(links>1)regular=false;
                    }
                    p+=n;
                }
                if(!next)break;
                need(hop<8 && next->second<=65536-total &&
                     visited.insert(*next).second,
                     "cyclic or oversized partition-offset SUSP continuation");
                protect(next->first,next->second);
                total+=next->second;
                area=read(next->first,static_cast<std::size_t>(next->second));
            }
            return regular;
        };
        struct Directory {
            std::uint64_t parent{};
            Bytes id;
        };
        std::map<std::uint64_t,Directory> directories;
        OffsetFileMap files;
        EditProtectedRanges payloads;
        std::vector<OffsetRecord> file_records;
        std::uint64_t directory_bytes=0;
        std::size_t records=0;
        Bytes root_record(vd.begin()+156,vd.begin()+190);
        check_record(root_record);
        need(root_record[25]==2 && root_record[32]==1 && root_record[33]==0,
             "partition-offset root is not a directory");
        const auto root_at=extent(le(root_record,2),le(root_record,10));
        const auto root_size=std::uint64_t(le(root_record,10));
        const auto walk=[&](auto&& self,const Bytes& rec,const OffsetPath& path,
                            std::uint64_t parent_at,std::uint64_t parent_size,
                            unsigned depth)->void {
            check_record(rec);
            const auto bytes=std::uint64_t(le(rec,10));
            const auto at=extent(le(rec,2),bytes);
            need(depth<64 && bytes && bytes%block==0 &&
                 bytes<=64ull*1024*1024 &&
                 bytes<=256ull*1024*1024-directory_bytes,
                 "partition-offset directory bounds exceed budget");
            directory_bytes+=bytes;
            const auto id=record_identifier(rec);
            need(directories.emplace(at,Directory{parent_at,id}).second,
                 "partition-offset directory extent is cyclic or aliased");
            // Keep directories separate from other immutable metadata:
            // a shrink may change one verified length field in its unique
            // parent, but NEVER an overlapping path table or CE extent.
            need(offset_directory_regions.size()<800000,
                 "partition-offset directory count exceeds budget");
            offset_directory_regions.emplace_back(at,bytes);
            auto data=read(at,static_cast<std::size_t>(bytes));
            std::set<Bytes,OffsetIdentifierLess> names;
            unsigned dots=0;
            for(std::size_t pos=0;pos<data.size();) {
                const auto n=std::size_t(data[pos]);
                if(!n){pos=(pos/block+1)*block;continue;}
                need(n>=34 && n<=data.size()-pos && pos%block+n<=block &&
                     ++records<=200000,
                     "partition-offset directory record is invalid or over budget");
                Bytes child(data.begin()+static_cast<std::ptrdiff_t>(pos),
                            data.begin()+static_cast<std::ptrdiff_t>(pos+n));
                pos+=n;
                check_record(child);
                const auto len=std::uint64_t(le(child,10));
                const auto where=extent(le(child,2),len);
                const auto name=record_identifier(child);
                if(name.size()==1 && name[0]<=1) {
                    // Some libisofs Joliet masters encode the non-root
                    // parent record with this directory's own extent/size
                    // (joliet.c, write_one_dir_record, libisofs 1.5.x).
                    // This is NOT a second traversal edge. Accept only
                    // that exact self-reference in Joliet; preserve it
                    // unchanged and independently prove the actual
                    // parent using both literal path tables.
                    const bool expected=where==(dots==0?at:parent_at) &&
                        len==(dots==0?bytes:parent_size);
                    const bool joliet_self_parent=j && dots==1 &&
                        depth>0 && where==at && len==bytes;
                    if(!(dots<2 && name[0]==dots && child[25]==2 &&
                         (expected || joliet_self_parent)))
                        throw EditUnsupported(
                            "partition-offset dot/parent directory disagrees: base="+
                            std::to_string(base)+", Joliet="+std::to_string(j)+
                            ", directory="+std::to_string(at)+", record="+
                            std::to_string(dots)+", extent="+std::to_string(where)+
                            ", length="+std::to_string(len)+", expected extent="+
                            std::to_string(dots==0?at:parent_at)+
                            ", expected length="+std::to_string(dots==0?bytes:parent_size));
                    (void)protect_system_use(child,depth==0 && dots==0);
                    ++dots;
                    continue;
                }
                need(dots==2 && names.insert(name).second,
                     "partition-offset duplicate name or missing dot records");
                const bool regular=protect_system_use(child,false);
                auto child_path=path;
                child_path.push_back(name);
                if(child[25]&2u)self(self,child,child_path,at,bytes,depth+1);
                else {
                    need(files.emplace(std::move(child_path),
                         std::pair<std::uint64_t,std::uint64_t>{len?where:0,len}).second,
                         "partition-offset duplicate file path");
                    if(len) {
                        payloads.emplace_back(where,len);
                        file_records.push_back({where,len,at+pos-n+10,at,bytes});
                        if(!regular)protect(where,len);
                    }
                }
            }
            need(dots==2,"partition-offset directory lacks dot records");
        };
        walk(walk,root_record,{},root_at,root_size,0);
        // Validate every L/M path-table entry against the independently
        // traversed directory graph (including parent indices).
        const auto table_bytes=mirror(vd,132);
        need(table_bytes && table_bytes<=16u*1024*1024 &&
             le(vd,140) && be(vd,148),
             "partition-offset path table missing or oversized");
        for(const std::size_t field:{140u,144u,148u,152u}) {
            const bool big=field>=148;
            const auto lba=big?be(vd,field):le(vd,field);
            if(!lba)continue;
            const auto padded=(std::uint64_t(table_bytes)+block-1)/block*block;
            const auto at=extent(lba,padded);
            protect(at,padded);
            const auto table=read(at,table_bytes);
            std::set<std::uint64_t> found;
            std::vector<std::uint64_t> order;
            for(std::size_t p=0;p<table.size();) {
                need(table.size()-p>=8,"partition-offset path table truncated");
                const auto n=std::size_t(table[p]);
                const auto entry=8+n+(n%2);
                need(n && !table[p+1] && entry<=table.size()-p,
                     "partition-offset path table entry invalid");
                const auto physical=extent(big?be(table,p+2):le(table,p+2),0);
                const auto parent=big?be(table,p+6,2):le(table,p+6,2);
                const auto it=directories.find(physical);
                const Bytes name(table.begin()+static_cast<std::ptrdiff_t>(p+8),
                                 table.begin()+static_cast<std::ptrdiff_t>(p+8+n));
                need(it!=directories.end() && found.insert(physical).second &&
                     it->second.id==name && parent &&
                     (order.empty()?(parent==1 && physical==root_at):
                         (parent<=order.size() && order[parent-1]==it->second.parent)),
                     "partition-offset path table disagrees with directory tree");
                order.push_back(physical);
                p+=entry;
            }
            need(found.size()==directories.size(),
                 "partition-offset path table omits directory extents");
        }
        offset_payload_views.push_back(std::move(payloads));
        offset_file_records.push_back(std::move(file_records));
        return files;
    }
    void validate_partition_offset(const Bytes& primary,const Bytes& supplementary) {
        need(!gpt_hybrid && !udf_bridge && !hybrid_rr_strict &&
             offset_partition_blocks==16 && offset_descriptors.size()==(joliet?2u:1u),
             "partition-offset namespace profile is unsupported");
        const auto prove_pair=[&](const Bytes& first,const Bytes& second,bool j) {
            need(std::uint64_t(le(second,80))+offset_partition_blocks<=le(first,80),
                 "partition-offset volume extends beyond its absolute view");
            const auto absolute=prove_offset_view(first,0,j);
            const auto relative=prove_offset_view(second,offset_partition_blocks,j);
            need(absolute==relative,
                 "absolute and partition-relative ISO payload mappings disagree");
        };
        prove_pair(primary,offset_descriptors.front().second,false);
        if(joliet)prove_pair(supplementary,offset_descriptors[1].second,true);
        // Release exactly the proved ISO container. Other partitions
        // remain byte-protected, even if they overlap that container.
        const auto start=std::uint64_t(offset_partition_blocks)*block;
        const auto range=std::make_pair(start,offset_partition_end-start);
        const auto it=std::find(hybrid_protected_regions.begin(),
                                hybrid_protected_regions.end(),range);
        need(it!=hybrid_protected_regions.end(),
             "partition-offset MBR container disappeared");
        hybrid_protected_regions.erase(it);
    }
    void boot_catalog(std::uint32_t lba) {
        auto b=read(std::uint64_t(lba)*block,block);need(b[0]==1&&b[30]==0x55&&b[31]==0xaa,"invalid boot catalog");unsigned checksum=0;for(unsigned i=0;i<32;i+=2)checksum+=le(b,i,2);need((checksum&0xffff)==0,"invalid boot catalog checksum");boot_lbas.insert(lba);
        boot_regions.emplace_back(std::uint64_t(lba)*block,block);
        auto entry=[&](std::size_t at){
            need(b[at]==0||b[at]==0x88,"unsupported boot entry");
            if(b[at]!=0x88)return;
            const auto media=b[at+1];
            need(media<=4,"unsupported El Torito boot media type");
            const auto loc=le(b,at+8);
            need(loc && std::uint64_t(loc)*block<size,
                 "invalid boot image extent");
            // Reject contradictory claims about the same boot LBA.
            for(const auto& previous:boot_entries)
                need(previous.lba!=loc || previous.media==media,
                     "conflicting El Torito boot media for one extent");
            const auto count=le(b,at+6,2);
            boot_entries.push_back({loc,media,static_cast<std::uint16_t>(count)});
            boot_lbas.insert(loc);
            // A 512-byte initial load cannot bound the full emulated disk.
            // Require a separately validated ISO file extent for floppy/HDD.
            if(media || !count) {
                boot_regions_bounded=false;
                unbounded_boot_lbas.insert(loc);
            }
            if(!count)return;
            const auto bytes=(std::uint64_t(count)*512+block-1)/block*block;
            const auto start=std::uint64_t(loc)*block;
            need(bytes<=size-start,"El Torito boot image outside ISO bounds");
            boot_regions.emplace_back(start,bytes);
        };
        entry(32);std::size_t at=64;
        while(at<block&&b[at]){need(b[at]==0x90||b[at]==0x91,"unsupported boot catalog extension");bool last=b[at]==0x91;unsigned count=le(b,at+2,2);at+=32;need(count<=(block-at)/32,"large boot catalog unsupported");for(unsigned i=0;i<count;++i,at+=32)entry(at);if(last)break;}
    }
    // Follow only SUSP continuation records here. Unlike RR name decoding,
    // this also supports dot/parent entries and unknown SUSP extensions.
    // Every continuation byte is part of the immutable ISO namespace.
    void validate_gpt() {
        constexpr std::uint64_t sector=512;
        const auto count=size/sector;
        need(count>=68,"GPT image too small for primary and backup metadata");
        const auto final_lba=count-1;
        struct Header {
            Bytes bytes,entries;
            std::uint64_t first{},last{},table{},table_sectors{};
            std::uint32_t number{},entry_size{};
        };
        auto parse_header=[&](std::uint64_t lba,std::uint64_t alternate) {
            Header h;
            h.bytes=read(lba*sector,sector);
            need(std::memcmp(h.bytes.data(),"EFI PART",8)==0 &&
                 le(h.bytes,8)==0x00010000u && le(h.bytes,20)==0,
                 "invalid or unsupported GPT header");
            const auto header_size=le(h.bytes,12);
            need(header_size>=92 && header_size<=sector,
                 "GPT header size is out of bounds");
            auto crc_data=Bytes(h.bytes.begin(),h.bytes.begin()+header_size);
            const auto crc=le(crc_data,16);
            put(crc_data,16,0);
            need(gpt_crc32(crc_data)==crc,"GPT header CRC32 mismatch");
            need(le64(h.bytes,24)==lba && le64(h.bytes,32)==alternate,
                 "GPT header locations disagree");
            h.first=le64(h.bytes,40);
            h.last=le64(h.bytes,48);
            h.table=le64(h.bytes,72);
            h.number=le(h.bytes,80);
            h.entry_size=le(h.bytes,84);
            need(h.first>=2 && h.first<=h.last && h.last<final_lba &&
                 h.number>0 && h.number<=16384 &&
                 h.entry_size>=128 && h.entry_size<=4096 &&
                 h.entry_size%128u==0,
                 "unsupported GPT usable range or entry geometry");
            const auto bytes=std::uint64_t(h.number)*h.entry_size;
            need(bytes<=16ull*1024*1024,"GPT entry array exceeds safety budget");
            h.table_sectors=(bytes+sector-1)/sector;
            need(h.table>=2 && h.table<count &&
                 h.table_sectors<=count-h.table,
                 "GPT entry array is outside the image");
            if(lba==1)need(h.table+h.table_sectors<=h.first,
                           "primary GPT entry array overlaps usable sectors");
            else need(h.table>h.last && h.table+h.table_sectors<=lba,
                      "backup GPT entry array overlaps usable sectors or header");
            h.entries=read(h.table*sector,static_cast<std::size_t>(bytes));
            need(gpt_crc32(h.entries)==le(h.bytes,88),
                 "GPT partition entry array CRC32 mismatch");
            return h;
        };
        const auto primary=parse_header(1,final_lba);
        const auto backup=parse_header(final_lba,1);
        need(primary.first==backup.first && primary.last==backup.last &&
             primary.number==backup.number &&
             primary.entry_size==backup.entry_size &&
             std::equal(primary.bytes.begin()+56,primary.bytes.begin()+72,
                        backup.bytes.begin()+56) &&
             std::any_of(primary.bytes.begin()+56,primary.bytes.begin()+72,
                         [](auto c){return c!=0;}) &&
             primary.entries==backup.entries,
             "primary and backup GPT metadata disagree");
        gpt_first_usable=primary.first;
        gpt_last_usable=primary.last;
        hybrid_protected_regions.emplace_back(sector,sector);
        hybrid_protected_regions.emplace_back(final_lba*sector,sector);
        for(const auto* h:{&primary,&backup})
            hybrid_protected_regions.emplace_back(
                h->table*sector,h->table_sectors*sector);
        std::vector<std::pair<std::uint64_t,std::uint64_t>> partitions;
        // A GUID is exactly 128 bits. Use two fixed-width words as the
        // identity key instead of comparing variable-length byte vectors.
        // GCC 13/14 can misdiagnose the vector spaceship operator's
        // optimized memcmp bound as -Wstringop-overread under -Werror.
        std::set<std::pair<std::uint64_t,std::uint64_t>> unique_guids;
        for(std::uint32_t i=0;i<primary.number;++i) {
            const auto at=std::size_t(i)*primary.entry_size;
            const auto* type=primary.entries.data()+at;
            if(std::all_of(type,type+16,[](auto c){return c==0;}))continue;
            const auto guid=std::pair{le64(primary.entries,at+16),
                                      le64(primary.entries,at+24)};
            need((guid.first!=0 || guid.second!=0) &&
                 unique_guids.insert(guid).second,
                 "GPT partition has a zero or duplicate unique GUID");
            const auto first=le64(primary.entries,at+32);
            const auto last=le64(primary.entries,at+40);
            need(first>=primary.first && first<=last && last<=primary.last,
                 "GPT partition exceeds the usable sector range");
            partitions.emplace_back(first,last);
        }
        need(!partitions.empty(),"GPT hybrid contains no partitions");
        std::sort(partitions.begin(),partitions.end());
        for(std::size_t i=0;i<partitions.size();++i) {
            const auto [first,last]=partitions[i];
            need(i==0 || partitions[i-1].second<first,
                 "overlapping GPT partitions are not writable");
            // Never guess whether an ISO file is also live partition
            // payload. Protect ALL GPT partitions, including EFI and data.
            hybrid_protected_regions.emplace_back(
                first*sector,(last-first+1)*sector);
        }
    }
    void protect_susp(const Bytes& record,bool* uneditable=nullptr) {
        if((!udf_bridge && !rr_rebuild && !hybrid_system_area) || !susp_skip)return;
        const auto idlen=std::size_t(record[32]);
        const auto base=33+idlen+(idlen%2==0?1u:0u);
        need(base<=record.size(),"invalid ISO SUSP record");
        if(record.size()==base)return;
        need(*susp_skip<=record.size()-base,"invalid ISO SUSP skip");
        Bytes area(record.begin()+static_cast<std::ptrdiff_t>(base+*susp_skip),
                   record.end());
        std::set<std::pair<std::uint64_t,std::uint64_t>> visited;
        std::uint64_t total=0;
        for(unsigned hop=0;;++hop) {
            std::optional<std::pair<std::uint64_t,std::uint64_t>> next;
            for(std::size_t p=0;p+4<=area.size();) {
                if(!area[p])break;
                const auto n=std::size_t(area[p+2]);
                need(n>=4 && n<=area.size()-p && area[p+3]==1,
                     "invalid ISO SUSP extension");
                const std::string_view signature(
                    reinterpret_cast<const char*>(area.data()+p),2);
                if(udf_bridge) {
                    // A byte-preserving RRIP bridge cannot infer the
                    // physical coverage of unknown, relocated or special
                    // entries. Leave other bridge routes unchanged, but
                    // decline the new independent Sparable/RRIP profile.
                    if(!(signature=="SP" || signature=="ST" ||
                         signature=="CE" || signature=="ER" ||
                         signature=="ES" || signature=="PD" ||
                         signature=="RR" || signature=="PX" ||
                         signature=="NM" || signature=="TF"))
                        rr_bridge_preservable=false;
                    if(signature=="PX") {
                        if(n!=36 && n!=44)rr_bridge_preservable=false;
                        else {
                            const auto kind=le(area,p+4)&0170000u;
                            if(kind && kind!=0100000u && kind!=0040000u)
                                rr_bridge_preservable=false;
                            if(kind!=0040000u && le(area,p+12)>1)
                                rr_bridge_has_hardlinks=true;
                        }
                    }
                }
                if(rr_rebuild) {
                    // Relocation, compression, sparse-file and unknown
                    // extensions may contain geometry-dependent metadata.
                    // Preserve only records whose semantics are understood.
                    need(signature=="SP" || signature=="ST" ||
                         signature=="CE" || signature=="ER" ||
                         signature=="ES" || signature=="PD" ||
                         signature=="RR" || signature=="PX" ||
                         signature=="NM" || signature=="TF" ||
                         signature=="SL" || signature=="PN",
                         "Rock Ridge extension needs a specialized writer");
                    if(uneditable) {
                        if(signature=="SL" || signature=="PN")*uneditable=true;
                        if(signature=="PX") {
                            need(n==36 || n==44,"invalid Rock Ridge PX");
                            const auto mode=le(area,p+4);
                            const auto kind=mode&0170000u;
                            if((kind!=0 && kind!=0100000u && kind!=0040000u) ||
                               (kind!=0040000u && le(area,p+12)>1))
                                *uneditable=true;
                        }
                    }
                }
                if(signature=="ST")break;
                if(signature=="CE") {
                    need(n>=28 && !next,"invalid ISO SUSP continuation");
                    const auto mirrored=[&](std::size_t q) {
                        const auto value=le(area,q);
                        const auto big=(std::uint32_t(area[q+4])<<24)|
                            (std::uint32_t(area[q+5])<<16)|
                            (std::uint32_t(area[q+6])<<8)|area[q+7];
                        need(value==big,"ISO SUSP continuation byte orders differ");
                        return value;
                    };
                    const auto lba=mirrored(p+4),offset=mirrored(p+12),
                               bytes=mirrored(p+20);
                    need(offset<block && bytes>0 && bytes<=65536,
                         "invalid ISO SUSP continuation bounds");
                    next=std::pair<std::uint64_t,std::uint64_t>{
                        std::uint64_t(lba)*block+offset,bytes};
                }
                p+=n;
            }
            if(!next)break;
            need(hop<8 && next->second<=65536-total &&
                 visited.insert(*next).second,
                 "cyclic or oversized ISO SUSP continuation");
            need(iso_auxiliary_regions.size()<200000,
                 "ISO auxiliary metadata count exceeds safety limit");
            iso_auxiliary_regions.push_back(*next);
            total+=next->second;
            area=read(next->first,static_cast<std::size_t>(next->second));
        }
    }
    std::unique_ptr<Node> parse(const Bytes& r,bool j,Node* parent,unsigned depth,std::set<std::uint32_t>& seen) {
        need(r.size()>=34&&r[0]==r.size()&&r[1]==0&&r[26]==0&&r[27]==0&&le(r,28,2)==1,"unsupported ISO record");
        need((r[25]&~0x83u)==0 && !((r[25]&0x80u) && (r[25]&2u)),
             "associated or unsupported ISO record flags");
        // Multi-extent ISO resources may remain immutable inside a
        // partitioned UDF bridge. All physical sections are excluded
        // from allocation and verified before commit. The shared-file
        // writer still requires a single extent; SUSP hybrids have a
        // separate rejection after both namespace trees are parsed.
        if(r[25]&0x80u)has_multi_extent=true;
        auto n=std::make_unique<Node>();n->record=r;n->directory=(r[25]&2)!=0;n->lba=le(r,2);n->size=le(r,10);n->parent=parent;
        need(std::uint64_t(n->lba)*block+n->size<=size,"ISO resource out of bounds");
        if(!n->directory) {
            n->sections.push_back({n->lba,static_cast<std::uint32_t>(n->size)});
            if(r[25]&0x80u)
                need(n->size>0 && n->size%block==0,
                     "nonfinal ISO file section must be block-aligned");
        }
        const std::size_t idlen=r[32],base=33+idlen+(idlen%2==0?1:0);need(idlen&&base<=r.size(),"bad ISO identifier");
        const bool has_system_use=std::any_of(
            r.begin()+static_cast<std::ptrdiff_t>(base),r.end(),
            [](auto c){return c!=0;});
        iso_system_use|=has_system_use;
        if(udf_bridge && has_system_use && (j || !parent || !susp_skip))
            rr_bridge_preservable=false;
        if(!j && parent && has_system_use)
            protect_susp(r,rr_rebuild?&n->rr_uneditable:nullptr);
        need(udf_bridge || (hybrid_system_area && !hybrid_rr_strict) ||
             (!j && rr_rebuild) || !has_system_use,
             "unrecognized ISO System Use metadata requires a preserving writer");
        n->identifier.assign(r.begin()+33,r.begin()+33+static_cast<std::ptrdiff_t>(idlen));
        if(parent)n->name=n->logical=decode(n->identifier,j,n->directory);
        if(!j && rr_rebuild) {
            n->rr=true;
            n->rr_record=r;
            need(!(r[25]&0x80u),
                 "Rock Ridge multi-extent metadata needs a specialized writer");
            if(parent && has_system_use) {
                const auto rr=rock_ridge_entry(r,*susp_skip,
                    [&](std::uint64_t offset,std::size_t length) {
                        return read(offset,length);
                    });
                if(rr.alternate_name) {
                    need(rr.alternate_name->find_first_of("/\\\\")==std::string::npos,
                         "Rock Ridge identifier contains a path separator");
                    try {n->logical=edit_path(*rr.alternate_name);}
                    catch(const EditUnsupported& e) {
                        throw EditUnsupported(std::string("Rock Ridge on-disc identifier: ")+e.what());
                    }
                }
                need(n->logical.find('/')==std::string::npos,
                     "invalid Rock Ridge filename component");
                n->rr_uneditable|=rr.symlink;
                if(rr.posix_mode) {
                    const auto kind=*rr.posix_mode&0170000u;
                    need(kind==0 || kind!=0040000u || n->directory,
                         "Rock Ridge directory type disagrees with ISO record");
                    if(kind && kind!=0040000u && kind!=0100000u)
                        n->rr_uneditable=true;
                }
            }
        }
        need(++items<=200000&&depth<=64,"ISO edit tree limit exceeded");
        if(n->directory){need(seen.insert(n->lba).second&&n->size<=64*1024*1024,"cyclic or oversized ISO directory");auto data=read(std::uint64_t(n->lba)*block,static_cast<std::size_t>(n->size));std::set<std::string> names;
            Node* pending=nullptr;
            for(std::size_t at=0;at<data.size();){unsigned len=data[at];if(!len){at=(at/block+1)*block;continue;}need(len>=34&&len<=data.size()-at&&at%block+len<=block,"bad ISO directory record");Bytes child(data.begin()+static_cast<std::ptrdiff_t>(at),data.begin()+static_cast<std::ptrdiff_t>(at+len));at+=len;
                if(child[32]==1&&child[33]<=1){ // Validate dot records too (Rock Ridge SP/CE can live here).
                    need(!pending,"ISO multi-extent sequence interrupted by dot record");
                    auto tail=std::size_t(34);
                    const bool has_system_use=std::any_of(
                        child.begin()+static_cast<std::ptrdiff_t>(tail),
                        child.end(),[](auto c){return c!=0;});
                    iso_system_use|=has_system_use;
                    if(udf_bridge && j && has_system_use)
                        rr_bridge_preservable=false;
                    if(!j) {
                        if(!parent && child[33]==0) {
                            susp_skip=rock_ridge_skip(child);
                            if(!udf_bridge && (!hybrid_system_area || hybrid_rr_strict) &&
                               susp_skip) {
                                need(*susp_skip==0,
                                     "Rock Ridge with nonzero SUSP skip is not yet writable");
                                rr_rebuild=rock_ridge_entry(child,*susp_skip,
                                    [&](std::uint64_t offset,std::size_t length) {
                                        return read(offset,length);
                                    }).extension;
                                n->rr=rr_rebuild;
                            }
                        }
                        if(udf_bridge && has_system_use && !susp_skip)
                            rr_bridge_preservable=false;
                        if(has_system_use)protect_susp(child);
                        if(rr_rebuild) {
                            auto& dot=child[33]==0?n->rr_dot:n->rr_parent;
                            need(dot.empty(),"duplicate Rock Ridge dot record");
                            dot=child;
                        }
                    }
                    need(udf_bridge || (hybrid_system_area && !hybrid_rr_strict) ||
                         (!j && rr_rebuild) || !has_system_use,
                         "unrecognized ISO directory System Use metadata");
                    continue;}
                auto c=parse(child,j,n.get(),depth+1,seen);
                c->record_at=std::uint64_t(n->lba)*block+at-len;
                const bool more=(child[25]&0x80u)!=0;
                if(pending) {
                    need(!c->directory && pending->identifier==c->identifier &&
                         (pending->record[25]&0x7fu)==(child[25]&0x7fu) &&
                         c->size>0 && pending->sections.size()<65536u,
                         "invalid ISO multi-extent continuation");
                    need(c->size<=size-pending->size,
                         "ISO multi-extent size exceeds image");
                    pending->sections.push_back(c->sections.front());
                    pending->continuation_records.push_back(std::move(c->record));
                    pending->size+=c->size;
                    if(!more)pending=nullptr;
                } else {
                    need(names.insert(upper(c->logical)).second,"ambiguous ISO names");
                    if(more)pending=c.get();
                    n->children.push_back(std::move(c));
                }
            }
            need(!pending,"unterminated ISO multi-extent file");
            if(n->rr) {
                need(!n->rr_dot.empty() && !n->rr_parent.empty(),
                     "Rock Ridge directory lacks dot or parent record");
                for(const auto& child:n->children)
                    if(child->directory)++n->old_subdirs;
            }
        }return n;
    }
    void pair(Node& a,const Node& b) {
        a.joliet_identifier=b.identifier;
        a.joliet_record=b.record;
        a.joliet_continuation_records=b.continuation_records;
        a.joliet_record_at=b.record_at;
        if(!rr_rebuild)a.logical=b.logical;
        need(a.children.size()==b.children.size(),"ISO and Joliet trees differ");std::set<const Node*> used;
        // RRIP/UDF directories are independently allocated optical
        // streams. Their PX/NM and UTF-16 record sizes need not produce
        // the same sector count. Permit differing directory lengths
        // only for exact literal names in this bridge profile; the
        // unique sibling match and recursive tree checks still apply.
        const bool independent_rr_dirs=udf_bridge && iso_system_use;
        for(auto& x:a.children){std::vector<const Node*> found;
            for(const auto& y:b.children)if(!used.count(y.get())&&x->directory==y->directory&&
                    (x->directory?(rr_rebuild||x->size==y->size||
                     (independent_rr_dirs && !x->name.empty() && x->name==y->name)):
                     (x->size==y->size&&x->sections==y->sections)) &&
                    (!hybrid_rr_strict || !x->directory ||
                     upper(x->logical)==upper(y->logical) ||
                     upper(x->name)==upper(y->logical)))found.push_back(y.get());
            if(independent_rr_dirs && x->directory && found.size()>1) {
                std::vector<const Node*> exact;
                for(const auto* y:found)
                    if(x->name==y->name)exact.push_back(y);
                need(exact.size()<=1,"ambiguous literal RRIP/Joliet directory name");
                if(exact.size()==1)found=std::move(exact);
            }
            if(found.size()>1) {
                std::vector<const Node*> named;
                for(const auto* y:found)
                    if(upper(x->name)==upper(y->name) ||
                       (rr_rebuild && upper(x->logical)==upper(y->logical)))
                        named.push_back(y);
                // A generated ISO alias is never equal to the Unicode
                // name. Preserve candidates to attempt exact hash pairing.
                if(named.size()==1)found=std::move(named);
            }
            if(found.size()>1) {
                // Resolve a generated primary ISO alias against the long
                // Joliet name, without guessing based on directory order.
                std::vector<const Node*> aliased;
                for(const auto* y:found) {
                    for(unsigned salt=0;salt<128;++salt) {
                        if(upper(x->name)==iso_alias(y->logical,y->directory,salt)) {
                            aliased.push_back(y);break;
                        }
                    }
                }
                if(aliased.size()==1) found=std::move(aliased);
            }
            need(found.size()==1,"cannot safely match ISO and Joliet names");used.insert(found[0]);pair(*x,*found[0]);
        }
    }
};
// The directory record is stored in one 255-byte field: 33-byte header,
// identifier and an optional pad byte. Relaxed Joliet Long(110) uses up to
// 110 UTF-16 code units, including the ;1 version suffix for files.
Bytes identifier(const std::string& name,bool j,bool dir) {
    Bytes b;
    if(j) {
        auto wide=utf16(name);
        if(!dir) wide+=u";1";
        need(wide.size()<=110,"Joliet identifier exceeds 110 UTF-16 units");
        b.reserve(wide.size()*2);
        for(const char16_t c:wide) {
            b.push_back(static_cast<unsigned char>(c>>8));
            b.push_back(static_cast<unsigned char>(c));
        }
    } else {
        auto text=upper(name);
        // The semicolon is reserved for the generated ISO file-version
        // field. A literal semicolon in a Joliet name needs an ISO alias,
        // otherwise a directory like "folder;1" loses part of its name
        // when an ISO reader interprets it as a version suffix.
        for(const unsigned char c:text)
            need((c>='A'&&c<='Z')||(c>='0'&&c<='9')||
                 c=='_'||c=='.',
                 "primary ISO identifier contains nonportable characters");
        if(!dir)text+=";1";
        need(text.size()<=221,"ISO identifier exceeds directory-record limit");
        b.assign(text.begin(),text.end());
    }
    need(!b.empty() && (33+b.size()+(b.size()%2==0?1u:0))<=255,
         "ISO/Joliet directory record exceeds 255 bytes");
    return b;
}
// Deterministic collision-resistant aliases for Unicode names unrepresentable
// in primary ISO. No unstable parent-child array indexes, no truncation that
// can collapse two distinct filenames.
std::string iso_alias(const std::string& name,bool directory,unsigned salt) {
    std::uint64_t hash=14695981039346656037ull;
    for(const unsigned char c:name) {
        hash^=c;hash*=1099511628211ull;
    }
    hash^=directory?0x44u:0x46u;
    hash*=1099511628211ull;
    hash^=salt;hash*=1099511628211ull;
    static constexpr char digits[]="0123456789ABCDEF";
    std::string out="WCX_";
    for(unsigned i=0;i<16;++i)
        out+=digits[(hash>>(4*(15-i)))&15u];
    if(!directory) out+=".BIN";
    return out;
}
void protect_boot(const Node& n,const std::set<std::uint32_t>& boot) {
    // El Torito image/catalog locations can be contained inside an extent
    // whose first sector precedes the referenced LBA. Protect the entire
    // original file extent, not only a matching first-sector address.
    each_extent(n,[&](std::uint64_t at,std::uint64_t length) {
        const auto sectors=(length+block-1)/block;
        for(const auto lba:boot)
            need(!(lba>=at/block && std::uint64_t(lba)-at/block<sectors),
                 "editing an extent containing an El Torito boot image/catalog is not supported");
    });
    for(const auto& child:n.children) protect_boot(*child,boot);
}
// Existing SUSP bytes, including CE pointers, stay in the original
// prefix. Only inline directory PX link counts change with topology.
// A continuation containing an unknown PX location cannot be rewritten
// in place: refuse that topology change instead of corrupting metadata.
std::size_t rr_subdirs(const Node& n) {
    return static_cast<std::size_t>(std::count_if(n.children.begin(),n.children.end(),
        [](const auto& child){return child->directory;}));
}
Bytes rr_px(const Node& directory) {
    const auto& dot=directory.rr_dot;
    if(dot.size()>=34) {
        for(std::size_t at=34;at+4<=dot.size() && dot[at];) {
            const auto bytes=std::size_t(dot[at+2]);
            need(bytes>=4 && bytes<=dot.size()-at,"invalid Rock Ridge dot metadata");
            if(dot[at]=='P' && dot[at+1]=='X')
                return Bytes(dot.begin()+static_cast<std::ptrdiff_t>(at),
                             dot.begin()+static_cast<std::ptrdiff_t>(at+bytes));
            if(dot[at]=='S' && dot[at+1]=='T')break;
            at+=bytes;
        }
    }
    Bytes px(36,0);
    px[0]='P';px[1]='X';px[2]=36;px[3]=1;
    both(px,4,directory.directory?0040755u:0100644u);
    both(px,12,directory.directory?2u:1u);
    return px;
}
void rr_link_count(Bytes& r,const Node& directory,bool generated) {
    const auto count=rr_subdirs(directory);
    if(!generated && count==directory.old_subdirs)return;
    const auto id=std::size_t(r[32]);
    auto at=33+id+(id%2==0?1u:0u);
    bool px=false,ce=false;
    for(;at+4<=r.size() && r[at];) {
        const auto bytes=std::size_t(r[at+2]);
        need(bytes>=4 && bytes<=r.size()-at,"invalid Rock Ridge PX record");
        if(r[at]=='P' && r[at+1]=='X') {
            need(!px && (bytes==36 || bytes==44),"invalid Rock Ridge PX link count");
            both(r,at+12,static_cast<std::uint32_t>(2+count));
            px=true;
        }
        if(r[at]=='C' && r[at+1]=='E')ce=true;
        if(r[at]=='S' && r[at+1]=='T')break;
        at+=bytes;
    }
    need(px || !ce,"Rock Ridge directory link count in continuation requires relocation");
}
Bytes record(const Node& n,const Bytes& id,unsigned view,const Node* directory=nullptr,
             const FileSection* section=nullptr,bool more=false,
             const Bytes* preserved_rr=nullptr,bool rr_dot_record=false) {
    Bytes b(33+id.size()+(id.size()%2==0?1:0),0);need(b.size()<=255,"ISO record too long");
    std::copy_n(n.record.begin(),std::min<std::size_t>(33,n.record.size()),b.begin());b[0]=static_cast<unsigned char>(b.size());b[32]=static_cast<unsigned char>(id.size());
    const auto& loc=directory?*directory:n;
    need(loc.directory || section || loc.size<=0xffffffffu,
         "ISO file needs explicit multi-extent sections");
    both(b,2,loc.directory?loc.new_lba[view]:section?section->lba:loc.lba);
    both(b,10,loc.directory?loc.new_size[view]:section?section->length:static_cast<std::uint32_t>(loc.size));
    b[25]=static_cast<unsigned char>((n.record.empty()?0:n.record[25])&1u);
    if(loc.directory)b[25]|=2;
    if(more)b[25]|=0x80u;
    both(b,28,1,2);std::copy(id.begin(),id.end(),b.begin()+33);
    if(view==0 && preserved_rr) {
        const auto base=b.size();
        const bool generated=preserved_rr->empty();
        if(!generated) {
            need(preserved_rr->size()>=base &&
                 (*preserved_rr)[32]==id.size() &&
                 std::equal(id.begin(),id.end(),preserved_rr->begin()+33),
                 "Rock Ridge original identifier changed");
            b.insert(b.end(),preserved_rr->begin()+static_cast<std::ptrdiff_t>(base),
                     preserved_rr->end());
        } else {
            auto px=rr_px(loc);
            b.insert(b.end(),px.begin(),px.end());
            if(!rr_dot_record) {
                const auto& name=n.logical;
                (void)utf16(name); // validate UTF-8 before encoding RRIP NM
                need(name.size()<=250 && b.size()+5+name.size()<=255,
                     "Rock Ridge new filename requires a continuation area");
                b.push_back('N');b.push_back('M');
                b.push_back(static_cast<unsigned char>(5+name.size()));
                b.push_back(1);b.push_back(0);
                b.insert(b.end(),name.begin(),name.end());
            }
        }
        need(b.size()<=255,"Rock Ridge directory record exceeds 255 bytes");
        b[0]=static_cast<unsigned char>(b.size());
        if(loc.directory)rr_link_count(b,loc,generated);
    }
    return b;
}
Bytes directory_data(Node& n,unsigned view) {
    Bytes b;
    auto append=[&](const Bytes& r){if(b.size()%block+r.size()>block)b.resize((b.size()/block+1)*block);b.insert(b.end(),r.begin(),r.end());};
    append(record(n,Bytes{0},view,&n,nullptr,false,
                  n.rr?&n.rr_dot:nullptr,true));
    append(record(n,Bytes{1},view,n.parent?n.parent:&n,nullptr,false,
                  n.rr?&n.rr_parent:nullptr,true));
    std::vector<Node*> sorted;for(auto& x:n.children)sorted.push_back(x.get());std::sort(sorted.begin(), sorted.end(), [&](const Node* a, const Node* c) {
        // Avoid the GCC 13/14 -Wstringop-overread false positive in the
        // optimized libstdc++ vector three-way comparison (with -Werror).
        const Bytes& lhs = view ? a->joliet_identifier : a->identifier;
        const Bytes& rhs = view ? c->joliet_identifier : c->identifier;
        const auto count = std::min(lhs.size(), rhs.size());
        for (std::size_t i = 0; i < count; ++i) {
            if (lhs[i] != rhs[i]) return lhs[i] < rhs[i];
        }
        return lhs.size() < rhs.size();
    });
    for(auto* x:sorted) {
        const auto& id=view?x->joliet_identifier:x->identifier;
        const auto* rr=x->rr?&x->rr_record:nullptr;
        if(x->directory || x->sections.empty())
            append(record(*x,id,view,nullptr,nullptr,false,rr));
        else for(std::size_t part=0;part<x->sections.size();++part)
            append(record(*x,id,view,nullptr,&x->sections[part],
                          part+1<x->sections.size(),rr));
    }
    b.resize((b.size()+block-1)/block*block);return b;
}
void write(std::fstream& out,const Bytes& b){out.write(reinterpret_cast<const char*>(b.data()),static_cast<std::streamsize>(b.size()));if(!out)throw std::runtime_error("ISO output write failed");}
void copy_bytes(std::istream& in,std::fstream& out,std::uint64_t size,const EditProgress& progress) {
    // Keep tiny payload allocations tiny, but amortize stream and progress
    // overhead when staging multi-gigabyte images on non-cloning volumes.
    constexpr std::uint64_t max_buffer=4u*1024u*1024u;
    Bytes b(static_cast<std::size_t>(std::min(size,max_buffer)));
    while(size) {
        edit_tick(progress);
        const auto count=static_cast<std::streamsize>(
            std::min<std::uint64_t>(size,b.size()));
        in.read(reinterpret_cast<char*>(b.data()),count);
        need(in.gcount()==count && bool(in),"source shortened during ISO edit");
        out.write(reinterpret_cast<const char*>(b.data()),count);
        if(!out)throw std::runtime_error("ISO output write failed");
        size-=static_cast<std::uint64_t>(count);
    }
}

// Prepare a private transaction stage with the exact original image bytes.
// Clone support is optional; the established buffered copy is the fallback.
// All callers retain their original structural and protected-range checks.
std::fstream prepare_iso_stage(EditTransaction& tx,const std::filesystem::path& original,
                               std::istream& input,std::uint64_t size,
                               const EditProgress& progress) {
    edit_tick(progress);
    tx.assert_source_unchanged();
    const bool cloned=!image_stage_clone_disabled("ISO_WCX_ISO_FORCE_BUFFERED_STAGE") &&
                      try_clone_image_stage(original,tx.output,size);
    edit_tick(progress);
    auto mode=std::ios::in|std::ios::out|std::ios::binary;
    if(!cloned)mode|=std::ios::trunc;
    std::fstream out(tx.output,mode);
    need(bool(out),"cannot create staged ISO");
    if(!cloned) {
        input.clear();input.seekg(0);
        need(bool(input),"cannot rewind ISO source");
        copy_bytes(input,out,size,progress);
    }
    tx.assert_source_unchanged();
    // The legacy full copy leaves the write cursor at EOF. Preserve that
    // contract for both backends.
    out.seekp(static_cast<std::streamoff>(size));
    need(bool(out),"cannot seek end of staged ISO");
    return out;
}

struct BridgePatch {
    std::string path;
    std::filesystem::path source;
    std::uint64_t at{};
    std::uint64_t bytes{};
};

bool intersect(std::uint64_t a,std::uint64_t a_bytes,
               std::uint64_t b,std::uint64_t b_bytes) noexcept {
    // Callers validate that both bounded extents fit the image file.
    return a_bytes && b_bytes && a<b+b_bytes && b<a+a_bytes;
}

// A bounded hybrid rebuild may consume only verified, unreferenced zero
// padding following the declared ISO volume. It does not grow the disk,
// change any partition geometry, or relocate a GPT backup.
struct HybridTailPlan {
    std::uint64_t first{},limit{}; // ISO blocks, exclusive limit
    EditProtectedRanges descriptor_fields;
    // Snapshot all live source extents BEFORE applying ArchiveChange to
    // the tree. A new/replaced node has no final LBA during preflight.
    EditProtectedRanges original_extents;
};
HybridTailPlan plan_hybrid_tail(Image& image,const EditProgress& progress) {
    need(image.hybrid_system_area && !image.udf_bridge &&
         (!image.iso_system_use || (image.hybrid_rr_strict && image.rr_rebuild)) &&
         image.boot_regions_bounded,
         "hybrid directory rebuild requires verified ISO/Joliet or RRIP and bounded boot data");
    HybridTailPlan plan;
    plan.first=image.declared_volume_blocks;
    plan.limit=image.size/block;
    const auto mbr=image.read(0,512);
    unsigned containers=0;
    for(std::size_t i=0;i<4;++i) {
        const auto at=446u+i*16u;
        if(!mbr[at+4] || le(mbr,at+8)!=0)continue;
        // A conventional whole-ISO isohybrid partition is a container,
        // not an independent filesystem. Never infer this for arbitrary
        // start-zero partition types or overlapping container entries.
        need(mbr[at+4]==0x17 && ++containers==1,
             "unknown whole-disk MBR partition cannot host ISO rebuild");
        plan.limit=std::min(plan.limit,std::uint64_t(le(mbr,at+12))/4u);
    }
    need(image.gpt_hybrid || containers==1,
         "hybrid rebuild requires a recognized whole-ISO MBR or validated GPT");
    if(image.gpt_hybrid) {
        need(plan.first*4>=image.gpt_first_usable,
             "ISO tail precedes GPT usable range");
        plan.limit=std::min(plan.limit,(image.gpt_last_usable+1)/4u);
    }
    const auto volume=plan.first*block;
    auto within_volume=[&](std::uint64_t at,std::uint64_t bytes) {
        need(at<=volume && bytes<=volume-at,
             "existing ISO extent exceeds declared volume; padding is not proven free");
    };
    auto protect_field=[&](std::uint64_t at,std::uint64_t bytes) {
        within_volume(at,bytes);
        for(const auto& [start,length]:image.hybrid_protected_regions)
            need(!intersect(at,bytes,start,length),
                 "ISO descriptor update overlaps MBR/GPT partition data");
        for(const auto& [start,length]:image.boot_regions)
            need(!intersect(at,bytes,start,length),
                 "ISO descriptor update overlaps El Torito data");
        for(const auto& [start,length]:image.iso_auxiliary_regions)
            need(!intersect(at,bytes,start,length),
                 "ISO descriptor update overlaps auxiliary data");
        plan.descriptor_fields.emplace_back(at,bytes);
    };
    auto be32=[](const Bytes& b,std::size_t at) {
        return (std::uint32_t(b[at])<<24) |
               (std::uint32_t(b[at+1])<<16) |
               (std::uint32_t(b[at+2])<<8) | b[at+3];
    };
    // Collect old path tables before authorizing any descriptor field.
    for(const auto& [lba,vd]:image.descriptors) {
        (void)lba;
        need(le(vd,80)==be32(vd,84) && le(vd,132)==be32(vd,136),
             "hybrid ISO descriptor byte orders disagree");
        const auto bytes=le(vd,132);
        if(!bytes)continue;
        need(le(vd,140) && be32(vd,148),"hybrid ISO path table is missing");
        const auto padded=(std::uint64_t(bytes)+block-1)/block*block;
        for(const auto offset:{140u,144u,148u,152u}) {
            const auto table=offset<148u?le(vd,offset):be32(vd,offset);
            if(!table)continue;
            const auto at=std::uint64_t(table)*block;
            within_volume(at,padded);
            image.iso_auxiliary_regions.emplace_back(at,padded);
        }
    }
    for(const auto& [lba,vd]:image.descriptors) {
        (void)vd;
        protect_field(std::uint64_t(lba)*block+80,8);
        protect_field(std::uint64_t(lba)*block+132,58);
    }
    auto check_extent=[&](std::uint64_t at,std::uint64_t bytes) {
        within_volume(at,bytes);
        if(bytes)plan.original_extents.emplace_back(at,bytes);
        for(const auto& [field,length]:plan.descriptor_fields)
            need(!intersect(at,bytes,field,length),
                 "ISO descriptor field aliases an existing namespace extent");
    };
    std::vector<const Node*> nodes{image.root.get()};
    for(std::size_t i=0;i<nodes.size();++i) {
        each_extent(*nodes[i],check_extent);
        for(const auto& child:nodes[i]->children)nodes.push_back(child.get());
        need(nodes.size()<=200000,"hybrid ISO namespace exceeds validation limit");
    }
    for(const auto& [at,bytes]:image.joliet_regions)check_extent(at,bytes);
    for(const auto& [at,bytes]:image.boot_regions)check_extent(at,bytes);
    for(const auto& [at,bytes]:image.iso_auxiliary_regions)check_extent(at,bytes);
    for(const auto& [at,bytes]:image.hybrid_protected_regions) {
        if(!bytes || at+bytes<=volume)continue;
        // Stop BEFORE the first independent partition, GPT entry array,
        // or GPT header. Never overwrite part of a 2048-byte sector.
        need(at>=volume,"ISO tail begins inside protected partition metadata");
        plan.limit=std::min(plan.limit,at/block);
    }
    need(plan.first<=plan.limit,
         "hybrid ISO exceeds its validated container");
    constexpr std::uint64_t max_padding=256ull*1024*1024;
    need((plan.limit-plan.first)*block<=max_padding,
         "hybrid ISO padding exceeds 256 MiB inspection budget");
    for(auto at=volume;at<plan.limit*block;) {
        edit_tick(progress);
        const auto count=static_cast<std::size_t>(
            std::min<std::uint64_t>(256u*1024u,plan.limit*block-at));
        const auto bytes=image.read(at,count);
        need(std::all_of(bytes.begin(),bytes.end(),[](auto c){return c==0;}),
             "nonzero bytes in hybrid ISO tail; cannot prove free space");
        at+=count;
    }
    return plan;
}
// Grow a standard GPT disk only by appending new ISO data beyond the
// entire original image. Existing partitions are never resized or moved.
// The old backup GPT is removed after its exact replacement is prepared.
struct GptGrowthPlan {
    std::uint64_t old_backup{},new_table{},new_header{},physical_size{};
    std::uint64_t logical_blocks{},mbr_length_at{};
    std::uint64_t trailer_blocks{};
    Bytes mbr,primary,backup,entries;
};
void set_gpt_growth_size(GptGrowthPlan& plan,std::uint64_t logical_blocks) {
    need(logical_blocks<0xffffffffull &&
         plan.trailer_blocks<0xffffffffull-logical_blocks,
         "GPT growth exceeds optical address space");
    plan.logical_blocks=logical_blocks;
    plan.physical_size=(logical_blocks+plan.trailer_blocks)*block;
    const auto table_sectors=plan.entries.size()/512u;
    const auto final_lba=plan.physical_size/512-1;
    plan.new_header=final_lba*512;
    plan.new_table=(final_lba-table_sectors)*512;
    need(plan.new_table>=logical_blocks*block,
         "new GPT backup overlaps remastered volume");
    auto put64le=[](Bytes& b,std::size_t at,std::uint64_t v) {
        put(b,at,static_cast<std::uint32_t>(v));
        put(b,at+4,static_cast<std::uint32_t>(v>>32));
    };
    auto refresh=[](Bytes& header) {
        put(header,16,0);
        put(header,16,gpt_crc32(Bytes(header.begin(),header.begin()+92)));
    };
    put(plan.mbr,static_cast<std::size_t>(plan.mbr_length_at),
        static_cast<std::uint32_t>(std::min<std::uint64_t>(final_lba,0xffffffffull)));
    put64le(plan.primary,32,final_lba);
    put64le(plan.primary,48,plan.new_table/512-1);
    refresh(plan.primary);
    put64le(plan.backup,24,final_lba);
    put64le(plan.backup,48,plan.new_table/512-1);
    put64le(plan.backup,72,plan.new_table/512);
    refresh(plan.backup);
}
GptGrowthPlan plan_gpt_growth(Image& image,const HybridTailPlan& tail,
                             std::uint64_t required,bool udf_mastering=false) {
    need(image.gpt_hybrid && image.udf_bridge==udf_mastering &&
         (!image.iso_system_use || (image.hybrid_rr_strict && image.rr_rebuild)) &&
         image.boot_regions_bounded,
         "GPT growth requires a validated, bounded ISO/Joliet or RRIP hybrid");
    GptGrowthPlan plan;
    plan.mbr=image.read(0,512);
    unsigned protective=0;
    for(std::size_t i=0;i<4;++i) {
        const auto at=446u+i*16u;
        if(plan.mbr[at+4]==0xee) {
            need(++protective==1,"duplicate protective MBR entry");
            plan.mbr_length_at=at+12;
        } else need(std::all_of(plan.mbr.begin()+static_cast<std::ptrdiff_t>(at),
                                plan.mbr.begin()+static_cast<std::ptrdiff_t>(at+16),
                                [](auto c){return c==0;}),
                    "GPT growth cannot resize a hybrid MBR container");
    }
    need(protective==1,"GPT growth requires a protective-only MBR");
    plan.primary=image.read(512,512);
    plan.backup=image.read(image.size-512,512);
    need(le(plan.primary,12)==92 && le(plan.backup,12)==92,
         "GPT growth requires standard 92-byte headers");
    const auto entries_bytes=std::uint64_t(le(plan.primary,80))*le(plan.primary,84);
    const auto table_sectors=(entries_bytes+511)/512;
    const auto old_table=le64(plan.backup,72);
    const auto old_last=image.size/512-1;
    need(table_sectors && table_sectors<=32768 &&
         old_table<old_last && table_sectors==old_last-old_table &&
         image.gpt_last_usable==old_table-1 &&
         old_table*512>=std::uint64_t(image.declared_volume_blocks)*block,
         "GPT backup is not a standard, separate trailing array");
    plan.old_backup=old_table*512;
    plan.entries=image.read(plan.old_backup,static_cast<std::size_t>(table_sectors*512));
    // Only the MBR size and primary GPT header may change in the system
    // area. Ensure no named ISO resource or boot data aliases them.
    auto check=[&](std::uint64_t at,std::uint64_t bytes) {
        need(!intersect(at,bytes,plan.mbr_length_at,4) &&
             !intersect(at,bytes,512,512) &&
             !intersect(at,bytes,plan.old_backup,image.size-plan.old_backup),
             "GPT growth metadata aliases live ISO or boot data");
    };
    // Inspect the original namespace, not the mutated working tree.
    // Otherwise a new file appears to occupy LBA zero, while a deleted
    // original extent disappears from the check entirely.
    for(const auto& [at,bytes]:tail.original_extents)check(at,bytes);
    const auto original=image.size/block;
    plan.trailer_blocks=(table_sectors+1+3)/4;
    need(required && original<0xffffffffull &&
         required<0xffffffffull-original,
         "GPT growth exceeds ISO address space");
    set_gpt_growth_size(plan,original+required);
    return plan;
}
void write_gpt_growth(std::fstream& out,const GptGrowthPlan& plan,
                      std::uint64_t original_size,std::uint64_t next,
                      const EditProgress& progress) {
    need(next==plan.logical_blocks,"GPT growth allocation differs from preflight");
    auto write_at=[&](std::uint64_t at,const Bytes& bytes) {
        edit_tick(progress);
        out.clear();out.seekp(static_cast<std::streamoff>(at));
        need(bool(out),"cannot seek GPT growth metadata");
        write(out,bytes);
    };
    write_at(0,plan.mbr);
    write_at(512,plan.primary);
    // The old table/header are outside all original ISO and partition
    // extents. Do not leave an obsolete backup claiming the old disk end.
    write_at(plan.old_backup,Bytes(static_cast<std::size_t>(
                                  original_size-plan.old_backup),0));
    write_at(next*block,Bytes(static_cast<std::size_t>(plan.new_table-next*block),0));
    write_at(plan.new_table,plan.entries);
    write_at(plan.new_header,plan.backup);
}
// Grow a conventional isohybrid container without relocating independent
// EFI partitions. Only explicit, consistent CHS geometry is accepted.
struct MbrGrowthPlan {
    std::uint64_t logical_blocks{},physical_size{};
    std::uint64_t alignment_blocks{},geometry_sectors{};
    std::size_t end_chs_at{},length_at{};
    Bytes mbr;
};
MbrGrowthPlan plan_mbr_growth(Image& image,const HybridTailPlan& tail,
                             std::uint64_t required,bool udf_mastering=false) {
    need(!image.gpt_hybrid && image.udf_bridge==udf_mastering &&
         (!image.iso_system_use || (image.hybrid_rr_strict && image.rr_rebuild)) &&
         image.boot_regions_bounded,
         "unsupported MBR growth layout");
    MbrGrowthPlan plan;
    plan.mbr=image.read(0,512);
    const auto original_sectors=image.size/512u;
    std::optional<std::size_t> container;
    EditProtectedRanges esp;
    for(std::size_t i=0;i<4;++i) {
        const auto at=446u+i*16u;
        const auto type=plan.mbr[at+4];
        if(!type) {
            need(std::all_of(plan.mbr.begin()+at,plan.mbr.begin()+at+16,
                            [](auto c){return c==0;}),
                 "MBR growth requires empty unused entries");
            continue;
        }
        const auto start=std::uint64_t(le(plan.mbr,at+8));
        const auto count=std::uint64_t(le(plan.mbr,at+12));
        if(type==0x17 && !start) {
            need(!container && plan.mbr[at]==0x80 &&
                 count==original_sectors && plan.mbr[at+1]==0 &&
                 plan.mbr[at+2]==1 && plan.mbr[at+3]==0,
                 "MBR growth requires a complete active LBA-zero ISO container");
            container=at;
        } else {
            need(type==0xef && plan.mbr[at]==0 &&
                 start>=16ull*block/512u && count &&
                 start<original_sectors && count<=original_sectors-start,
                 "MBR growth cannot relocate unknown independent partitions");
            for(const auto& [first,length]:esp)
                need(!intersect(start,count,first,length),"overlapping MBR EFI partitions");
            esp.emplace_back(start,count);
        }
    }
    need(container.has_value(),"MBR growth lacks a validated ISO container");
    const auto at=*container;
    const auto heads=std::uint64_t(plan.mbr[at+5])+1;
    const auto sectors=std::uint64_t(plan.mbr[at+6]&0x3fu);
    const auto cylinder=std::uint64_t(plan.mbr[at+7]) |
                        (std::uint64_t(plan.mbr[at+6]&0xc0u)<<2u);
    need(heads>=2 && heads<=255 && sectors>=1 && sectors<=63,
         "MBR growth requires explicit end CHS geometry");
    const auto geometry=heads*sectors;
    need(original_sectors%geometry==0 && original_sectors/geometry>0 &&
         cylinder==std::min<std::uint64_t>(original_sectors/geometry-1,1023),
         "MBR container length and end CHS disagree");
    // Align both to a cylinder and to an optical sector.
    const auto alignment=geometry*(geometry%4==0?1u:geometry%2==0?2u:4u);
    plan.alignment_blocks=alignment/4;
    plan.geometry_sectors=geometry;
    const auto original=image.size/block;
    need(required && required<0xffffffffull-original,
         "MBR growth exceeds ISO addressing limit");
    plan.logical_blocks=original+required;
    const auto minimum=plan.logical_blocks*4u;
    const auto rounded=((minimum+alignment-1)/alignment)*alignment;
    need(rounded<=0xffffffffull,"MBR growth exceeds 32-bit partition length");
    plan.physical_size=rounded*512u;
    plan.end_chs_at=at+5;plan.length_at=at+12;
    for(const auto& [begin,length]:tail.original_extents)
        need(!intersect(begin,length,plan.end_chs_at,3) &&
             !intersect(begin,length,plan.length_at,4),
             "MBR growth fields alias live ISO data");
    const auto last=std::min<std::uint64_t>(rounded/geometry-1,1023);
    plan.mbr[at+6]=static_cast<unsigned char>(sectors|((last>>2)&0xc0u));
    plan.mbr[at+7]=static_cast<unsigned char>(last&0xffu);
    put(plan.mbr,plan.length_at,static_cast<std::uint32_t>(rounded));
    return plan;
}
void write_mbr_growth(std::fstream& out,const MbrGrowthPlan& plan,
                      std::uint64_t next,const EditProgress& progress) {
    need(next==plan.logical_blocks && next*block<=plan.physical_size,
         "MBR allocation differs from preflight");
    out.clear();out.seekp(static_cast<std::streamoff>(next*block));
    need(bool(out),"cannot seek MBR alignment padding");
    for(auto left=plan.physical_size-next*block;left;) {
        edit_tick(progress);
        const auto amount=static_cast<std::size_t>(
            std::min<std::uint64_t>(left,256u*1024u));
        write(out,Bytes(amount,0));left-=amount;
    }
    out.clear();out.seekp(0);need(bool(out),"cannot seek MBR header");
    write(out,plan.mbr);
}
void protect_hybrid_target(const Node& node,const Image& image) {
    each_extent(node,[&](std::uint64_t at,std::uint64_t bytes) {
        for(const auto& [start,length]:image.hybrid_protected_regions)
            need(!intersect(at,bytes,start,length),
                 "hybrid ISO target aliases a protected partition");
        for(const auto& [start,length]:image.boot_regions)
            need(!intersect(at,bytes,start,length),
                 "hybrid ISO target aliases an El Torito resource");
    });
    for(const auto& child:node.children)protect_hybrid_target(*child,image);
}

// The MBR uses unsigned 32-bit 512-byte LBAs. Round down to an
// optical block; no product-specific byte-growth quota is imposed.
constexpr std::uint64_t partition_offset_max_disk=(0xffffffffull/4u)*block;

// First automatic growth profile: an optical partition-offset image
// with a single MBR partition ending exactly at EOF. No executable MBR
// bootstrap, appended ESP, other partition, GPT, UDF or unequal volume
// ends are admitted. Existing extents never move. The MBR CHS encoding
// must match a supported geometry, or already use the LBA-only sentinel.
struct PartitionOffsetGrowth {
    std::map<std::uint64_t,Bytes> fields;
};
PartitionOffsetGrowth plan_partition_offset_growth(Image& image,std::uint64_t size) {
    need(image.offset_partition_blocks==16 && image.joliet &&
         !image.gpt_hybrid && !image.udf_bridge && image.boot_regions_bounded &&
         image.hybrid_protected_regions.empty() &&
         image.offset_partition_end==image.size &&
         size>image.size && size%block==0 &&
         size<=partition_offset_max_disk,
         "partition-offset expansion requires a single terminal ISO partition within MBR address space");
    auto mbr=image.read(0,512);
    need(std::all_of(mbr.begin(),mbr.begin()+440,[](auto b){return b==0;}),
         "partition-offset expansion refuses executable or unknown MBR bootstrap");
    std::optional<std::size_t> slot;
    for(std::size_t at=446;at<510;at+=16) {
        if(!mbr[at+4]) {
            need(std::all_of(mbr.begin()+static_cast<std::ptrdiff_t>(at),
                 mbr.begin()+static_cast<std::ptrdiff_t>(at+16),[](auto b){return b==0;}),
                 "partition-offset expansion requires empty unused MBR entries");
            continue;
        }
        need(!slot && (mbr[at+4]==0x17 || mbr[at+4]==0x83 || mbr[at+4]==0xcd) &&
             le(mbr,at+8)==64 && std::uint64_t(le(mbr,at+12))==image.size/512u-64,
             "partition-offset expansion cannot move or resize independent partitions");
        slot=at;
    }
    need(slot.has_value(),"partition-offset expansion lacks a unique MBR container");
    const auto at=*slot;
    const auto chs=[](std::uint64_t lba,unsigned heads,unsigned sectors) {
        const auto cylinder=lba/(heads*sectors);
        if(cylinder>1023)return Bytes{0xfe,0xff,0xff};
        const auto head=(lba/sectors)%heads;
        const auto sector=lba%sectors+1;
        return Bytes{static_cast<unsigned char>(head),
            static_cast<unsigned char>(sector|((cylinder>>2)&0xc0u)),
            static_cast<unsigned char>(cylinder&0xffu)};
    };
    const Bytes old_start(mbr.begin()+static_cast<std::ptrdiff_t>(at+1),
                          mbr.begin()+static_cast<std::ptrdiff_t>(at+4));
    const Bytes old_end(mbr.begin()+static_cast<std::ptrdiff_t>(at+5),
                        mbr.begin()+static_cast<std::ptrdiff_t>(at+8));
    Bytes updated_end;
    if(old_start==Bytes{0xfe,0xff,0xff} && old_end==old_start)
        updated_end=old_end;
    else {
        for(const auto& [heads,sectors]:
                std::array<std::pair<unsigned,unsigned>,3>{{{64,32},{255,63},{16,63}}}) {
            if(chs(64,heads,sectors)!=old_start ||
               chs(image.size/512u-1,heads,sectors)!=old_end)continue;
            const auto candidate=chs(size/512u-1,heads,sectors);
            need(updated_end.empty() || updated_end==candidate,
                 "partition-offset expansion has ambiguous MBR CHS geometry");
            updated_end=candidate;
        }
        need(!updated_end.empty(),"partition-offset expansion requires recognized MBR CHS geometry");
    }
    PartitionOffsetGrowth plan;
    const auto authorize=[&](std::uint64_t field,std::uint64_t length,bool descriptor) {
        for(const auto* ranges:{&image.offset_directory_regions,
                &image.boot_regions,&image.hybrid_protected_regions})
            for(const auto& [begin,len]:*ranges)
                need(!intersect(field,length,begin,len),
                     "partition-offset expansion field aliases protected data");
        for(const auto& payloads:image.offset_payload_views)
            for(const auto& [begin,len]:payloads)
                need(!intersect(field,length,begin,len),
                     "partition-offset expansion field aliases payload");
        unsigned owners=0;
        for(const auto& [begin,len]:image.iso_auxiliary_regions) {
            if(!intersect(field,length,begin,len))continue;
            need(descriptor && begin==16ull*block && len>=19ull*block,
                 "partition-offset expansion field aliases auxiliary data");
            ++owners;
        }
        need(owners==(descriptor?1u:0u),
             "partition-offset expansion field ownership differs");
    };
    authorize(at+5,3,false);authorize(at+12,4,false);
    plan.fields.emplace(at+5,std::move(updated_end));
    Bytes length(4);
    put(length,0,static_cast<std::uint32_t>(size/512u-64));
    plan.fields.emplace(at+12,std::move(length));
    const auto update_views=[&](const auto& descriptors,std::uint32_t base) {
        for(const auto& [lba,vd]:descriptors) {
            need((std::uint64_t(le(vd,80))+base)*block==image.size,
                 "partition-offset expansion requires equal physical volume ends");
            const auto field=std::uint64_t(lba)*block+80;
            authorize(field,8,true);
            Bytes value(8);
            both(value,0,static_cast<std::uint32_t>(size/block-base));
            need(plan.fields.emplace(field,std::move(value)).second,
                 "partition-offset expansion duplicate volume field");
        }
    };
    update_views(image.descriptors,0);
    update_views(image.offset_descriptors,image.offset_partition_blocks);
    return plan;
}
void merge_partition_offset_growth(Image& image,std::uint64_t size,
        std::map<std::uint64_t,Bytes>& fields) {
    if(size==image.size)return;
    auto plan=plan_partition_offset_growth(image,size);
    for(auto& [at,field]:plan.fields)
        need(fields.emplace(at,std::move(field)).second,
             "partition-offset expansion duplicates a planned write");
}
void update_partition_offset_volume_sizes(
        std::vector<std::pair<std::uint32_t,Bytes>>& descriptors,
        std::uint32_t base,std::uint64_t size) {
    for(auto& [lba,vd]:descriptors) {
        (void)lba;
        both(vd,80,static_cast<std::uint32_t>(size/block-base));
    }
}

// Insertion is deliberately separated from ordinary F5 planning: move
// the exact independently bounded ESP and all trailing padding in a
// private stage, then run the existing four-view editor on that stage.
// No arbitrary partition relocation, unknown MBR bootstrap or visible
// file extent in the moved suffix is admitted.
 struct PartitionOffsetEspSpaceRequired : EditUnsupported {
    std::uint64_t end;
    explicit PartitionOffsetEspSpaceRequired(std::uint64_t required_end):
        EditUnsupported("partition-offset appended ESP needs validated relocation"),end(required_end){}
};
struct PartitionOffsetEspPlan {
    std::uint64_t boundary{},shift{},esp_bytes{};
    std::map<std::uint64_t,Bytes> fields;
    std::vector<std::pair<std::uint32_t,Bytes>> descriptors,offset_descriptors;
    EditProtectedRanges boot_regions,partitions;
    std::vector<Image::BootEntry> boot_entries;
    std::set<std::uint32_t> boot_lbas;
};
PartitionOffsetEspPlan plan_partition_offset_esp_growth(Image& image,std::uint64_t shift) {
    const auto boundary=image.offset_partition_end;
    need(image.offset_partition_blocks==16 && image.joliet &&
         !image.gpt_hybrid && !image.udf_bridge && image.boot_regions_bounded &&
         image.hybrid_protected_regions.size()==1 &&
         boundary>=64ull*block && boundary<image.size && boundary%block==0 &&
         shift && shift%block==0 && image.size<=partition_offset_max_disk &&
         shift<=partition_offset_max_disk-image.size,
         "appended ESP expansion requires one bounded offset ISO and one EFI partition");
    const auto [esp_at,esp_bytes]=image.hybrid_protected_regions.front();
    need(esp_at==boundary && esp_bytes && esp_bytes%block==0 &&
         esp_bytes<=image.size-boundary,
         "appended ESP must immediately follow the ISO partition");
    const auto esp_end=boundary+esp_bytes;
    const auto system=image.read(0,16u*block);
    need(std::all_of(system.begin()+512,system.end(),[](auto b){return b==0;}),
         "appended ESP expansion refuses executable or unknown reserved ISO system area (bytes 512..32767)");
    const bool has_bootstrap=std::any_of(system.begin(),system.begin()+440,
                                         [](auto b){return b!=0;});
    // Only the independently tested exact GRUB2 MBR code is eligible.
    // Its separately validated absolute sector pointer is NOT hashed.
    need(!has_bootstrap || boot_profile::known_grub2_mbr(system),
         "appended ESP expansion refuses executable or unknown MBR bootstrap (bytes 0..439)");
    std::optional<std::size_t> iso,esp;
    for(std::size_t at=446;at<510;at+=16) {
        const auto type=system[at+4];
        if(!type) {
            need(std::all_of(system.begin()+static_cast<std::ptrdiff_t>(at),
                 system.begin()+static_cast<std::ptrdiff_t>(at+16),[](auto b){return b==0;}),
                 "appended ESP expansion has nonempty unused MBR entry");
            continue;
        }
        const auto start=std::uint64_t(le(system,at+8))*512u;
        const auto bytes=std::uint64_t(le(system,at+12))*512u;
        if(type==0xef) {
            need(!esp && !system[at] && start==boundary && bytes==esp_bytes,
                 "appended ESP MBR entry differs from validated partition");
            esp=at;
        } else {
            need(!iso && (type==0x17 || type==0x83 || type==0xcd) &&
                 start==16ull*block && bytes==boundary-start,
                 "appended ESP expansion has an independent or unknown MBR partition");
            iso=at;
        }
    }
    need(iso && esp,"appended ESP expansion requires exactly two MBR entries");
    // Match all four existing CHS values to one recognized geometry.
    // xorriso may clamp CHS at cylinder 1023 or use an LBA-only sentinel.
    // Refuse ambiguity if the possible encodings disagree after relocation.
    const auto chs=[](std::uint64_t lba,unsigned heads,unsigned sectors,unsigned overflow) {
        if(lba/(heads*sectors)>1023) {
            if(overflow==1)return Bytes{0xfe,0xff,0xff};
            if(overflow==2)return Bytes{0xff,0xff,0xff};
            lba=1024ull*heads*sectors-1;
        }
        const auto cylinder=lba/(heads*sectors);
        const auto head=(lba/sectors)%heads;
        const auto sector=lba%sectors+1;
        return Bytes{static_cast<unsigned char>(head),
                     static_cast<unsigned char>(sector|((cylinder>>2)&0xc0u)),
                     static_cast<unsigned char>(cylinder&0xffu)};
    };
    const std::array<std::size_t,4> chs_at{*iso+1,*iso+5,*esp+1,*esp+5};
    const std::array<std::uint64_t,4> old_lba{64,boundary/512u-1,boundary/512u,esp_end/512u-1};
    const std::array<std::uint64_t,4> new_lba{64,(boundary+shift)/512u-1,
                                          (boundary+shift)/512u,(esp_end+shift)/512u-1};
    std::array<Bytes,4> old_chs,updated_chs;
    for(std::size_t i=0;i<4;++i)
        old_chs[i]=Bytes(system.begin()+static_cast<std::ptrdiff_t>(chs_at[i]),
                         system.begin()+static_cast<std::ptrdiff_t>(chs_at[i]+3));
    bool matched=false;
    if(std::all_of(old_chs.begin(),old_chs.end(),[&](const auto& value){
        return value==old_chs[0] && (value==Bytes{0xfe,0xff,0xff} || value==Bytes{0xff,0xff,0xff});
    })) {updated_chs=old_chs;matched=true;}
    else for(const auto& [heads,sectors]:
             std::array<std::pair<unsigned,unsigned>,3>{{{64,32},{255,63},{16,63}}}) {
        for(unsigned overflow=0;overflow<3;++overflow) {
            bool match=true;
            std::array<Bytes,4> candidate;
            for(std::size_t i=0;i<4;++i) {
                if(chs(old_lba[i],heads,sectors,overflow)!=old_chs[i])match=false;
                candidate[i]=chs(new_lba[i],heads,sectors,overflow);
            }
            if(!match)continue;
            need(!matched || updated_chs==candidate,
                 "appended ESP expansion has ambiguous MBR CHS geometry");
            updated_chs=std::move(candidate);matched=true;
        }
    }
    need(matched,"appended ESP expansion requires recognized MBR CHS geometry");
    const auto prefix_extent=[&](std::uint64_t at,std::uint64_t bytes) {
        need(!bytes || (at<=boundary && bytes<=boundary-at),
             "appended ESP expansion would move visible ISO data or metadata");
    };
    for(const auto* ranges:{&image.offset_directory_regions,&image.iso_auxiliary_regions,
                            &image.joliet_regions,&image.joliet_directory_regions})
        for(const auto& [at,bytes]:*ranges)prefix_extent(at,bytes);
    for(const auto& view:image.offset_payload_views)
        for(const auto& [at,bytes]:view)prefix_extent(at,bytes);
    std::vector<const Node*> nodes{image.root.get()};
    for(std::size_t i=0;i<nodes.size();++i) {
        each_extent(*nodes[i],prefix_extent);
        for(const auto& child:nodes[i]->children)nodes.push_back(child.get());
        need(nodes.size()<=200000,"appended ESP namespace exceeds validation budget");
    }
    PartitionOffsetEspPlan plan;
    plan.boundary=boundary;plan.shift=shift;plan.esp_bytes=esp_bytes;
    plan.descriptors=image.descriptors;plan.offset_descriptors=image.offset_descriptors;
    plan.partitions={{boundary+shift,esp_bytes}};
    plan.boot_entries=image.boot_entries;plan.boot_lbas=image.boot_lbas;
    plan.boot_regions=image.boot_regions;
    const auto add_field=[&](std::uint64_t at,Bytes value) {
        prefix_extent(at,value.size());
        need(plan.fields.emplace(at,std::move(value)).second,"duplicate appended ESP field");
    };
    // The strict four-view parser has already established descriptor
    // ownership. Preserve Dell's asymmetric ends instead of normalizing.
    const auto update_views=[&](auto& descriptors,std::uint32_t base) {
        for(auto& [lba,vd]:descriptors) {
            const auto expected=(!base && vd[0]==1)?esp_end:boundary;
            need((std::uint64_t(le(vd,80))+base)*block==expected,
                 "appended ESP expansion requires exact Dell-style volume ends");
            Bytes field(8);
            both(field,0,static_cast<std::uint32_t>((expected+shift)/block-base));
            std::copy(field.begin(),field.end(),vd.begin()+80);
            add_field(std::uint64_t(lba)*block+80,std::move(field));
        }
    };
    need(plan.descriptors.size()==2 && plan.offset_descriptors.size()==2,
         "appended ESP expansion requires four literal ISO views");
    update_views(plan.descriptors,0);
    update_views(plan.offset_descriptors,image.offset_partition_blocks);
    for(std::size_t i=1;i<4;++i)
        add_field(chs_at[i],updated_chs[i]);
    Bytes iso_length(4),esp_start(4);
    put(iso_length,0,static_cast<std::uint32_t>((boundary+shift)/512u-64));
    put(esp_start,0,static_cast<std::uint32_t>((boundary+shift)/512u));
    add_field(*iso+12,std::move(iso_length));
    add_field(*esp+8,std::move(esp_start));

    // Only one hidden, no-emulation EFI boot image may move. Keep the
    // catalog in place and adjust only its exact active EFI load RBA.
    need(image.boot_descriptor_lbas.size()==1,
         "appended ESP expansion requires one El Torito descriptor");
    const auto boot_vd=image.read(std::uint64_t(*image.boot_descriptor_lbas.begin())*block,block);
    const auto catalog=std::uint64_t(le(boot_vd,71))*block;
    prefix_extent(catalog,block);
    const auto bytes=image.read(catalog,block);
    if(has_bootstrap) {
        // xorriso's modern GRUB2 profile: the MBR points to the diskboot
        // sector in the first BIOS El Torito file. Its single block-list
        // run must stay inside the independently owned BIOS file. No
        // bootstrap, core, block-list or original BIOS LBA is rewritten.
        need(system[*iso]==0x80 && bytes[1]==0 && bytes[32]==0x88 &&
             !bytes[33] && le(bytes,38,2)==4 && image.boot_entries.size()==2,
             "GRUB2 appended ESP requires the validated BIOS/EFI catalog profile");
        const auto bios_lba=le(bytes,40);
        const auto bios_at=std::uint64_t(bios_lba)*block;
        need(bios_lba && bios_at<boundary &&
             le64(system,432)==std::uint64_t(bios_lba)*4u+4u,
             "GRUB2 MBR boot address does not match the unchanged BIOS image");
        const Node* bios=nullptr;
        for(const auto* node:nodes)
            if(!node->directory && node->lba==bios_lba && node->size) {
                need(!bios && node->sections.size()==1 &&
                     node->sections.front().lba==bios_lba &&
                     node->sections.front().length==node->size,
                     "GRUB2 BIOS image lacks unique contiguous ISO ownership");
                bios=node;
            }
        need(bios && bios->size>=2560u && bios->size<=boundary-bios_at,
             "GRUB2 BIOS image is missing or outside the unchanged prefix");
        const auto rounded=(bios->size+511u)/512u*512u;
        need(rounded<=boundary-bios_at &&
             std::find(image.boot_regions.begin(),image.boot_regions.end(),
                       std::make_pair(bios_at,bios->size))!=image.boot_regions.end(),
             "GRUB2 BIOS image is not fully protected");
        const auto diskboot=image.read(bios_at+2048u,512u);
        const auto count=le(diskboot,508,2);
        need(le64(diskboot,500)==std::uint64_t(bios_lba)*4u+5u &&
             count && std::uint64_t(count)*512u<=rounded-2560u &&
             le(diskboot,510,2)==0x0820u &&
             std::all_of(diskboot.begin()+488,diskboot.begin()+500,
                         [](auto b){return b==0;}),
             "GRUB2 diskboot block list is not a bounded single contiguous BIOS run");
    }
    unsigned moved=0;
    const auto entry=[&](std::size_t at,unsigned platform) {
        if(bytes[at]!=0x88)return;
        const auto lba=le(bytes,at+8);
        if(std::uint64_t(lba)*block<boundary)return;
        need(platform==0xef && !bytes[at+1] &&
             std::uint64_t(lba)*block==boundary && le(bytes,at+6,2) &&
             std::uint64_t(le(bytes,at+6,2))*512u<=esp_bytes,
             "appended ESP expansion encountered another or unsupported boot target");
        const auto field_at=catalog+at+8;
        for(const auto* ranges:{&image.offset_directory_regions,&image.iso_auxiliary_regions})
            for(const auto& [start,length]:*ranges)
                need(!intersect(field_at,4,start,length),
                     "EFI catalog field overlaps ISO metadata");
        for(const auto& view:image.offset_payload_views)
            for(const auto& [start,length]:view)
                if(intersect(field_at,4,start,length))
                    need(start==catalog && length==block,
                         "EFI catalog field overlaps a different ISO payload");
        for(const auto& [start,length]:image.boot_regions)
            if(intersect(field_at,4,start,length))
                need(start==catalog && length==block,
                     "EFI catalog field aliases a different boot resource");
        Bytes field(4);
        put(field,0,static_cast<std::uint32_t>((boundary+shift)/block));
        add_field(field_at,std::move(field));++moved;
    };
    entry(32,bytes[1]);
    std::size_t pos=64;
    while(pos<block && bytes[pos]) {
        const auto header=bytes[pos],platform=bytes[pos+1];
        need(header==0x90 || header==0x91,"unknown EFI catalog section");
        const auto count=le(bytes,pos+2,2);pos+=32;
        need(count<=(block-pos)/32,"EFI catalog section exceeds block");
        for(unsigned i=0;i<count;++i,pos+=32)entry(pos,platform);
        if(header==0x91)break;
    }
    need(moved==1,"appended ESP expansion requires one hidden EFI catalog entry");
    for(auto& item:plan.boot_entries)
        if(std::uint64_t(item.lba)*block>=boundary) {
            need(std::uint64_t(item.lba)*block==boundary,
                 "unrecognized boot entry in moved suffix");
            item.lba=static_cast<std::uint32_t>((boundary+shift)/block);
        }
    need(plan.boot_lbas.erase(static_cast<std::uint32_t>(boundary/block))==1,
         "EFI boot LBA not found");
    need(plan.boot_lbas.insert(static_cast<std::uint32_t>((boundary+shift)/block)).second,
         "shifted EFI boot LBA aliases another boot entry");
    for(auto& [at,length]:plan.boot_regions) {
        if(at<boundary)prefix_extent(at,length);
        else {
            need(at==boundary && length<=esp_bytes,
                 "unrecognized boot region in moved suffix");
            at+=shift;
        }
    }
    // Require every other authorized field to belong to just its own
    // MBR/volume descriptor, never to a live payload, directory or boot.
    for(const auto& [at,value]:plan.fields) {
        if(at>=catalog && at<catalog+block)continue;
        for(const auto* ranges:{&image.offset_directory_regions,&image.boot_regions})
            for(const auto& [start,length]:*ranges)
                need(!intersect(at,value.size(),start,length),
                     "appended ESP metadata field overlaps live data");
        for(const auto& view:image.offset_payload_views)
            for(const auto& [start,length]:view)
                need(!intersect(at,value.size(),start,length),
                     "appended ESP metadata field overlaps payload");
        unsigned owners=0;
        for(const auto& [start,length]:image.iso_auxiliary_regions)
            if(intersect(at,value.size(),start,length)) {
                need(at>=16ull*block && start==16ull*block && length>=19ull*block,
                     "appended ESP field overlaps unrelated metadata");
                ++owners;
            }
        need(owners==(at>=16ull*block?1u:0u),
             "appended ESP metadata ownership differs");
    }
    return plan;
}

void stage_partition_offset_esp_growth(EditTransaction& tx,
        const std::filesystem::path& source,Image& image,std::uint64_t shift,
        const EditProgress& progress) {
    const auto plan=plan_partition_offset_esp_growth(image,shift);
    const auto final_size=image.size+shift;
    // Clone if supported; otherwise use the established buffered copy.
    // Read the shifted suffix from the original, never overlapping stage
    // bytes. Preserve its complete ESP payload and trailing padding.
    auto out=prepare_iso_stage(tx,source,image.file,image.size,progress);
    image.file.clear();image.file.seekg(static_cast<std::streamoff>(plan.boundary));
    out.clear();out.seekp(static_cast<std::streamoff>(plan.boundary+shift));
    need(bool(image.file) && bool(out),"cannot seek appended ESP relocation");
    copy_bytes(image.file,out,image.size-plan.boundary,progress);
    out.seekp(static_cast<std::streamoff>(plan.boundary));
    need(bool(out),"cannot seek appended ESP insertion");
    const Bytes zero(256u*1024u,0);
    for(auto left=shift;left;) {
        edit_tick(progress);
        const auto count=static_cast<std::streamsize>(std::min<std::uint64_t>(left,zero.size()));
        out.write(reinterpret_cast<const char*>(zero.data()),count);
        need(bool(out),"cannot zero inserted ISO space");
        left-=static_cast<std::uint64_t>(count);
    }
    std::vector<OpticalOverlay> overlays;
    for(const auto& [at,value]:plan.fields) {
        edit_tick(progress);
        out.seekp(static_cast<std::streamoff>(at));
        need(bool(out),"cannot seek appended ESP metadata");
        write(out,value);
        overlays.push_back({at,value.size(),nullptr,std::span<const unsigned char>(value)});
    }
    out.flush();need(bool(out),"cannot flush appended ESP relocation");
    out.close();image.file.close();
    tx.assert_source_unchanged();
    {
        Image verified(tx.output,true,false,true);
        need(verified.size==final_size && verified.offset_partition_end==plan.boundary+shift &&
             verified.descriptors==plan.descriptors && verified.offset_descriptors==plan.offset_descriptors &&
             verified.offset_partition_blocks==image.offset_partition_blocks &&
             verified.hybrid_protected_regions==plan.partitions &&
             verified.boot_lbas==plan.boot_lbas && verified.boot_entries==plan.boot_entries &&
             verified.boot_regions==plan.boot_regions && verified.boot_regions_bounded &&
             verified.boot_descriptor_lbas==image.boot_descriptor_lbas &&
             verified.offset_payload_views==image.offset_payload_views &&
             verified.offset_file_records==image.offset_file_records &&
             verified.offset_directory_regions==image.offset_directory_regions &&
             verified.iso_auxiliary_regions==image.iso_auxiliary_regions &&
             !verified.udf_bridge && !verified.gpt_hybrid,
             "appended ESP staged geometry differs from relocation plan");
    }
    verify_optical_overlay(source,tx.output,image.size,overlays,progress,final_size,plan.boundary);
    tx.assert_source_unchanged();
}

// Common allocator for relocation and new payloads; never use interior holes.
std::uint64_t allocate_partition_offset_tail(Image& image,
        std::optional<std::pair<std::uint64_t,std::uint64_t>>& offset_tail,
        std::uint64_t bytes,const EditProgress& progress) {
    need(image.offset_partition_blocks && image.boot_regions_bounded,
         "partition-offset relocation requires bounded boot resources");
    if(!offset_tail) {
        std::uint64_t limit=image.offset_partition_end/block*block;
        for(const auto& [lba,vd]:image.descriptors) {
            (void)lba;
            limit=std::min(limit,std::uint64_t(le(vd,80))*block);
        }
        for(const auto& [lba,vd]:image.offset_descriptors) {
            (void)lba;
            limit=std::min(limit,(std::uint64_t(le(vd,80))+
                image.offset_partition_blocks)*block);
        }
        std::uint64_t first=64ull*block;
        const auto include=[&](std::uint64_t at,std::uint64_t len) {
            need(at<=image.size && len<=image.size-at,
                 "partition-offset relocation extent is out of bounds");
            if(len && at<limit)
                first=std::max(first,std::min(limit,
                    (at+len+block-1)/block*block));
        };
        std::vector<const Node*> nodes{image.root.get()};
        for(std::size_t i=0;i<nodes.size();++i) {
            each_extent(*nodes[i],include);
            for(const auto& child:nodes[i]->children)nodes.push_back(child.get());
            need(nodes.size()<=200000,"partition-offset namespace exceeds budget");
        }
        for(const auto& view:image.offset_payload_views)
            for(const auto& [at,len]:view)include(at,len);
        for(const auto* ranges:{&image.offset_directory_regions,
                &image.iso_auxiliary_regions,&image.joliet_regions,
                &image.joliet_directory_regions,&image.boot_regions,
                &image.hybrid_protected_regions})
            for(const auto& [at,len]:*ranges)include(at,len);
        need(first<=limit,
             "partition-offset relocation has no common zero tail");
        // Find the contiguous, sector-aligned zero suffix after all
        // known extents. Scan backwards: deleted/relocated files and
        // directories may have left nonzero, unreferenced sectors.
        // Preserve every such sector, and all earlier holes. Do not
        // reclaim retired bytes or assume any interior space is free.
        for(auto end=limit;end>first;) {
            edit_tick(progress);
            const auto count=static_cast<std::size_t>(
                std::min<std::uint64_t>(4u*1024u*1024u,end-first));
            const auto at=end-count;
            const auto data=image.read(at,count);
            const auto last=std::find_if(data.rbegin(),data.rend(),
                                         [](auto c){return c!=0;});
            if(last!=data.rend()) {
                const auto occupied_end=at+static_cast<std::uint64_t>(
                    last.base()-data.begin());
                first=(occupied_end+block-1)/block*block;
                break;
            }
            end=at;
        }
        offset_tail=std::make_pair(first,limit);
    }
    auto& [first,limit]=*offset_tail;
    need(bytes<=std::numeric_limits<std::uint64_t>::max()-(block-1),
         "partition-offset allocation rounding overflow");
    const auto rounded=(bytes+block-1)/block*block;
    if(rounded>limit-first) {
        // A capacity failure may grow a proved terminal partition,
        // or request a separate verified insertion before an adjacent ESP.
        // It never reinterprets or overwrites independent partition data.
        need(rounded<=std::numeric_limits<std::uint64_t>::max()-first,
             "partition-offset allocation overflow");
        const auto extended=first+rounded;
        if(!image.hybrid_protected_regions.empty()) {
            need(limit==image.offset_partition_end && extended>limit &&
                 image.size<=partition_offset_max_disk &&
                 extended-limit<=partition_offset_max_disk-image.size,
                 "appended ESP expansion exceeds common volume or MBR address space");
            throw PartitionOffsetEspSpaceRequired(extended);
        }
        if(limit<=image.size)(void)plan_partition_offset_growth(image,extended);
        need(extended>=image.size && extended<=partition_offset_max_disk,
             "partition-offset expansion exceeds MBR address space");
        limit=extended;
    }
    const auto at=first;
    first+=rounded;
    return at;
}

// The regular-file directory editor retains the existing directory extents and path
// tables. It copies literal directory records without altering their
// identifiers, timestamps, RRIP metadata, CE addresses or payload LBAs.
// Every directory in all four views must have adequate record capacity.
void edit_partition_offset_files(const std::filesystem::path& path,Image& image,
        const Disc& original,const std::vector<ArchiveChange>& changes,
        const EditProgress& progress) {
    need(image.offset_partition_blocks && image.joliet && image.iso_system_use &&
         original.format()=="Rock Ridge" && image.boot_regions_bounded &&
         image.offset_descriptors.size()==2 && image.offset_payload_views.size()==4 &&
         image.offset_file_records.size()==4 && !changes.empty(),
         "partition-offset creation requires four verified RRIP/Joliet views");
    struct View {
        const Bytes* vd;
        std::uint32_t base;
        bool joliet;
    };
    std::vector<View> views;
    for(const bool joliet:{false,true}) {
        const auto type=joliet?2u:1u;
        const auto found=std::find_if(image.descriptors.begin(),image.descriptors.end(),
            [&](const auto& entry){return entry.second[0]==type;});
        need(found!=image.descriptors.end(),"partition-offset absolute descriptor missing");
        views.push_back({&found->second,0,joliet});
        views.push_back({&image.offset_descriptors[joliet?1:0].second,
                         image.offset_partition_blocks,joliet});
    }
    struct DirectoryPatch {
        std::uint64_t at{},bytes{};
        std::vector<Bytes> records;
        std::vector<Bytes> additions,removals;
    };
    std::map<std::uint64_t,DirectoryPatch> dirs;
    const auto id=[](const Bytes& rec) {
        const auto n=std::size_t(rec.at(32));
        need(n && n<=rec.size()-33,"partition-offset creation identifier invalid");
        return Bytes(rec.begin()+33,rec.begin()+33+static_cast<std::ptrdiff_t>(n));
    };
    const auto dot=[&](const Bytes& rec) {
        const auto name=id(rec);
        return name.size()==1 && name.front()<=1;
    };
    auto read_dir=[&](std::uint64_t at,std::uint64_t bytes) {
        need(bytes && bytes%block==0 && bytes<=64ull*1024*1024 &&
             at<=image.size && bytes<=image.size-at,
             "partition-offset creation parent exceeds bounds");
        const auto data=image.read(at,static_cast<std::size_t>(bytes));
        std::vector<Bytes> records;
        for(std::size_t pos=0;pos<data.size();) {
            const auto n=std::size_t(data[pos]);
            if(!n) {
                const auto end=(pos/block+1)*block;
                need(std::all_of(data.begin()+static_cast<std::ptrdiff_t>(pos),
                     data.begin()+static_cast<std::ptrdiff_t>(end),[](auto b){return b==0;}),
                     "partition-offset directory contains nonzero padding");
                pos=end;
                continue;
            }
            need(n>=34 && n<=data.size()-pos && n<=block-pos%block &&
                 records.size()<200000,"partition-offset creation directory record invalid");
            records.emplace_back(data.begin()+static_cast<std::ptrdiff_t>(pos),
                                 data.begin()+static_cast<std::ptrdiff_t>(pos+n));
            pos+=n;
        }
        need(records.size()>=2 && id(records[0])==Bytes{0} && id(records[1])==Bytes{1},
             "partition-offset creation parent lacks dot records");
        return records;
    };
    const auto rr_read=[&](const View& view,const Bytes& rec) {
        return rock_ridge_entry(rec,0,[&](std::uint64_t at,std::size_t n) {
            const auto base=std::uint64_t(view.base)*block;
            need(at<=image.size-base && n<=image.size-base-at,
                 "partition-offset RRIP continuation outside image");
            return image.read(base+at,n);
        });
    };
    const auto name_of=[&](const View& view,const Bytes& rec) {
        auto name=decode(id(rec),view.joliet,bool(rec[25]&2u));
        if(!view.joliet) {
            const auto rr=rr_read(view,rec);
            if(rr.alternate_name)name=edit_path(*rr.alternate_name);
        }
        need(name.find('/')==std::string::npos,"partition-offset creation unsafe identifier");
        return name;
    };
    const auto require_parent=[&](std::uint64_t at,std::uint64_t bytes) {
        unsigned owners=0;
        for(const auto& [begin,len]:image.offset_directory_regions) {
            if(!intersect(at,bytes,begin,len))continue;
            need(at==begin && bytes==len,"partition-offset parent overlaps another directory");
            ++owners;
        }
        need(owners==1,"partition-offset parent is not uniquely owned");
        for(const auto* ranges:{&image.iso_auxiliary_regions,
                               &image.hybrid_protected_regions,&image.boot_regions})
            for(const auto& [begin,len]:*ranges)
                need(!intersect(at,bytes,begin,len),
                     "partition-offset parent overlaps protected metadata");
        for(const auto& payloads:image.offset_payload_views)
            for(const auto& [begin,len]:payloads)
                need(!intersect(at,bytes,begin,len),
                     "partition-offset parent overlaps a file payload");
    };
    std::optional<std::pair<std::uint64_t,std::uint64_t>> tail;
    std::vector<BridgePatch> patches;
    std::set<std::string> removed_paths,new_directories;
    auto expected_descriptors=image.descriptors;
    auto expected_offset_descriptors=image.offset_descriptors;
    auto expected_directory_regions=image.offset_directory_regions;
    auto expected_auxiliary_regions=image.iso_auxiliary_regions;
    std::map<std::uint64_t,Bytes> auxiliary_writes;
    auto expected_payloads=image.offset_payload_views;
    auto expected_records=image.offset_file_records;
    std::map<std::string,const Item*> before_items;
    for(const auto& item:original.items())
        need(before_items.emplace(upper(item.path),&item).second,
             "partition-offset creation ambiguous visible namespace");
    // Add or unlink a single empty directory. Path tables may grow
    // into newly allocated common zero tail sectors. Never move an
    // existing directory, boot resource or partition for this purpose.
    const auto plan_path_tables=[&](const View& view,std::uint64_t parent_at,
                                    std::uint64_t child_at,const Bytes& new_id,
                                    bool remove=false) {
        const auto& vd=*view.vd;
        const auto old_bytes=le(vd,132);
        const auto new_entry_bytes=8+new_id.size()+(new_id.size()%2);
        const auto padded=(std::uint64_t(old_bytes)+block-1)/block*block;
        need(old_bytes && old_bytes<=16u*1024*1024 &&
             (remove ? new_entry_bytes<old_bytes : new_entry_bytes<=16u*1024*1024-old_bytes),
             "partition-offset directory change exceeds path-table budget");
        const auto new_bytes=static_cast<std::uint32_t>(
            remove?old_bytes-new_entry_bytes:old_bytes+new_entry_bytes);
        const auto new_padded=(std::uint64_t(new_bytes)+block-1)/block*block;
        const bool relocate=new_padded>padded;
        Bytes updated_vd=vd;
        both(updated_vd,132,new_bytes);
        const Image::OffsetIdentifierLess less;
        for(const std::size_t field:{140u,144u,148u,152u}) {
            const bool big=field>=148;
            const auto get=[&](const Bytes& data,std::size_t at,unsigned n) {
                if(!big)return le(data,at,n);
                need(at+n<=data.size(),"partition-offset mkdir truncated big-endian field");
                std::uint32_t value=0;
                for(unsigned i=0;i<n;++i)value=(value<<8)|data[at+i];
                return value;
            };
            const auto lba=get(vd,field,4);
            if(!lba)continue;
            const auto at=(std::uint64_t(view.base)+lba)*block;
            unsigned owners=0;
            for(const auto& [begin,len]:image.iso_auxiliary_regions) {
                if(!intersect(at,padded,begin,len))continue;
                need(begin==at && len==padded,
                     "partition-offset mkdir path table overlaps auxiliary data");
                ++owners;
            }
            need(owners==1,"partition-offset mkdir path table has ambiguous ownership");
            for(const auto* ranges:{&image.offset_directory_regions,
                                   &image.boot_regions,&image.hybrid_protected_regions})
                for(const auto& [begin,len]:*ranges)
                    need(!intersect(at,padded,begin,len),
                         "partition-offset mkdir path table overlaps protected data");
            for(const auto& payloads:image.offset_payload_views)
                for(const auto& [begin,len]:payloads)
                    need(!intersect(at,padded,begin,len),
                         "partition-offset mkdir path table overlaps payload");
            const auto original_table=image.read(at,static_cast<std::size_t>(padded));
            need(std::all_of(original_table.begin()+old_bytes,original_table.end(),
                 [](auto b){return b==0;}),"partition-offset mkdir path-table padding is nonzero");
            std::vector<Bytes> entries;
            std::uint32_t parent_index=0;
            for(std::size_t pos=0;pos<old_bytes;) {
                need(old_bytes-pos>=8,"partition-offset mkdir path table truncated");
                const auto n=std::size_t(original_table[pos]);
                const auto length=8+n+(n%2);
                need(n && length<=old_bytes-pos && entries.size()<65535,
                     "partition-offset mkdir invalid path-table record");
                entries.emplace_back(original_table.begin()+static_cast<std::ptrdiff_t>(pos),
                                     original_table.begin()+static_cast<std::ptrdiff_t>(pos+length));
                if((std::uint64_t(view.base)+get(entries.back(),2,4))*block==parent_at) {
                    need(!parent_index,"partition-offset mkdir path table aliases parent");
                    parent_index=static_cast<std::uint32_t>(entries.size());
                }
                pos+=length;
            }
            need(parent_index && !entries.empty() && (remove || entries.size()<65535),
                 "partition-offset path table has no unique parent or is full");
            std::size_t insert=entries.size();
            std::size_t erase_index=entries.size();
            // In the ECMA-119 ordering the root is first; children are
            // grouped by parent directory number, then identifier.
            std::uint32_t prev_parent=0;
            Bytes prev_name;
            for(std::size_t i=1;i<entries.size();++i) {
                const auto p=get(entries[i],6,2);
                const Bytes name(entries[i].begin()+8,
                                 entries[i].begin()+8+entries[i][0]);
                need(p>=prev_parent && (p!=prev_parent || less(prev_name,name)),
                     "partition-offset mkdir path table ordering is not canonical");
                if(insert==entries.size() &&
                   (p>parent_index || (p==parent_index && less(new_id,name))))
                    insert=i;
                if(p==parent_index && name==new_id) {
                    need(remove && erase_index==entries.size() &&
                         (std::uint64_t(view.base)+get(entries[i],2,4))*block==child_at,
                         "partition-offset directory path-table name collision or wrong extent");
                    erase_index=i;
                }
                prev_parent=p;prev_name=name;
            }
            if(remove) {
                need(erase_index>0 && erase_index<entries.size(),
                     "partition-offset rmdir target missing from path table");
                const auto old_index=static_cast<std::uint32_t>(erase_index+1);
                for(auto& entry:entries) {
                    const auto p=get(entry,6,2);
                    need(p!=old_index,"partition-offset rmdir target still has a child directory");
                    if(p>old_index)put(entry,6,p-1,2,big);
                }
                entries.erase(entries.begin()+static_cast<std::ptrdiff_t>(erase_index));
            } else {
                const auto new_index=static_cast<std::uint32_t>(insert+1);
                need(parent_index<new_index,"partition-offset mkdir would precede its parent");
                for(auto& entry:entries) {
                    const auto p=get(entry,6,2);
                    if(p>=new_index)put(entry,6,p+1,2,big);
                }
                Bytes entry(new_entry_bytes,0);
                entry[0]=static_cast<unsigned char>(new_id.size());
                put(entry,2,static_cast<std::uint32_t>(child_at/block-view.base),4,big);
                put(entry,6,parent_index,2,big);
                std::copy(new_id.begin(),new_id.end(),entry.begin()+8);
                entries.insert(entries.begin()+static_cast<std::ptrdiff_t>(insert),std::move(entry));
            }
            Bytes result;
            for(const auto& e:entries)result.insert(result.end(),e.begin(),e.end());
            need(result.size()==new_bytes,"partition-offset mkdir path-table size differs");
            result.resize(static_cast<std::size_t>(new_padded),0);
            const auto destination=relocate?
                allocate_partition_offset_tail(image,tail,new_padded,progress):at;
            if(relocate) {
                need(destination/block>=view.base &&
                     destination/block-view.base<=0xffffffffull,
                     "partition-offset relocated path-table LBA invalid");
                put(updated_vd,field,static_cast<std::uint32_t>(
                    destination/block-view.base),4,big);
            }
            if(relocate || new_padded!=padded) {
                need(std::erase(expected_auxiliary_regions,
                    std::make_pair(at,padded))==1,
                    "partition-offset path-table allocation is not unique");
                expected_auxiliary_regions.emplace_back(destination,new_padded);
            }
            // On growth preserve the whole retired table. On shrink
            // preserve every retired sector beyond the new rounded size.
            need(auxiliary_writes.emplace(destination,std::move(result)).second,
                 "partition-offset mkdir path tables share a writable range");
        }
        auto& descriptors=view.base?expected_offset_descriptors:expected_descriptors;
        const auto descriptor=std::find_if(descriptors.begin(),descriptors.end(),
            [&](const auto& pair){return pair.second[0]==(view.joliet?2u:1u);});
        need(descriptor!=descriptors.end(),"partition-offset mkdir descriptor missing");
        const auto field_at=std::uint64_t(descriptor->first)*block+132;
        const std::uint64_t field_bytes=relocate?24u:8u;
        unsigned owners=0;
        for(const auto& [begin,len]:image.iso_auxiliary_regions) {
            if(!intersect(field_at,field_bytes,begin,len))continue;
            need(begin==16ull*block && len>=19ull*block,
                 "partition-offset mkdir descriptor overlaps unrelated auxiliary data");
            ++owners;
        }
        need(owners==1,"partition-offset mkdir descriptor ownership is ambiguous");
        for(const auto* ranges:{&image.offset_directory_regions,
                               &image.hybrid_protected_regions,&image.boot_regions})
            for(const auto& [begin,len]:*ranges)
                need(!intersect(field_at,field_bytes,begin,len),
                     "partition-offset mkdir descriptor overlaps protected data");
        for(const auto& payloads:image.offset_payload_views)
            for(const auto& [begin,len]:payloads)
                need(!intersect(field_at,field_bytes,begin,len),
                     "partition-offset mkdir descriptor overlaps payload");
        Bytes field(updated_vd.begin()+132,
                    updated_vd.begin()+132+static_cast<std::ptrdiff_t>(field_bytes));
        descriptor->second=std::move(updated_vd);
        need(auxiliary_writes.emplace(field_at,std::move(field)).second,
             "partition-offset mkdir duplicate descriptor update");
    };
    // Only the parent's link count changes. Never rewrite a CE payload
    // or an unproved PX position; optional absent PX remains absent.
    const auto update_parent_links=[&](const View& view,Bytes& rec,std::uint32_t links) {
        const auto rr=rr_read(view,rec);
        const auto n=std::size_t(rec[32]);
        bool found=false;
        for(auto pos=33+n+(n%2==0?1u:0u);
            pos+4<=rec.size() && rec[pos];) {
            const auto length=std::size_t(rec[pos+2]);
            need(length>=4 && length<=rec.size()-pos,
                 "partition-offset mkdir invalid RRIP record");
            if(rec[pos]=='P' && rec[pos+1]=='X') {
                need(!found && (length==36 || length==44),
                     "partition-offset mkdir invalid PX link field");
                both(rec,pos+12,links);
                found=true;
            }
            if(rec[pos]=='S' && rec[pos+1]=='T')break;
            pos+=length;
        }
        need(found || !rr.posix_mode,
             "partition-offset mkdir parent PX is in a continuation");
    };
    for(const auto& change:changes) {
        edit_tick(progress);
        const auto key=edit_path(change.path);
        const auto existing=before_items.find(upper(key));
        const bool rmdir=change.remove && existing!=before_items.end() &&
                         existing->second->directory;
        if(change.remove && !rmdir) {
            const auto found=before_items.find(upper(key));
            need(found!=before_items.end() && found->second->path==key &&
                 !change.directory && !found->second->directory,
                 "partition-offset deletion requires an existing regular file");
            const auto& item=*found->second;
            need(item.size && item.extents.size()==1 && !item.extents[0].sparse &&
                 item.extents[0].length==item.size &&
                 item.extents[0].offset%block==0 && item.inline_data.empty() &&
                 item.direct_source.empty(),
                 "partition-offset deletion requires one nonempty physical extent");
            const auto at=item.extents[0].offset,bytes=item.size;
            need(at<=image.size && bytes<=image.size-at,
                 "partition-offset deletion extent is out of bounds");
            const auto reject_overlap=[&](const auto& ranges) {
                for(const auto& [begin,len]:ranges)
                    need(!intersect(at,bytes,begin,len),
                         "partition-offset deletion aliases protected data or a special entry");
            };
            reject_overlap(image.iso_auxiliary_regions);
            reject_overlap(image.offset_directory_regions);
            reject_overlap(image.hybrid_protected_regions);
            reject_overlap(image.boot_regions);
            for(const auto lba:image.boot_lbas)
                need(!intersect(at,bytes,std::uint64_t(lba)*block,block),
                     "partition-offset deletion targets an El Torito resource");
            const auto slash=key.rfind('/');
            const auto leaf=slash==std::string::npos?key:key.substr(slash+1);
            for(std::size_t vi=0;vi<views.size();++vi) {
                const auto& view=views[vi];
                unsigned owners=0;
                for(const auto& [begin,len]:image.offset_payload_views[vi]) {
                    if(!intersect(at,bytes,begin,len))continue;
                    need(begin==at && len==bytes,
                         "partition-offset deletion overlaps another payload");
                    ++owners;
                }
                need(owners==1,"partition-offset deletion has missing or shared ownership");
                const Image::OffsetRecord* owner=nullptr;
                for(const auto& rec:image.offset_file_records[vi]) {
                    if(rec.data_at!=at || rec.data_bytes!=bytes)continue;
                    need(!owner,"partition-offset deletion has duplicate records");
                    owner=&rec;
                }
                need(owner,"partition-offset deletion missing literal record");
                require_parent(owner->parent_at,owner->parent_bytes);
                auto records=read_dir(owner->parent_at,owner->parent_bytes);
                const Bytes* selected=nullptr;
                for(const auto& rec:records) {
                    if(dot(rec) || (rec[25]&2u) ||
                       (std::uint64_t(view.base)+le(rec,2))*block!=at ||
                       le(rec,10)!=bytes)continue;
                    need(!selected,"partition-offset deletion has ambiguous directory records");
                    selected=&rec;
                }
                need(selected,"partition-offset deletion cannot locate the owned record");
                // The literal primary and Joliet aliases may differ.
                // The independent reader identifies the visible RRIP
                // path; each other view must own precisely the same data.
                if(!view.joliet) {
                    const auto rr=rr_read(view,*selected);
                    need(name_of(view,*selected)==leaf && !rr.symlink &&
                         !rr.relocated && !rr.child_link &&
                         (!rr.posix_mode || (*rr.posix_mode&0170000u)==0100000u ||
                          (*rr.posix_mode&0170000u)==0),
                         "partition-offset deletion is not a regular Rock Ridge entry");
                    // CE references are part of the original auxiliary
                    // range proof. This first deletion profile does not
                    // retire continuation metadata or reclaim its sectors.
                    const auto n=std::size_t(selected->at(32));
                    for(auto pos=33+n+(n%2==0?1u:0u);
                        pos+4<=selected->size() && selected->at(pos);) {
                        const auto length=std::size_t(selected->at(pos+2));
                        need(length>=4 && length<=selected->size()-pos,
                             "partition-offset deletion invalid SUSP record");
                        need(!(selected->at(pos)=='C' && selected->at(pos+1)=='E'),
                             "partition-offset deletion with RRIP continuation needs a separate plan");
                        if(selected->at(pos)=='S' && selected->at(pos+1)=='T')break;
                        pos+=length;
                    }
                }
                need(owner->length_at>=10 && owner->length_at-10>=owner->parent_at &&
                     selected->size()<=owner->parent_bytes &&
                     owner->length_at-10-owner->parent_at<=owner->parent_bytes-selected->size() &&
                     image.read(owner->length_at-10,selected->size())==*selected,
                     "partition-offset deletion literal record differs from ownership proof");
                auto [it,inserted]=dirs.try_emplace(owner->parent_at,
                    DirectoryPatch{owner->parent_at,owner->parent_bytes,{},{},{}});
                auto& dir=it->second;
                // Copy before moving records; selected points into records.
                dir.removals.push_back(*selected);
                if(inserted)dir.records=std::move(records);
                else need(dir.bytes==owner->parent_bytes && dir.records==records,
                          "partition-offset deletion directory mapping differs");
                need(std::erase(expected_payloads[vi],std::make_pair(at,bytes))==1 &&
                     std::erase_if(expected_records[vi],[&](const auto& rec){
                         return rec==*owner;
                     })==1,
                     "partition-offset deletion expected mapping is ambiguous");
            }
            need(removed_paths.insert(key).second,"duplicate partition-offset deletion");
            continue;
        }
        const bool mkdir=change.directory && !change.remove;
        const bool directory_change=mkdir || rmdir;
        if(rmdir) {
            need(changes.size()==1 && existing->second->path==key &&
                 std::none_of(original.items().begin(),original.items().end(),
                     [&](const Item& item){return item.path.starts_with(key+"/");}),
                 "partition-offset rmdir requires one empty directory");
        } else {
            need(!before_items.contains(upper(key)) &&
                 (mkdir ? changes.size()==1 :
                  std::filesystem::is_regular_file(std::filesystem::symlink_status(change.source))),
                 "partition-offset creation requires new regular files or a single empty directory");
        }
        const auto bytes=directory_change?std::uint64_t(block):
                         std::filesystem::file_size(change.source);
        need(bytes && bytes<=iso_max_section,
             "partition-offset new file requires a nonempty single extent");
        const auto slash=key.rfind('/');
        const auto leaf=slash==std::string::npos?key:key.substr(slash+1);
        const auto parent=slash==std::string::npos?std::string{}:key.substr(0,slash);
        if(!parent.empty()) {
            const auto found=before_items.find(upper(parent));
            need(found!=before_items.end() && found->second->directory &&
                 found->second->path==parent,
                 "partition-offset creation parent must already exist in Rock Ridge");
        }
        // Use a normal portable primary identifier when possible and a
        // deterministic short alias otherwise. All relative views use
        // precisely the same identifier. Never overwrite an old alias.
        Bytes primary_id,joliet_id;
        if(!rmdir) {
            try {
                primary_id=identifier(leaf,false,mkdir);
                if(33+primary_id.size()+1+36+5+leaf.size()>255)
                    throw EditUnsupported("short primary alias required");
            } catch(const EditUnsupported&) {
                primary_id=identifier(iso_alias(leaf,mkdir),false,mkdir);
            }
            joliet_id=identifier(leaf,true,mkdir);
        }
        // Regular files are shared by all views; each new directory has
        // independent records and uses its own physical sector.
        const auto at=directory_change?0:allocate_partition_offset_tail(image,tail,bytes,progress);
        std::vector<Bytes> primary_path,joliet_path;
        Bytes removed_primary_id,removed_joliet_id;
        for(std::size_t vi=0;vi<views.size();++vi) {
            const auto& view=views[vi];
            const auto& vd=*view.vd;
            auto dir_at=(std::uint64_t(view.base)+le(vd,158))*block;
            auto dir_bytes=std::uint64_t(le(vd,166));
            auto records=read_dir(dir_at,dir_bytes);
            if(!view.joliet) {
                const auto skip=rock_ridge_skip(records[0]);
                need(skip && *skip==0 && rr_read(view,records[0]).extension,
                     "partition-offset creation requires recognized RRIP in both primary views");
            }
            std::vector<Bytes> raw_path;
            std::uint64_t grand_at=0,grand_bytes=0;
            Bytes parent_record;
            std::istringstream components(parent);
            std::string part;
            while(std::getline(components,part,'/')) {
                edit_tick(progress);
                const Bytes* found=nullptr;
                for(const auto& rec:records) {
                    if(dot(rec) || upper(name_of(view,rec))!=upper(part))continue;
                    need(!found && name_of(view,rec)==part && (rec[25]&2u),
                         "partition-offset parent path is ambiguous or not a directory");
                    if(!view.joliet) {
                        const auto rr=rr_read(view,rec);
                        need(!rr.symlink && !rr.relocated && !rr.child_link,
                             "partition-offset parent is a special Rock Ridge entry");
                    }
                    found=&rec;
                }
                need(found,"partition-offset parent is missing in one namespace");
                raw_path.push_back(id(*found));
                grand_at=dir_at;grand_bytes=dir_bytes;parent_record=*found;
                dir_at=(std::uint64_t(view.base)+le(*found,2))*block;
                dir_bytes=le(*found,10);
                records=read_dir(dir_at,dir_bytes);
            }
            auto& paired_path=view.joliet?joliet_path:primary_path;
            if(vi%2==0)paired_path=raw_path;
            else need(raw_path==paired_path,"partition-offset relative parent path differs");
            require_parent(dir_at,dir_bytes);
            auto [it,inserted]=dirs.try_emplace(dir_at,DirectoryPatch{dir_at,dir_bytes,{},{},{}});
            auto& dir=it->second;
            if(inserted)dir.records=std::move(records);
            else need(dir.bytes==dir_bytes && dir.records==records,
                      "partition-offset creation directory mapping differs");
            const auto& new_id=view.joliet?joliet_id:primary_id;
            const auto check_collision=[&](const Bytes& rec) {
                if(dot(rec))return;
                need(id(rec)!=new_id &&
                     upper(decode(id(rec),view.joliet,bool(rec[25]&2u)))!=upper(leaf) &&
                     upper(name_of(view,rec))!=upper(leaf),
                     "partition-offset new file collides with an existing name or alias");
            };
            Bytes removed_record;
            std::uint64_t removed_at=0,removed_bytes=0;
            if(rmdir) {
                for(const auto& rec:dir.records) {
                    if(dot(rec) || upper(name_of(view,rec))!=upper(leaf))continue;
                    need(removed_record.empty() && name_of(view,rec)==leaf && (rec[25]&2u),
                         "partition-offset rmdir directory is ambiguous");
                    removed_record=rec;
                }
                need(!removed_record.empty(),"partition-offset rmdir target missing in a view");
                auto& paired_id=view.joliet?removed_joliet_id:removed_primary_id;
                if(vi%2==0)paired_id=id(removed_record);
                else need(id(removed_record)==paired_id,
                          "partition-offset rmdir relative identifier differs");
                removed_at=(std::uint64_t(view.base)+le(removed_record,2))*block;
                removed_bytes=le(removed_record,10);
                require_parent(removed_at,removed_bytes);
                const auto children=read_dir(removed_at,removed_bytes);
                // The raw directory, not only the visible Rock Ridge
                // listing, must be empty; hidden/special entries count.
                need(children.size()==2,"partition-offset rmdir target is not empty");
                if(!view.joliet) {
                    const auto reject_ce=[&](const Bytes& rec) {
                        const auto rr=rr_read(view,rec);
                        need(!rr.symlink && !rr.relocated && !rr.child_link &&
                             (!rr.posix_mode || (*rr.posix_mode&0170000u)==0040000u),
                             "partition-offset rmdir target has special RRIP metadata");
                        const auto n=std::size_t(rec[32]);
                        for(auto pos=33+n+(n%2==0?1u:0u);
                            pos+4<=rec.size() && rec[pos];) {
                            const auto length=std::size_t(rec[pos+2]);
                            need(length>=4 && length<=rec.size()-pos,
                                 "partition-offset rmdir invalid SUSP record");
                            need(!(rec[pos]=='C' && rec[pos+1]=='E'),
                                 "partition-offset rmdir cannot retire RRIP continuation data");
                            if(rec[pos]=='S' && rec[pos+1]=='T')break;
                            pos+=length;
                        }
                    };
                    reject_ce(removed_record);
                    for(const auto& rec:children)reject_ce(rec);
                }
                dir.removals.push_back(removed_record);
                need(std::erase(expected_directory_regions,
                     std::make_pair(removed_at,removed_bytes))==1,
                     "partition-offset rmdir directory extent is not unique");
            } else {
                for(const auto& rec:dir.records)check_collision(rec);
                for(const auto& rec:dir.additions)check_collision(rec);
            }
            Node n;
            n.logical=leaf;n.record.resize(34,0);
            n.record[18]=126;n.record[19]=1;n.record[20]=1;
            if(directory_change) {
                const auto child_at=rmdir?removed_at:
                    allocate_partition_offset_tail(image,tail,block,progress);
                const auto view_index=view.joliet?1u:0u;
                n.directory=true;
                n.new_lba[view_index]=static_cast<std::uint32_t>(child_at/block-view.base);
                n.new_size[view_index]=block;
                n.rr=!view.joliet;
                Node parent_node;
                parent_node.directory=true;
                parent_node.new_lba[view_index]=static_cast<std::uint32_t>(dir_at/block-view.base);
                parent_node.new_size[view_index]=static_cast<std::uint32_t>(dir_bytes);
                const auto subdirs=static_cast<std::uint32_t>(std::count_if(
                    dir.records.begin()+2,dir.records.end(),
                    [](const auto& rec){return bool(rec[25]&2u);}));
                need(!rmdir || subdirs>0,"partition-offset rmdir parent child count invalid");
                const auto links=subdirs+(rmdir?1u:3u);
                if(!view.joliet) {
                    // Parent "." and (for root) ".." describe the same
                    // inode; nonroot parents also have a directory entry
                    // in their grandparent. Existing children refer back
                    // to this inode through their own ".." record.
                    update_parent_links(view,dir.records[0],links);
                    if(parent.empty())update_parent_links(view,dir.records[1],links);
                    else {
                        require_parent(grand_at,grand_bytes);
                        auto grand_records=read_dir(grand_at,grand_bytes);
                        const auto found=std::find(grand_records.begin()+2,
                                                   grand_records.end(),parent_record);
                        need(found!=grand_records.end(),
                             "partition-offset mkdir lost parent's literal record");
                        update_parent_links(view,*found,links);
                        need(dirs.emplace(grand_at,DirectoryPatch{grand_at,grand_bytes,
                            std::move(grand_records),{},{}}).second,
                            "partition-offset mkdir grandparent aliases another directory");
                    }
                    for(std::size_t i=2;i<dir.records.size();++i) {
                        const auto& rec=dir.records[i];
                        if(!(rec[25]&2u) || (rmdir && rec==removed_record))continue;
                        const auto rr=rr_read(view,rec);
                        need(!rr.symlink && !rr.relocated && !rr.child_link,
                             "partition-offset mkdir existing child is a special directory");
                        const auto old_at=(std::uint64_t(view.base)+le(rec,2))*block;
                        const auto old_bytes=std::uint64_t(le(rec,10));
                        require_parent(old_at,old_bytes);
                        auto old_records=read_dir(old_at,old_bytes);
                        update_parent_links(view,old_records[1],links);
                        need(dirs.emplace(old_at,DirectoryPatch{old_at,old_bytes,
                            std::move(old_records),{},{}}).second,
                            "partition-offset mkdir child aliases another directory");
                    }
                    parent_node.rr_dot=dir.records[0];
                }
                if(rmdir) {
                    // Leave the retired directory sectors byte-exact.
                    // They are neither zeroed nor reclaimed.
                    plan_path_tables(view,dir_at,child_at,id(removed_record),true);
                    continue;
                }
                dir.additions.push_back(record(n,new_id,view_index,nullptr,nullptr,
                                    false,n.rr?&n.rr_record:nullptr));
                auto child_dot=record(n,Bytes{0},view_index,&n,nullptr,
                                      false,n.rr?&n.rr_dot:nullptr,true);
                auto child_parent=record(n,Bytes{1},view_index,&parent_node);
                if(!view.joliet) {
                    auto px=rr_px(parent_node);
                    both(px,12,links);
                    need(child_parent.size()+px.size()<=255,
                         "partition-offset mkdir parent record is too large");
                    child_parent.insert(child_parent.end(),px.begin(),px.end());
                    child_parent[0]=static_cast<unsigned char>(child_parent.size());
                }
                Bytes child_data=std::move(child_dot);
                child_data.insert(child_data.end(),child_parent.begin(),child_parent.end());
                child_data.resize(block,0);
                need(auxiliary_writes.emplace(child_at,std::move(child_data)).second,
                     "partition-offset mkdir duplicate directory allocation");
                expected_directory_regions.emplace_back(child_at,block);
                plan_path_tables(view,dir_at,child_at,new_id);
            } else {
                n.lba=static_cast<std::uint32_t>(at/block-view.base);
                n.size=bytes;
                dir.additions.push_back(record(n,new_id,view.joliet?1u:0u,
                                    nullptr,nullptr,false,view.joliet?nullptr:&n.rr_record));
                expected_payloads[vi].emplace_back(at,bytes);
                expected_records[vi].push_back({at,bytes,0,dir_at,dir_bytes});
            }
        }
        if(mkdir)new_directories.insert(key);
        else if(rmdir)need(removed_paths.insert(key).second,
                          "duplicate partition-offset directory deletion");
        else patches.push_back({key,change.source,at,bytes});
    }
    // Preserve the relative ordering of surviving original records.
    // Deleted payloads remain byte-identical, never reused by this edit.
    const Image::OffsetIdentifierLess less;
    for(auto& [at,dir]:dirs) {
        (void)at;
        edit_tick(progress);
        for(const auto& removal:dir.removals) {
            const auto found=std::find(dir.records.begin()+2,dir.records.end(),removal);
            need(found!=dir.records.end(),"partition-offset deletion lost planned record");
            dir.records.erase(found);
        }
        for(auto& addition:dir.additions) {
            const auto name=id(addition);
            const auto pos=std::find_if(dir.records.begin()+2,dir.records.end(),
                [&](const Bytes& existing){return less(name,id(existing));});
            dir.records.insert(pos,std::move(addition));
        }
    }
    const auto packed_size=[&](const DirectoryPatch& dir) {
        std::uint64_t bytes=0;
        for(const auto& rec:dir.records) {
            if(bytes%block+rec.size()>block)bytes=(bytes/block+1)*block;
            bytes+=rec.size();
            need(bytes<=64ull*1024*1024,"partition-offset directory exceeds size budget");
        }
        return (bytes+block-1)/block*block;
    };
    struct Growth {
        std::uint64_t old_bytes{},at{},bytes{};
    };
    std::map<std::uint64_t,Growth> growth;
    for(const auto& [at,dir]:dirs) {
        const auto required=packed_size(dir);
        if(required<=dir.bytes)continue;
        // The first relocation profile handles add-only F5. Do not
        // combine it with F7/rmdir path-table topology changes yet.
        need(new_directories.empty() && removed_paths.empty() &&
             auxiliary_writes.empty(),
             "partition-offset directory growth requires an add-only F5 batch");
        const auto destination=allocate_partition_offset_tail(image,tail,required,progress);
        need(growth.emplace(at,Growth{dir.bytes,destination,required}).second &&
             std::erase(expected_directory_regions,std::make_pair(at,dir.bytes))==1,
             "partition-offset directory relocation ownership is ambiguous");
        expected_directory_regions.emplace_back(destination,required);
    }
    if(!growth.empty()) {
        // The original Image parser already cross-proved each mandatory
        // and optional L/M path table against its directory graph. Use
        // that proof to locate every reference in each individual view,
        // including a root PVD/SVD record and Joliet's self-parent quirk.
        std::map<std::uint64_t,std::uint64_t> old_dirs;
        for(const auto& [at,bytes]:image.offset_directory_regions) {
            const auto [it,inserted]=old_dirs.emplace(at,bytes);
            need(inserted || it->second==bytes,
                 "partition-offset relocation conflicting directory lengths");
        }
        std::set<std::uint64_t> accounted;
        for(std::size_t vi=0;vi<views.size();++vi) {
            edit_tick(progress);
            const auto& view=views[vi];
            const auto& vd=*view.vd;
            const auto table_bytes=le(vd,132);
            const auto table_at=(std::uint64_t(view.base)+le(vd,140))*block;
            const auto table=image.read(table_at,table_bytes);
            const auto walk_table=[&](const Bytes& data,bool big,const auto& visit) {
                const auto get=[&](std::size_t at) {
                    if(!big)return le(data,at);
                    need(at+4<=data.size(),"partition-offset relocation truncated path-table LBA");
                    std::uint32_t v=0;
                    for(unsigned i=0;i<4;++i)v=(v<<8)|data[at+i];
                    return v;
                };
                for(std::size_t pos=0;pos<table_bytes;) {
                    need(table_bytes-pos>=8 && data[pos],
                         "partition-offset relocation invalid path-table record");
                    const auto n=std::size_t(data[pos]);
                    const auto length=8+n+n%2;
                    need(length<=table_bytes-pos,
                         "partition-offset relocation truncated path-table record");
                    visit(pos,(std::uint64_t(view.base)+get(pos+2))*block);
                    pos+=length;
                }
            };
            std::vector<std::uint64_t> members;
            std::set<std::uint64_t> moved;
            walk_table(table,false,[&](std::size_t,std::uint64_t at) {
                need(old_dirs.contains(at),"partition-offset relocation unknown directory");
                members.push_back(at);
                if(growth.contains(at)) {
                    need(accounted.insert(at).second && moved.insert(at).second,
                         "partition-offset relocation directory is shared by views");
                }
            });
            if(moved.empty())continue;
            const auto new_lba=[&](const Growth& g) {
                need(g.at/block>=view.base && g.at/block-view.base<=0xffffffffull,
                     "partition-offset relocated directory LBA invalid");
                return static_cast<std::uint32_t>(g.at/block-view.base);
            };
            // Change directory record references only, retaining the
            // complete identifier, timestamp and System Use bytes.
            const auto fix_records=[&](std::vector<Bytes>& records) {
                bool changed=false;
                for(auto& rec:records) {
                    if(!(rec[25]&2u))continue;
                    const auto at=(std::uint64_t(view.base)+le(rec,2))*block;
                    if(!moved.contains(at))continue;
                    const auto& g=growth.at(at);
                    need(le(rec,10)==g.old_bytes,
                         "partition-offset relocation directory reference size differs");
                    both(rec,2,new_lba(g));
                    both(rec,10,static_cast<std::uint32_t>(g.bytes));
                    changed=true;
                }
                return changed;
            };
            for(const auto at:members) {
                edit_tick(progress);
                const auto bytes=old_dirs.at(at);
                auto it=dirs.find(at);
                if(it!=dirs.end()) {
                    need(it->second.bytes==bytes,
                         "partition-offset relocation directory size differs");
                    (void)fix_records(it->second.records);
                } else {
                    auto records=read_dir(at,bytes);
                    if(!fix_records(records))continue;
                    require_parent(at,bytes);
                    need(dirs.emplace(at,DirectoryPatch{at,bytes,
                        std::move(records),{},{}}).second,
                        "partition-offset relocation duplicate reference patch");
                }
            }
            // Every path table retains its size, ordering and parent
            // numbers. Only the location fields of moved directories
            // change, in that table's own byte order and LBA base.
            const auto padded=(std::uint64_t(table_bytes)+block-1)/block*block;
            for(const std::size_t field:{140u,144u,148u,152u}) {
                const bool big=field>=148;
                std::uint32_t lba=0;
                if(big)for(unsigned i=0;i<4;++i)lba=(lba<<8)|vd[field+i];
                else lba=le(vd,field);
                if(!lba)continue;
                const auto at=(std::uint64_t(view.base)+lba)*block;
                unsigned owners=0;
                for(const auto& [begin,len]:image.iso_auxiliary_regions) {
                    if(!intersect(at,padded,begin,len))continue;
                    need(begin==at && len==padded,
                         "partition-offset relocation path table overlaps auxiliary data");
                    ++owners;
                }
                need(owners==1,"partition-offset relocation path table ownership ambiguous");
                for(const auto* ranges:{&image.offset_directory_regions,
                                       &image.boot_regions,&image.hybrid_protected_regions})
                    for(const auto& [begin,len]:*ranges)
                        need(!intersect(at,padded,begin,len),
                             "partition-offset relocation path table overlaps protected data");
                for(const auto& payloads:image.offset_payload_views)
                    for(const auto& [begin,len]:payloads)
                        need(!intersect(at,padded,begin,len),
                             "partition-offset relocation path table overlaps payload");
                auto data=image.read(at,static_cast<std::size_t>(padded));
                std::set<std::uint64_t> found;
                walk_table(data,big,[&](std::size_t pos,std::uint64_t physical) {
                    if(!moved.contains(physical))return;
                    need(found.insert(physical).second,
                         "partition-offset relocation duplicate path-table reference");
                    put(data,pos+2,new_lba(growth.at(physical)),4,big);
                });
                need(found==moved &&
                     auxiliary_writes.emplace(at,std::move(data)).second,
                     "partition-offset relocation incomplete path-table references");
            }
            const auto root_at=(std::uint64_t(view.base)+le(vd,158))*block;
            if(moved.contains(root_at)) {
                auto& descriptors=view.base?expected_offset_descriptors:expected_descriptors;
                const auto descriptor=std::find_if(descriptors.begin(),descriptors.end(),
                    [&](const auto& entry){return entry.second[0]==(view.joliet?2u:1u);});
                need(descriptor!=descriptors.end(),"partition-offset relocated root descriptor missing");
                const auto field_at=std::uint64_t(descriptor->first)*block+158;
                unsigned owners=0;
                for(const auto& [begin,len]:image.iso_auxiliary_regions) {
                    if(!intersect(field_at,16,begin,len))continue;
                    need(begin==16ull*block && len>=19ull*block,
                         "partition-offset relocated root overlaps auxiliary data");
                    ++owners;
                }
                need(owners==1,"partition-offset relocated root ownership ambiguous");
                for(const auto* ranges:{&image.offset_directory_regions,
                                       &image.hybrid_protected_regions,&image.boot_regions})
                    for(const auto& [begin,len]:*ranges)
                        need(!intersect(field_at,16,begin,len),
                             "partition-offset relocated root overlaps protected data");
                for(const auto& payloads:image.offset_payload_views)
                    for(const auto& [begin,len]:payloads)
                        need(!intersect(field_at,16,begin,len),
                             "partition-offset relocated root overlaps payload");
                const auto& g=growth.at(root_at);
                need(le(vd,166)==g.old_bytes,"partition-offset original root length differs");
                both(descriptor->second,158,new_lba(g));
                both(descriptor->second,166,static_cast<std::uint32_t>(g.bytes));
                Bytes field(descriptor->second.begin()+158,descriptor->second.begin()+174);
                need(auxiliary_writes.emplace(field_at,std::move(field)).second,
                     "partition-offset duplicate relocated root update");
            }
            // Existing and newly inserted file records have identical
            // payload mappings; only their parent allocation may move.
            for(auto& rec:expected_records[vi]) {
                if(!moved.contains(rec.parent_at))continue;
                const auto& g=growth.at(rec.parent_at);
                need(rec.parent_bytes==g.old_bytes,
                     "partition-offset relocated file parent length differs");
                rec.parent_at=g.at;rec.parent_bytes=g.bytes;
            }
        }
        need(accounted.size()==growth.size(),
             "partition-offset relocation directory missing from all views");
    }
    std::map<std::uint64_t,Bytes> directory_writes;
    for(auto& [at,dir]:dirs) {
        edit_tick(progress);
        const auto moved=growth.find(at);
        const auto destination=moved==growth.end()?at:moved->second.at;
        const auto capacity=moved==growth.end()?dir.bytes:moved->second.bytes;
        Bytes out;
        for(const auto& rec:dir.records) {
            if(out.size()%block+rec.size()>block)
                out.resize((out.size()/block+1)*block);
            need(out.size()<=capacity && rec.size()<=capacity-out.size(),
                 "partition-offset directory exceeds planned capacity");
            out.insert(out.end(),rec.begin(),rec.end());
        }
        out.resize(static_cast<std::size_t>(capacity),0);
        need(directory_writes.emplace(destination,std::move(out)).second,
             "partition-offset directory write allocation is not unique");
    }
    const auto final_size=tail?std::max(image.size,tail->second):image.size;
    if(final_size>image.size) {
        merge_partition_offset_growth(image,final_size,auxiliary_writes);
        update_partition_offset_volume_sizes(expected_descriptors,0,final_size);
        update_partition_offset_volume_sizes(expected_offset_descriptors,
                                              image.offset_partition_blocks,final_size);
    }
    std::vector<OpticalOverlay> overlays;
    for(const auto& [at,data]:directory_writes)
        overlays.push_back({at,data.size(),nullptr,std::span<const unsigned char>(data)});
    for(const auto& [at,data]:auxiliary_writes)
        overlays.push_back({at,data.size(),nullptr,std::span<const unsigned char>(data)});
    for(const auto& patch:patches)
        overlays.push_back({patch.at,patch.bytes,&patch.source,{}});
    std::sort(overlays.begin(),overlays.end(),
        [](const auto& a,const auto& b){return a.at<b.at;});
    std::uint64_t end=0;
    for(const auto& overlay:overlays) {
        need(overlay.at>=end && overlay.at<=final_size &&
             overlay.bytes<=final_size-overlay.at,
             "partition-offset creation overlapping mutations");
        end=overlay.at+overlay.bytes;
    }
    EditTransaction tx(path);
    auto output=prepare_iso_stage(tx,path,image.file,image.size,progress);
    if(final_size>image.size) {
        output.seekp(static_cast<std::streamoff>(final_size-1));
        output.put(0);
        need(bool(output),"cannot extend staged partition-offset ISO");
    }
    for(const auto& overlay:overlays) {
        edit_tick(progress);
        output.seekp(static_cast<std::streamoff>(overlay.at));
        need(bool(output),"partition-offset creation seek failed");
        if(overlay.source) {
            std::ifstream input(*overlay.source,std::ios::binary);
            need(bool(input),"partition-offset creation source unavailable");
            copy_bytes(input,output,overlay.bytes,progress);
            need(input.peek()==std::char_traits<char>::eof() && !input.bad(),
                 "partition-offset creation source grew or became unreadable");
        } else {
            output.write(reinterpret_cast<const char*>(overlay.field.data()),
                         static_cast<std::streamsize>(overlay.field.size()));
            need(bool(output),"partition-offset creation metadata write failed");
        }
    }
    output.flush();need(bool(output),"partition-offset creation flush failed");
    output.close();image.file.close();
    {
        Image verified(tx.output,true);
        auto actual_directories=verified.offset_directory_regions;
        std::sort(actual_directories.begin(),actual_directories.end());
        std::sort(expected_directory_regions.begin(),expected_directory_regions.end());
        auto actual_auxiliary=verified.iso_auxiliary_regions;
        std::sort(actual_auxiliary.begin(),actual_auxiliary.end());
        std::sort(expected_auxiliary_regions.begin(),expected_auxiliary_regions.end());
        need(verified.size==final_size && verified.descriptors==expected_descriptors &&
             verified.offset_descriptors==expected_offset_descriptors &&
             verified.offset_partition_blocks==image.offset_partition_blocks &&
             verified.offset_partition_end==(final_size>image.size?final_size:image.offset_partition_end) &&
             actual_directories==expected_directory_regions &&
             actual_auxiliary==expected_auxiliary_regions &&
             verified.hybrid_protected_regions==image.hybrid_protected_regions &&
             verified.boot_entries==image.boot_entries &&
             verified.boot_lbas==image.boot_lbas &&
             verified.boot_regions==image.boot_regions &&
             verified.boot_regions_bounded && !verified.udf_bridge,
             "partition-offset creation changed boot or namespace geometry");
        need(verified.offset_payload_views.size()==4 && verified.offset_file_records.size()==4,
             "partition-offset creation lost namespace views");
        const auto mappings=[](const auto& records) {
            std::vector<std::array<std::uint64_t,4>> result;
            for(const auto& rec:records)
                result.push_back({rec.data_at,rec.data_bytes,rec.parent_at,rec.parent_bytes});
            std::sort(result.begin(),result.end());
            return result;
        };
        for(std::size_t vi=0;vi<4;++vi) {
            auto actual=verified.offset_payload_views[vi];
            auto& expected=expected_payloads[vi];
            std::sort(actual.begin(),actual.end());std::sort(expected.begin(),expected.end());
            need(actual==expected &&
                 mappings(verified.offset_file_records[vi])==mappings(expected_records[vi]),
                 "partition-offset creation physical mapping differs from plan");
        }
        const Disc independent(tx.output);
        need(independent.format()=="Rock Ridge" &&
             removed_paths.size()<=original.items().size() &&
             independent.items().size()==original.items().size()-removed_paths.size()+
                 patches.size()+new_directories.size(),
             "partition-offset edited visible namespace differs");
        std::map<std::string,const Item*> actual;
        for(const auto& item:independent.items())
            need(actual.emplace(item.path,&item).second,
                 "partition-offset creation duplicate visible path");
        for(const auto& old:original.items()) {
            const auto it=actual.find(old.path);
            if(removed_paths.contains(old.path)) {
                need(it==actual.end(),"partition-offset deleted file remains visible");
                continue;
            }
            need(it!=actual.end(),"partition-offset edit lost original path");
            const auto& item=*it->second;
            need(item.directory==old.directory && item.size==old.size &&
                 item.attributes==old.attributes && item.dos_time==old.dos_time &&
                 item.extents.size()==old.extents.size() &&
                 item.inline_data==old.inline_data && item.direct_source==old.direct_source,
                 "partition-offset creation modified original entry");
            for(std::size_t j=0;j<old.extents.size();++j)
                need(item.extents[j].offset==old.extents[j].offset &&
                     item.extents[j].length==old.extents[j].length &&
                     item.extents[j].sparse==old.extents[j].sparse,
                     "partition-offset creation moved an original payload");
        }
        for(const auto& key:new_directories) {
            const auto it=actual.find(key);
            need(it!=actual.end() && it->second->directory && !it->second->size,
                 "partition-offset mkdir new directory readback differs");
            const auto prefix=key+"/";
            need(std::none_of(independent.items().begin(),independent.items().end(),
                [&](const auto& item){return item.path.starts_with(prefix);}),
                "partition-offset mkdir new directory is not empty");
        }
        for(const auto& patch:patches) {
            const auto it=actual.find(patch.path);
            need(it!=actual.end() && !it->second->directory &&
                 it->second->size==patch.bytes && it->second->extents.size()==1 &&
                 it->second->extents[0].offset==patch.at &&
                 it->second->extents[0].length==patch.bytes &&
                 !it->second->extents[0].sparse,
                 "partition-offset creation new file readback differs");
        }
    }
    verify_optical_overlay(path,tx.output,image.size,overlays,progress,final_size);
    tx.commit(progress);
}

// A non-UDF ISO with a real MBR cannot use the append/rebuild path without
// risking a desynchronized partition/boot map. Only equal-length edits to
// already named, non-shared ISO file extents are allowed here.
bool edit_iso_equal_length(
    const std::filesystem::path& path,Image& image,
    const std::vector<ArchiveChange>& changes,const EditProgress& progress) {
    const bool hybrid=image.hybrid_system_area;
    need(!image.udf_bridge && (hybrid || !image.iso_system_use),
         "equal-length replacement requires a validated non-UDF ISO image");
    need(image.boot_regions_bounded,
         "hybrid ISO has unbounded El Torito boot resources");
    need(!changes.empty(),"hybrid ISO has no replacement files");
    // A Rock Ridge WCX path is an RRIP NM name, not necessarily the ISO
    // primary alias (nor the Joliet name). Resolve that path through the
    // independent reader and match its exactly bounded physical extent
    // against a single parsed primary ISO file. All RRIP/PX/NM/CE bytes
    // remain immutable; F5 can replace existing same-size file content.
    // The separately proved partition-offset profile can also resize
    // literal length fields without relocating or creating records.
    // Growth is confined to proven zero padding in the last owned block.
    // Only the recognized SUSP case needs the independent Rock Ridge
    // namespace reader. Plain ISO/Joliet already has a validated tree.
    std::unique_ptr<Disc> rr_disc;
    if(image.iso_system_use)rr_disc=std::make_unique<Disc>(path);
    const bool rock_ridge=rr_disc && rr_disc->format()=="Rock Ridge";
    need(!image.iso_system_use || rock_ridge,
         "hybrid ISO has unrecognized SUSP metadata; only recognized "
         "Rock Ridge supports verified same-size replacement");
    std::vector<BridgePatch> patches;
    // Plain nonbootable ISO/Joliet can shrink. The separately validated
    // partition-offset profile can shrink or grow into zero padding of
    // its last allocated sector, without changing allocation or addresses.
    // Update only both-endian size fields, leaving any retired tail intact.
    std::map<std::uint64_t,Bytes> length_fields;
    struct ShrunkEntry {
        std::string path;
        std::uint64_t at,bytes;
    };
    std::vector<ShrunkEntry> shrunk;
    // Old physical start -> new physical start and logical length.
    std::map<std::uint64_t,std::pair<std::uint64_t,std::uint64_t>> offset_resizes;
    std::optional<std::pair<std::uint64_t,std::uint64_t>> offset_tail;
    // Unsupported plain ISO layouts retain the established append writer.
    // Hybrid layouts must preserve their existing strict refusal behavior.
    // This catch covers preflight ONLY, never an attempted stage or commit.
    try {
    std::vector<const Node*> nodes{image.root.get()};
    for(std::size_t i=0;i<nodes.size();++i) {
        for(const auto& child:nodes[i]->children)nodes.push_back(child.get());
        need(nodes.size()<=200000,"hybrid ISO has too many directory entries");
    }
    // Reuse one sorted extent index for multiple replacements. If the
    // bounded index cannot include every range, retain exhaustive checks.
    OpticalExtentIndex<Node> extents;
    bool indexed=changes.size()>1;
    if(indexed) {
        for(std::size_t i=0;i<nodes.size() && indexed;++i) {
            if((i&1023u)==0)edit_tick(progress);
            const auto* owner=nodes[i];
            if(!owner->size)continue;
            each_extent(*owner,[&](auto at,auto bytes){
                if(indexed)indexed=extents.add(at,bytes,owner);
            });
        }
        if(indexed)extents.finish();
    }
    const auto verify_owner=[&](std::uint64_t at,std::uint64_t bytes,
                                const Node* excluded,const char* message) {
        if(indexed) {
            need(!extents.overlaps_except(at,bytes,excluded),message);
            return;
        }
        for(const auto* other:nodes) {
            if(other==excluded || !other->size)continue;
            each_extent(*other,[&](auto begin,auto length){
                need(!intersect(at,bytes,begin,length),message);
            });
        }
    };
    const auto allocate_offset_tail=[&](std::uint64_t bytes) {
        return allocate_partition_offset_tail(image,offset_tail,bytes,progress);
    };
    for(const auto& change:changes) {
        edit_tick(progress);
        need(!change.remove && !change.directory,
             image.offset_partition_blocks ?
             "partition-offset ISO requires a four-view directory writer for creation or deletion" :
             "hybrid ISO supports only equal-length file replacement");
        const auto key=edit_path(change.path);
        const Node* node=nullptr;
        if(rock_ridge) {
            const Item* selected=nullptr;
            for(const auto& item:rr_disc->items()) {
                if(item.path!=key)continue;
                need(!selected,"ambiguous Rock Ridge file path");
                selected=&item;
            }
            need(selected, image.offset_partition_blocks ?
                 "partition-offset ISO new file requires a four-view directory writer" :
                 "Rock Ridge target does not exist in the visible namespace");
            need(!selected->directory && selected->size>0 &&
                 selected->inline_data.empty() &&
                 selected->direct_source.empty() &&
                 selected->extents.size()==1 &&
                 !selected->extents[0].sparse &&
                 selected->extents[0].offset%block==0 &&
                 selected->extents[0].length==selected->size,
                 "Rock Ridge replacement requires a single physical "
                 "extent for an existing regular file");
            std::size_t exact_matches=0;
            for(const Node* candidate:nodes) {
                if(candidate->directory || !candidate->size)continue;
                if(std::uint64_t(candidate->lba)*block==
                       selected->extents[0].offset &&
                   candidate->size==selected->size) {
                    node=candidate;
                    ++exact_matches;
                }
            }
            need(exact_matches==1,
                 "Rock Ridge file extent is missing or ambiguously "
                 "shared in the primary ISO namespace");
        } else {
            node=image.root.get();
            std::istringstream parts(key);
            std::string component;
            while(node && std::getline(parts,component,'/')) {
                const auto it=std::find_if(
                    node->children.begin(),node->children.end(),
                    [&](const auto& child){
                        return child->logical==component;
                    });
                node=it==node->children.end()?nullptr:it->get();
            }
        }
        need(node && !node->directory && node->size>0 &&
             node->sections.size()==1 &&
             node->sections.front().length==node->size &&
             node->sections.front().lba==node->lba,
             "hybrid payload patch requires one nonempty physical extent");
        need(std::filesystem::is_regular_file(
                 std::filesystem::symlink_status(change.source)),
             "hybrid replacement must be a regular non-symlink file");
        const auto replacement_size=std::filesystem::file_size(change.source);
        const bool plain_shrink=!hybrid && !image.iso_system_use &&
            image.boot_entries.empty() && image.boot_descriptor_lbas.empty() &&
            image.primary_volume_blocks==image.declared_volume_blocks &&
            (!image.joliet || image.supplementary_volume_blocks==image.declared_volume_blocks);
        const auto offset=std::uint64_t(node->lba)*block;
        const auto bytes=std::uint64_t(node->size);
        const auto rounded=(bytes+block-1)/block*block;
        const bool offset_resize=image.offset_partition_blocks &&
            replacement_size>0 && replacement_size!=bytes &&
            replacement_size<=iso_max_section;
        const bool relocate=offset_resize && replacement_size>rounded;
        const bool shrink=plain_shrink &&
            replacement_size>0 && replacement_size<bytes;
        need(replacement_size==bytes || shrink || offset_resize,
             "replacement requires equal length, supported shrink or bounded partition-offset growth");
        // Every protected-range and owner check must cover the largest
        // of old and new lengths. Otherwise a malicious image could
        // alias another extent in the newly claimed bytes.
        const auto span=relocate?bytes:std::max(bytes,replacement_size);
        const auto volume=std::uint64_t(image.declared_volume_blocks)*block;
        need(offset>=16ull*block && offset<=volume && span<=volume-offset,
             "hybrid ISO target lies outside the declared volume");
        if(offset_resize && !relocate && replacement_size>bytes) {
            need(replacement_size-bytes<block,
                 "partition-offset growth would allocate a new sector");
            // Each proven volume ends on a block boundary. The old file
            // starts at a block boundary and already owns its final block.
            // Only zero padding can be exposed; a previously retired
            // nonzero tail, hidden data or an occupied region is refused.
            const auto tail=image.read(offset+bytes,
                static_cast<std::size_t>(replacement_size-bytes));
            need(std::all_of(tail.begin(),tail.end(),[](auto c){return c==0;}),
                 "partition-offset growth requires zero padding");
        }
        if(!hybrid)
            need(offset>=std::uint64_t(image.terminator_lba+1)*block,
                 "plain ISO payload overlaps volume descriptor area");
        protect_boot(*node,image.boot_lbas);
        // The selected extent must have exactly one owner in EACH view.
        for(const auto& view:image.offset_payload_views) {
            unsigned owners=0;
            for(const auto& [at,length]:view) {
                if(!intersect(offset,span,at,length))continue;
                need(at==offset && length==bytes,
                     "partition-offset replacement overlaps another payload extent");
                ++owners;
            }
            need(owners==1,
                 "partition-offset replacement has missing or shared namespace ownership");
        }
        for(const auto& [start,length]:image.hybrid_protected_regions)
            need(!intersect(offset,span,start,length),
                 "hybrid replacement overlaps a protected MBR/GPT partition or table");
        for(const auto& [start,length]:image.iso_auxiliary_regions)
            need(!intersect(offset,span,start,length),
                 "hybrid replacement overlaps auxiliary metadata");
        for(const auto& [start,length]:image.offset_directory_regions)
            need(!intersect(offset,span,start,length),
                 "partition-offset replacement overlaps a directory");
        for(const auto& [start,length]:image.joliet_regions)
            need((offset==start && bytes==length) ||
                 !intersect(offset,span,start,length),
                 "hybrid replacement overlaps an independent Joliet extent");
        for(const auto& [start,length]:image.joliet_directory_regions)
            need(!intersect(offset,span,start,length),
                 "replacement overlaps a Joliet directory");
        for(const auto& [start,length]:image.boot_regions)
            need(!intersect(offset,span,start,length),
                 "hybrid replacement overlaps an El Torito resource");
        for(const auto lba:image.boot_descriptor_lbas)
            need(!intersect(offset,span,std::uint64_t(lba)*block,block),
                 "hybrid replacement overlaps a boot descriptor");
        for(const auto& [lba,descriptor]:image.descriptors) {
            need(!intersect(offset,span,std::uint64_t(lba)*block,block),
                 "hybrid replacement overlaps an ISO volume descriptor");
            const auto table=le(descriptor,132);
            if(!table)continue;
            // ECMA-119 stores L path-table locations little-endian at
            // 140/144, but M locations big-endian at 148/152. Reading
            // the M table as LE can invent a huge LBA and falsely reject
            // a valid hybrid image.
            const auto be32=[&](std::size_t at) {
                need(at+4<=descriptor.size(),"truncated ISO path-table LBA");
                return (std::uint32_t(descriptor[at])<<24) |
                       (std::uint32_t(descriptor[at+1])<<16) |
                       (std::uint32_t(descriptor[at+2])<<8) |
                        std::uint32_t(descriptor[at+3]);
            };
            need(le(descriptor,140) && be32(148),
                 "hybrid ISO has missing path-table locations");
            const auto padded=(std::uint64_t(table)+block-1)/block*block;
            for(const std::size_t at:{140u,144u,148u,152u}) {
                const auto address=(at==140u || at==144u)?
                    le(descriptor,at):be32(at);
                if(!address)continue;
                const auto begin=std::uint64_t(address)*block;
                need(begin<=image.size && padded<=image.size-begin,
                     "hybrid ISO path table exceeds image size");
                need(!intersect(offset,span,begin,padded),
                     "hybrid replacement overlaps a path table");
            }
        }
        for(std::uint32_t lba=16;lba<64;++lba) {
            const auto descriptor=image.read(std::uint64_t(lba)*block,7);
            if(descriptor[0]==255) {
                need(!intersect(offset,span,std::uint64_t(lba)*block,block),
                     "hybrid replacement overlaps ISO terminator");
                break;
            }
        }
        verify_owner(offset,span,node,
                     "hybrid replacement overlaps another ISO entry or alias");
        const auto patch_at=relocate?allocate_offset_tail(replacement_size):offset;
        for(const auto& previous:patches)
            need(!intersect(patch_at,replacement_size,previous.at,previous.bytes),
                 "hybrid batch contains overlapping replacements");
        if(offset_resize) {
            // The proof independently located each literal directory
            // record. Verify every size field belongs only to its own
            // parent, with no payload, boot or auxiliary metadata aliases.
            need(image.offset_file_records.size()==(image.joliet?4u:2u),
                 "missing partition-offset directory record views");
            for(std::size_t view_index=0;view_index<image.offset_file_records.size();++view_index) {
                const auto& view=image.offset_file_records[view_index];
                const Image::OffsetRecord* owner=nullptr;
                for(const auto& rec:view) {
                    if(rec.data_at!=offset || rec.data_bytes!=bytes)continue;
                    need(!owner,"partition-offset size field has shared payload");
                    owner=&rec;
                }
                need(owner,"partition-offset size field has no record");
                const auto field=owner->length_at-(relocate?8u:0u);
                const std::uint64_t field_bytes=relocate?16u:8u;
                need(field>=16ull*block && field>=owner->parent_at &&
                     field-owner->parent_at<=owner->parent_bytes &&
                     field_bytes<=owner->parent_bytes-(field-owner->parent_at),
                     "partition-offset size field lies outside its parent");
                unsigned parents=0;
                for(const auto& [at,len]:image.offset_directory_regions) {
                    if(!intersect(field,field_bytes,at,len))continue;
                    need(at==owner->parent_at && len==owner->parent_bytes,
                         "partition-offset size field overlaps another directory");
                    ++parents;
                }
                need(parents==1,"partition-offset size field has ambiguous directory ownership");
                const auto exclude=[&](const auto& ranges,const char* reason) {
                    for(const auto& [at,len]:ranges)
                        need(!intersect(field,field_bytes,at,len),reason);
                };
                exclude(image.iso_auxiliary_regions,
                        "partition-offset size field overlaps auxiliary metadata");
                exclude(image.hybrid_protected_regions,
                        "partition-offset size field overlaps an independent partition");
                exclude(image.boot_regions,
                        "partition-offset size field overlaps a boot resource");
                for(const auto& ranges:image.offset_payload_views)
                    exclude(ranges,"partition-offset size field overlaps file payload");
                need(!intersect(field,field_bytes,offset,span) &&
                     !intersect(field,field_bytes,patch_at,replacement_size),
                     "partition-offset record overlaps resized payload");
                for(const auto lba:image.boot_descriptor_lbas)
                    need(!intersect(field,field_bytes,std::uint64_t(lba)*block,block),
                         "partition-offset record overlaps boot descriptor");
                Bytes old(static_cast<std::size_t>(field_bytes));
                Bytes updated(static_cast<std::size_t>(field_bytes));
                if(relocate) {
                    // validate_partition_offset appends absolute then
                    // relative views, first Primary and then Joliet.
                    const auto base=view_index%2?image.offset_partition_blocks:0u;
                    need(offset/block>=base && patch_at/block>=base,
                         "partition-offset relocation has an invalid LBA base");
                    both(old,0,static_cast<std::uint32_t>(offset/block-base));
                    both(updated,0,static_cast<std::uint32_t>(patch_at/block-base));
                }
                const auto length_pos=relocate?8u:0u;
                both(old,length_pos,static_cast<std::uint32_t>(bytes));
                both(updated,length_pos,static_cast<std::uint32_t>(replacement_size));
                need(image.read(field,static_cast<std::size_t>(field_bytes))==old,
                     "partition-offset record disagrees with the original extent");
                need(length_fields.emplace(field,std::move(updated)).second,
                     "duplicate partition-offset directory field");
            }
            need(offset_resizes.emplace(offset,std::make_pair(patch_at,replacement_size)).second,
                 "duplicate partition-offset resize extent");
        } else if(shrink) {
            const auto plan_length=[&](bool joliet) {
                const auto& rec=joliet?node->joliet_record:node->record;
                const auto at=joliet?node->joliet_record_at:node->record_at;
                const auto& parent=joliet?node->parent->joliet_record:node->parent->record;
                need(at && rec.size()>=34 && parent.size()>=34,
                     "missing existing ISO size field");
                const auto start=std::uint64_t(le(parent,2))*block;
                const auto length=std::uint64_t(le(parent,10));
                need(at>=start && at-start<=length && rec.size()<=length-(at-start) &&
                     rec.size()<=block-at%block &&
                     image.read(at,rec.size())==rec,
                     "ISO size field is outside its verified directory record");
                // Reject malformed layouts where a metadata field aliases
                // another visible file, path table, or unrelated directory.
                const auto field=at+10;
                need(field>=std::uint64_t(image.terminator_lba+1)*block &&
                     field<=volume && 8<=volume-field,
                     "ISO size field overlaps descriptor area");
                verify_owner(field,8,joliet?nullptr:node->parent,
                             "ISO size field overlaps another primary extent");
                unsigned matching_joliet_parent=0;
                for(const auto& [begin,len]:image.joliet_regions) {
                    if(!intersect(field,8,begin,len))continue;
                    need(joliet && begin==start && len==length,
                         "ISO size field overlaps another Joliet extent");
                    ++matching_joliet_parent;
                }
                need(!joliet || matching_joliet_parent==1,
                     "Joliet size field has ambiguous directory ownership");
                for(const auto& [begin,len]:image.iso_auxiliary_regions)
                    need(!intersect(field,8,begin,len),
                         "ISO size field overlaps auxiliary metadata");
                for(const auto& [lba,descriptor]:image.descriptors) {
                    (void)lba;
                    const auto table=le(descriptor,132);
                    if(!table)continue;
                    for(const std::size_t q:{140u,144u,148u,152u}) {
                        const auto table_lba=q<148u?le(descriptor,q):
                            ((std::uint32_t(descriptor[q])<<24)|
                             (std::uint32_t(descriptor[q+1])<<16)|
                             (std::uint32_t(descriptor[q+2])<<8)|descriptor[q+3]);
                        if(!table_lba)continue;
                        need(!intersect(field,8,std::uint64_t(table_lba)*block,
                             (std::uint64_t(table)+block-1)/block*block),
                             "ISO size field overlaps a path table");
                    }
                }
                Bytes updated(8);
                both(updated,0,static_cast<std::uint32_t>(replacement_size));
                need(length_fields.emplace(at+10,std::move(updated)).second,
                     "duplicate ISO size field");
            };
            need(node->parent!=nullptr,"ISO shrink requires a parent directory");
            plan_length(false);
            if(image.joliet)plan_length(true);
            shrunk.push_back({key,offset,replacement_size});
        }
        patches.push_back({key,change.source,patch_at,replacement_size});
    }
    } catch(const EditUnsupported&) {
        if(hybrid)throw;
        return false;
    }
    std::sort(patches.begin(),patches.end(),
        [](const auto& lhs,const auto& rhs){return lhs.at<rhs.at;});
    // Build one ordered physical write plan, including any strictly
    // validated terminal-partition growth and all directory fields.
    const auto final_size=offset_tail?std::max(image.size,offset_tail->second):image.size;
    auto expected_descriptors=image.descriptors;
    auto expected_offset_descriptors=image.offset_descriptors;
    if(final_size>image.size) {
        merge_partition_offset_growth(image,final_size,length_fields);
        update_partition_offset_volume_sizes(expected_descriptors,0,final_size);
        update_partition_offset_volume_sizes(expected_offset_descriptors,
                                              image.offset_partition_blocks,final_size);
    }
    struct Mutation {
        std::uint64_t at,bytes;
        const BridgePatch* payload;
        const Bytes* field;
    };
    std::vector<Mutation> writes;
    writes.reserve(patches.size()+length_fields.size());
    for(const auto& patch:patches)
        writes.push_back({patch.at,patch.bytes,&patch,nullptr});
    for(const auto& [at,field]:length_fields)
        writes.push_back({at,field.size(),nullptr,&field});
    std::sort(writes.begin(),writes.end(),
        [](const auto& lhs,const auto& rhs){return lhs.at<rhs.at;});
    std::uint64_t previous_end=0;
    for(const auto& mutation:writes) {
        need(previous_end<=mutation.at && mutation.at<=final_size &&
             mutation.bytes<=final_size-mutation.at,
             "overlapping or out-of-bounds staged ISO mutations");
        previous_end=mutation.at+mutation.bytes;
    }

    EditTransaction tx(path);
    edit_tick(progress);
    tx.assert_source_unchanged();
    const bool cloned=!image_stage_clone_disabled("ISO_WCX_ISO_FORCE_BUFFERED_STAGE") &&
                      try_clone_image_stage(path,tx.output,image.size);
    edit_tick(progress);
    auto mode=std::ios::in|std::ios::out|std::ios::binary;
    if(!cloned)mode|=std::ios::trunc;
    std::fstream out(tx.output,mode);
    need(bool(out),"cannot create private ISO extent stage");
    if(cloned && final_size>image.size) {
        out.seekp(static_cast<std::streamoff>(final_size-1));
        out.put(0);
        need(bool(out),"cannot extend cloned partition-offset ISO");
    }
    // A single reusable buffer serves both unchanged data and new files.
    // Buffered staging never copies old data which will be overwritten.
    // Clone staging still patches just the authorized byte ranges.
    constexpr std::uint64_t chunk=4u*1024u*1024u;
    std::vector<char> data(static_cast<std::size_t>(
        std::min<std::uint64_t>(image.size,chunk)));
    const auto transfer=[&](std::istream& input,std::uint64_t bytes) {
        while(bytes) {
            edit_tick(progress);
            const auto n=static_cast<std::streamsize>(
                std::min<std::uint64_t>(bytes,data.size()));
            input.read(data.data(),n);
            need(input.gcount()==n && bool(input),"ISO staging source shortened");
            out.write(data.data(),n);
            need(bool(out),"ISO extent stage write failed");
            bytes-=static_cast<std::uint64_t>(n);
        }
    };
    const auto copy_gap=[&](std::uint64_t at,std::uint64_t bytes) {
        if(!bytes)return;
        if(at<image.size) {
            const auto original_bytes=std::min(bytes,image.size-at);
            image.file.clear();
            image.file.seekg(static_cast<std::streamoff>(at));
            need(bool(image.file),"cannot seek original ISO gap");
            transfer(image.file,original_bytes);
            bytes-=original_bytes;
        }
        if(bytes) {
            std::fill(data.begin(),data.end(),0);
            while(bytes) {
                edit_tick(progress);
                const auto count=static_cast<std::streamsize>(
                    std::min<std::uint64_t>(bytes,data.size()));
                out.write(data.data(),count);
                need(bool(out),"cannot write partition-offset expansion padding");
                bytes-=static_cast<std::uint64_t>(count);
            }
        }
    };
    std::uint64_t cursor=0;
    for(const auto& mutation:writes) {
        edit_tick(progress);
        if(cloned) {
            out.clear();out.seekp(static_cast<std::streamoff>(mutation.at));
            need(bool(out),"cannot seek cloned ISO extent");
        } else {
            copy_gap(cursor,mutation.at-cursor);
        }
        if(mutation.payload) {
            std::ifstream input(mutation.payload->source,std::ios::binary);
            need(bool(input),"cannot open ISO replacement source");
            transfer(input,mutation.bytes);
            need(input.peek()==std::char_traits<char>::eof(),
                 "ISO replacement source grew during F5");
        } else {
            write(out,*mutation.field);
        }
        cursor=mutation.at+mutation.bytes;
    }
    if(!cloned)copy_gap(cursor,final_size-cursor);
    tx.assert_source_unchanged();
    out.flush();need(bool(out),"cannot flush staged hybrid ISO");
    out.close();image.file.close();
    {
        Image verified(tx.output,true);
        // Both relative and absolute readers must reconstruct the exact
        // same record positions, directories and payload starts, with
        // only the planned length changes. Overlay verification below
        // separately compares every unchanged byte of the image.
        auto expected_payloads=image.offset_payload_views;
        auto expected_records=image.offset_file_records;
        for(auto& view:expected_payloads)
            for(auto& [at,len]:view)
                if(const auto it=offset_resizes.find(at);it!=offset_resizes.end()) {
                    at=it->second.first;
                    len=it->second.second;
                }
        for(auto& view:expected_records)
            for(auto& rec:view)
                if(const auto it=offset_resizes.find(rec.data_at);it!=offset_resizes.end()) {
                    rec.data_at=it->second.first;
                    rec.data_bytes=it->second.second;
                }
        need(verified.hybrid_system_area==hybrid && !verified.udf_bridge &&
             verified.gpt_hybrid==image.gpt_hybrid &&
             verified.hybrid_protected_regions==image.hybrid_protected_regions &&
             verified.size==final_size &&
             verified.descriptors==expected_descriptors &&
             verified.offset_descriptors==expected_offset_descriptors &&
             verified.offset_partition_blocks==image.offset_partition_blocks &&
             verified.offset_partition_end==(final_size>image.size?final_size:image.offset_partition_end) &&
             verified.offset_payload_views==expected_payloads &&
             verified.offset_file_records==expected_records &&
             verified.offset_directory_regions==image.offset_directory_regions &&
             verified.boot_descriptor_lbas==image.boot_descriptor_lbas &&
             verified.boot_lbas==image.boot_lbas &&
             verified.boot_entries==image.boot_entries &&
             verified.boot_regions==image.boot_regions,
             "staged hybrid ISO metadata or El Torito references changed");
        if(!shrunk.empty()) {
            // Confirm both namespaces were paired by the strict parser,
            // with the same physical start and the requested shorter size.
            for(const auto& expected:shrunk) {
                const Node* found=verified.root.get();
                std::istringstream parts(expected.path);
                std::string component;
                while(found && std::getline(parts,component,'/')) {
                    auto it=std::find_if(found->children.begin(),found->children.end(),
                        [&](const auto& child){return child->logical==component;});
                    found=it==found->children.end()?nullptr:it->get();
                }
                need(found && !found->directory && found->size==expected.bytes &&
                     found->sections.size()==1 &&
                     std::uint64_t(found->sections[0].lba)*block==expected.at,
                     "staged ISO shorter extent differs from plan");
            }
        }
        for(const auto& [at,field]:length_fields)
            need(verified.read(at,field.size())==field,
                 "staged ISO directory size field differs from plan");
        if(rock_ridge) {
            const Disc independent(tx.output);
            need(independent.format()=="Rock Ridge" &&
                 independent.items().size()==rr_disc->items().size(),
                 "staged hybrid ISO lost Rock Ridge file structure");
            for(const auto& patch:patches) {
                auto it=std::find_if(independent.items().begin(),
                    independent.items().end(),[&](const Item& entry) {
                        return entry.path==patch.path && !entry.directory;
                    });
                need(it!=independent.items().end() &&
                     it->size==patch.bytes &&
                     it->extents.size()==1 &&
                     !it->extents[0].sparse &&
                     it->extents[0].offset==patch.at,
                     "Rock Ridge staged extent or namespace changed");
            }
        }
    }
    // Read back every byte in physical order: original gaps, literal size
    // fields and replacement payloads. Keep independent parsing above and
    // all transaction source identity and commit checks unchanged.
    std::vector<OpticalOverlay> overlays;
    overlays.reserve(writes.size());
    for(const auto& mutation:writes)
        overlays.push_back({mutation.at,mutation.bytes,
            mutation.payload ? &mutation.payload->source : nullptr,
            mutation.field ? std::span<const unsigned char>(*mutation.field) :
                             std::span<const unsigned char>{}});
    verify_optical_overlay(path,tx.output,image.size,overlays,progress,final_size);
    tx.commit(progress);
    return true;
}

void edit_iso_udf_bridge_equal_length(
    const std::filesystem::path& path,Image& iso,
    const std::vector<ArchiveChange>& changes,const EditProgress& progress) {
    need(iso.udf_bridge,"not an ISO/UDF bridge");
    // Payload-only edits are allowed in bootable bridges only if every
    // El Torito boot entry has a bounded data span. We do not regenerate or
    // relocate the catalog, boot images or any UDF descriptors.
    need(iso.boot_regions_bounded,
         "El Torito boot image has no bounded sector count; editing refused");
    const Disc udf(path);
    need(udf.format()=="UDF","UDF filesystem could not be validated");
    std::map<std::string,const Item*> udf_files;
    for(const auto& item:udf.items())
        if(!item.directory)
            need(udf_files.emplace(item.path,&item).second,
                 "duplicate UDF bridge path");

    std::vector<Node*> iso_nodes{iso.root.get()};
    for(std::size_t i=0;i<iso_nodes.size();++i)
        for(const auto& child:iso_nodes[i]->children)
            iso_nodes.push_back(child.get());

    std::vector<BridgePatch> patches;
    patches.reserve(changes.size());
    for(const auto& change:changes) {
        edit_tick(progress);
        need(!change.remove && !change.directory,
             "ISO/UDF Bridge supports equal-length replacement only");
        const auto key=edit_path(change.path);
        Node* node=iso.root.get();
        std::istringstream parts(key);
        std::string component;
        while(node && std::getline(parts,component,'/')) {
            auto it=std::find_if(node->children.begin(),node->children.end(),
                [&](const auto& candidate){return candidate->logical==component;});
            node=it==node->children.end()?nullptr:it->get();
        }
        need(!node || (!node->directory && node->size>0),
             "bridge target maps to an ISO directory");
        const auto it=udf_files.find(key);
        need(it!=udf_files.end(),"file missing from UDF bridge namespace");
        const auto& entry=*it->second;
        need(entry.size>0 && entry.inline_data.empty() &&
             entry.direct_source.empty() &&
             entry.extents.size()==1 && !entry.extents[0].sparse,
             "bridge payload requires a single nonembedded, nonsparse UDF extent");
        const auto offset=entry.extents[0].offset;
        need(offset>=257ull*block && entry.extents[0].length==entry.size &&
             offset<=iso.size && entry.size<=iso.size-offset,
             "UDF file extent is not a bounded standalone payload");
        if(node) {
            need(node->sections.size()==1 &&
                 std::uint64_t(node->sections.front().lba)*block==offset &&
                 node->sections.front().length==entry.size &&
                 node->size==entry.size,
                 "ISO and UDF aliases disagree about file extent");
            protect_boot(*node,iso.boot_lbas);
        }
        need(std::filesystem::is_regular_file(
                 std::filesystem::symlink_status(change.source)),
             "replacement must be a regular file, not a link");
        need(std::filesystem::file_size(change.source)==entry.size,
             "bridge replacement must have exactly the original file size");
        // A payload-only edit must not overlap any El Torito boot range,
        // descriptor, ISO9660 directory, or UDF VDS/anchor.
        need(offset>=256ull*block,
             "replacement overlaps ISO/VRS/reserved optical descriptors");
        for(const auto& [start,length]:iso.boot_regions)
            need(!intersect(offset,entry.size,start,length),
                 "replacement intersects El Torito boot image or catalog");
        for(const auto& [start,length]:iso.udf_metadata_regions)
            need(!intersect(offset,entry.size,start,length),
                 "replacement intersects UDF anchor or descriptor sequence");
        for(const auto& [start,length]:iso.hybrid_protected_regions)
            need(!intersect(offset,entry.size,start,length),
                 "bridge replacement intersects protected MBR/GPT metadata or partition");
        for(const auto& [start,length]:iso.iso_auxiliary_regions)
            need(!intersect(offset,entry.size,start,length),
                 "bridge replacement intersects ISO path table or SUSP metadata");
        for(const auto& [start,length]:iso.joliet_regions)
            need((offset==start && entry.size==length) ||
                 !intersect(offset,entry.size,start,length),
                 "bridge replacement intersects independent Joliet extent");
        for(const auto* other:iso_nodes) {
            if(other==node || other->size==0)continue;
            each_extent(*other,[&](auto start,auto length) {
                need(!intersect(offset,entry.size,start,length),
                     "bridge file overlaps ISO directory, boot image or other entry");
            });
        }
        for(const auto& other:udf.items()) {
            if(other.path==key)continue;
            for(const auto& extent:other.extents)
                if(!extent.sparse)
                    need(!intersect(offset,entry.size,
                                    extent.offset,extent.length),
                         "bridge file shares an extent with another UDF entry");
        }
        for(const auto& previous:patches)
            need(!intersect(offset,entry.size,previous.at,previous.bytes),
                 "overlapping or repeated bridge file replacements");
        patches.push_back({key,change.source,offset,entry.size});
    }
    need(!patches.empty(),"empty ISO/UDF Bridge replacement list");

    // Sort and revalidate the authorized physical plan before any staging.
    // A buffered stage writes original gaps and new payloads exactly once;
    // a successful COW clone needs only the authorized payload writes.
    std::sort(patches.begin(),patches.end(),[](const auto& a,const auto& b){
        return a.at<b.at;
    });
    std::uint64_t end=0;
    for(const auto& patch:patches) {
        need(patch.bytes && end<=patch.at && patch.at<=iso.size &&
             patch.bytes<=iso.size-patch.at,"invalid bridge patch plan");
        end=patch.at+patch.bytes;
    }
    EditTransaction tx(path);
    edit_tick(progress);
    tx.assert_source_unchanged();
    const bool cloned=!image_stage_clone_disabled("ISO_WCX_ISO_FORCE_BUFFERED_STAGE") &&
                      try_clone_image_stage(path,tx.output,iso.size);
    edit_tick(progress);
    auto mode=std::ios::in|std::ios::out|std::ios::binary;
    if(!cloned)mode|=std::ios::trunc;
    std::fstream out(tx.output,mode);
    need(bool(out),"cannot create private ISO/UDF bridge stage");
    constexpr std::uint64_t max_chunk=4u*1024u*1024u;
    std::vector<char> chunk(static_cast<std::size_t>(std::min(iso.size,max_chunk)));
    const auto transfer=[&](std::istream& input,std::uint64_t remaining) {
        while(remaining) {
            edit_tick(progress);
            const auto n=static_cast<std::streamsize>(
                std::min<std::uint64_t>(remaining,chunk.size()));
            input.read(chunk.data(),n);
            need(bool(input) && input.gcount()==n,
                 "source shortened during bridge staging");
            out.write(chunk.data(),n);
            need(bool(out),"cannot write staged ISO/UDF bridge");
            remaining-=static_cast<std::uint64_t>(n);
        }
    };
    const auto gap=[&](std::uint64_t at,std::uint64_t bytes) {
        if(!bytes)return;
        iso.file.clear();
        iso.file.seekg(static_cast<std::streamoff>(at));
        need(bool(iso.file),"cannot seek original bridge extent");
        transfer(iso.file,bytes);
    };
    std::uint64_t cursor=0;
    for(const auto& patch:patches) {
        edit_tick(progress);
        if(cloned) {
            out.clear();
            out.seekp(static_cast<std::streamoff>(patch.at));
            need(bool(out),"cannot seek staged bridge extent");
        } else gap(cursor,patch.at-cursor);
        std::ifstream source(patch.source,std::ios::binary);
        need(bool(source),"cannot open bridge replacement data");
        transfer(source,patch.bytes);
        need(source.peek()==std::char_traits<char>::eof() && !source.bad(),
             "bridge replacement source grew or became unreadable");
        cursor=patch.at+patch.bytes;
    }
    if(!cloned)gap(cursor,iso.size-cursor);
    tx.assert_source_unchanged();
    out.flush();
    need(bool(out),"staged bridge flush failed");
    out.close();
    iso.file.close();

    // Independently reparse both namespaces in the staged image and
    // confirm that the requested files retain their original physical map.
    {
        Image primary(tx.output,true);
        need(primary.udf_bridge && primary.size==iso.size &&
             primary.gpt_hybrid==iso.gpt_hybrid &&
             primary.hybrid_protected_regions==iso.hybrid_protected_regions,
             "staged image lost its ISO/UDF bridge or partition descriptors");
        const Disc checked(tx.output);
        need(checked.format()=="UDF","staged UDF could not be validated");
        for(const auto& item:patches) {
            const auto v=std::find_if(checked.items().begin(),checked.items().end(),
                [&](const Item& entry) {
                    return !entry.directory && entry.path==item.path;
                });
            need(v!=checked.items().end() && v->size==item.bytes &&
                 v->inline_data.empty() && v->extents.size()==1 &&
                 !v->extents[0].sparse && v->extents[0].length==item.bytes &&
                 v->extents[0].offset==item.at,
                 "staged UDF bridge file map changed");
        }
    }
    // One complete forward pass also compares the protected MBR/GPT,
    // ISO/Joliet, UDF and El Torito bytes, including trailing sectors.
    std::vector<OpticalOverlay> overlays;
    overlays.reserve(patches.size());
    for(const auto& patch:patches)
        overlays.push_back({patch.at,patch.bytes,&patch.source,{}});
    verify_optical_overlay(path,tx.output,iso.size,overlays,progress);
    tx.commit(progress);
}
// Native Universal Optical Edit Guard.  ISO9660/Joliet and boot data are
// immutable while a UDF Type-1 writer modifies FIDs/FE/bitmap/LVID.
// A single staged-image validator handles create, delete and resize.
void protect_iso_udf_stage(const std::filesystem::path& original,
                           const std::filesystem::path& staged,
                           const Image& before,const EditProgress& progress,
                           const MbrGrowthPlan* mbr_growth=nullptr,
                           const GptGrowthPlan* gpt_growth=nullptr,
                           const EditProtectedRanges* fixed_payloads=nullptr) {
    need(!fixed_payloads || (!mbr_growth && !gpt_growth && before.iso_system_use),
         "fixed RRIP payload exception requires unchanged optical geometry");
    const auto permitted=[&](std::uint64_t at,std::uint64_t bytes) {
        return fixed_payloads &&
            std::find(fixed_payloads->begin(),fixed_payloads->end(),
                      std::pair{at,bytes})!=fixed_payloads->end();
    };
    need(before.udf_bridge && before.boot_regions_bounded,
         "bootable ISO/UDF validation needs bounded boot extents");
    const auto stage_size=std::filesystem::file_size(staged);
    const bool mastering=stage_size>before.size;
    need(!before.hybrid_system_area || stage_size==before.size ||
         (mastering && mbr_growth && !before.gpt_hybrid &&
          mbr_growth->physical_size==stage_size) ||
         (mastering && gpt_growth && before.gpt_hybrid &&
          gpt_growth->physical_size==stage_size),
         "partitioned ISO/UDF transaction has unplanned physical growth");
    need(std::filesystem::file_size(original)==before.size &&
         stage_size>=before.size,
         "ISO/UDF image size changed during UDF edit");
    Image after(staged,true,false,before.udf_bridge && before.iso_system_use &&
                                      before.has_multi_extent);
    auto expected_regions=before.hybrid_protected_regions;
    if(gpt_growth) {
        for(auto& [at,length]:expected_regions) {
            if(at==before.size-512 && length==512)
                at=gpt_growth->new_header;
            else if(at==gpt_growth->old_backup &&
                    length==gpt_growth->entries.size())
                at=gpt_growth->new_table;
        }
        need(after.read(0,512)==gpt_growth->mbr &&
             after.read(512,512)==gpt_growth->primary &&
             after.read(gpt_growth->new_table,gpt_growth->entries.size())==
                 gpt_growth->entries &&
             after.read(gpt_growth->new_header,512)==gpt_growth->backup,
             "GPT/UDF staged partition metadata differs from growth plan");
        const auto old=after.read(gpt_growth->old_backup,
                         static_cast<std::size_t>(before.size-gpt_growth->old_backup));
        need(std::all_of(old.begin(),old.end(),[](auto c){return c==0;}),
             "obsolete GPT/UDF backup was not cleared");
    }
    need(after.udf_bridge && after.boot_regions_bounded &&
         after.size==stage_size &&
         after.descriptors==before.descriptors &&
         after.boot_regions==before.boot_regions &&
         after.boot_lbas==before.boot_lbas &&
         after.hybrid_system_area==before.hybrid_system_area &&
         after.gpt_hybrid==before.gpt_hybrid &&
         after.hybrid_protected_regions==expected_regions &&
         after.gpt_first_usable==before.gpt_first_usable &&
         after.gpt_last_usable==(gpt_growth?gpt_growth->new_table/512-1:
                                 before.gpt_last_usable),
         "ISO/Joliet, partition geometry or El Torito changed in UDF staging");

    // Compare all visible ISO namespace metadata before bytes are committed.
    // UDF-only files are intentionally absent from these trees.
    auto tree_same=[&](auto&& self,const Node& first,const Node& second)->bool {
        if(first.name!=second.name || first.logical!=second.logical ||
           first.identifier!=second.identifier ||
           first.joliet_identifier!=second.joliet_identifier ||
           first.directory!=second.directory ||
           first.lba!=second.lba || first.size!=second.size ||
           first.sections!=second.sections ||
           first.record!=second.record ||
           first.children.size()!=second.children.size())
            return false;
        for(std::size_t i=0;i<first.children.size();++i)
            if(!self(self,*first.children[i],*second.children[i]))
                return false;
        return true;
    };
    need(tree_same(tree_same,*before.root,*after.root),
         "ISO9660 namespace changed during UDF-only editing");
    OpticalEditGuard guard(before.size);
    if(gpt_growth) {
        need(mastering,"GPT/UDF geometry changes require append mastering");
        guard.protect(1024,256ull*block-1024);
    } else if(mbr_growth) {
        need(mastering && after.read(0,512)==mbr_growth->mbr,
             "MBR/UDF staged header differs from growth plan");
        guard.protect(512,256ull*block-512);
    } else guard.protect(0,256ull*block); // ISO PVD, VRS, boot/system area
    for(const auto& [start,length]:before.hybrid_protected_regions) {
        if(gpt_growth &&
           ((start==512 && length==512) ||
            (start==before.size-512 && length==512) ||
            (start==gpt_growth->old_backup &&
             length==gpt_growth->entries.size())))continue;
        guard.protect(start,length);
    }
    for(const auto& [start,length]:before.boot_regions)
        guard.protect(start,length);
    for(const auto& [start,length]:before.udf_metadata_regions) {
        // Only anchor sectors may change during append mastering. The old
        // main/reserve descriptor sequences remain byte-for-byte intact.
        if(mastering && length==block &&
           before.udf_anchor_lbas.count(start/block))continue;
        guard.protect(start,length);
    }
    if(mastering) {
        // A previous physical-end anchor is no longer a discovery
        // candidate after another append. Verify it directly at its
        // original LBA rather than requiring the parser to rediscover it.
        const auto primary=after.read(256ull*block,block);
        auto verify_anchor=[&](std::uint64_t lba) {
            const auto anchor=after.read(lba*block,block);
            unsigned checksum=0;
            for(std::size_t p=0;p<16;++p)if(p!=4)checksum+=anchor[p];
            need(le(anchor,0,2)==2 && le(anchor,12)==lba &&
                 static_cast<unsigned char>(checksum)==anchor[4] &&
                 std::equal(anchor.begin()+16,anchor.end(),primary.begin()+16) &&
                 le(anchor,8,2)==le(primary,8,2) &&
                 le(anchor,10,2)==le(primary,10,2),
                 "UDF mastering anchor copies disagree");
        };
        for(const auto at:before.udf_anchor_lbas)verify_anchor(at);
        if(!gpt_growth)verify_anchor(stage_size/block-1);
        verify_anchor(stage_size/block-257);
        need((gpt_growth || after.udf_anchor_lbas.count(stage_size/block-1)!=0) &&
             after.udf_anchor_lbas.count(stage_size/block-257)!=0,
             "UDF mastering lost new end anchors");
    }
    for(const auto& [start,length]:before.joliet_regions)
        if(!permitted(start,length))guard.protect(start,length);
    for(const auto& [start,length]:before.joliet_directory_regions)
        guard.protect(start,length);
    for(const auto& [start,length]:before.iso_auxiliary_regions)
        guard.protect(start,length);
    std::vector<const Node*> nodes{before.root.get()};
    for(std::size_t at=0;at<nodes.size();++at) {
        const auto* node=nodes[at];
        each_extent(*node,[&](auto start,auto length) {
            if(length && (node->directory || !permitted(start,length)))
                guard.protect(start,length);
        });
        for(const auto& child:node->children)
            nodes.push_back(child.get());
        need(nodes.size()<=200000,"ISO namespace exceeds validation limit");
    }
    // The common verifier coalesces protected spans and checks every byte
    // after staged UDF metadata/payload verification, before atomic commit.
    if(mastering)guard.verify_appended(original,staged,progress);
    else guard.verify(original,staged,progress);
}
// Sector-local ISO directory deletion. ECMA-119 treats a zero-length
// record as padding to the NEXT sector, not a deleted-entry marker.
// Compact surviving records within each affected sector, never across
// a sector boundary. The directory LBAs, sizes and path tables stay fixed.
struct SharedIsoDeleteSector {
    Bytes original;
    std::vector<std::pair<std::size_t,std::size_t>> removed;
};
using SharedIsoDeleteSectors=std::map<std::uint64_t,SharedIsoDeleteSector>;

void plan_shared_iso_delete(Image& image,const Node& node,bool joliet,
                            SharedIsoDeleteSectors& sectors) {
    const auto* parent=node.parent;
    need(parent && parent->directory,"shared ISO deletion lacks parent directory");
    const auto& record=joliet?node.joliet_record:node.record;
    const auto& directory=joliet?parent->joliet_record:parent->record;
    const auto at=joliet?node.joliet_record_at:node.record_at;
    need(directory.size()>=34 && record.size()>=34 &&
         record[0]==record.size(),"invalid shared ISO delete record");
    const auto start=std::uint64_t(le(directory,2))*block;
    const auto length=std::uint64_t(le(directory,10));
    need(at>=start && at-start<length &&
         record.size()<=length-(at-start),"shared ISO record outside parent");
    const auto sector=at/block*block;
    const auto span=static_cast<std::size_t>(
        std::min<std::uint64_t>(block,length-(sector-start)));
    const auto offset=static_cast<std::size_t>(at-sector);
    need(offset<=span && record.size()<=span-offset,
         "shared ISO delete record crosses a sector");
    auto& patch=sectors[sector];
    if(patch.original.empty())patch.original=image.read(sector,span);
    need(patch.original.size()==span &&
         std::equal(record.begin(),record.end(),patch.original.begin()+
                    static_cast<std::ptrdiff_t>(offset)),
         "shared ISO delete record differs from parent sector");
    // Confirm this is an actual record boundary, and that sector padding
    // contains no hidden vendor metadata that compaction would move.
    bool matched=false;
    std::size_t p=0;
    while(p<span && patch.original[p]) {
        const auto n=std::size_t(patch.original[p]);
        need(n>=34 && n<=span-p,"invalid ISO directory sector");
        if(p==offset)matched=n==record.size();
        p+=n;
    }
    need(matched && std::all_of(patch.original.begin()+
             static_cast<std::ptrdiff_t>(p),patch.original.end(),
             [](auto c){return c==0;}),"invalid or nonzero ISO directory padding");
    for(const auto& [begin,bytes]:patch.removed)
        need(!intersect(begin,bytes,offset,record.size()),
             "duplicate or overlapping shared ISO deletion record");
    patch.removed.emplace_back(offset,record.size());
}

// UDF verifies its replacement first. Verify the unmodified ISO view,
// then retarget its exact existing file records, not its directory tree.
// The sequential writer checks the complete old prefix independently.
// Unlike ROM mastering, a clean VAT transaction ends in a VAT ICB,
// not an AVDP. Do not require or manufacture ROM end anchors here.
void validate_vat_bridge_envelope(const std::filesystem::path& staged,
                                   const Image& image,bool mbr=false) {
    Image after(staged,true);
    need(after.udf_bridge && after.hybrid_system_area==mbr &&
         image.hybrid_system_area==mbr && !after.gpt_hybrid && !image.gpt_hybrid &&
         after.hybrid_protected_regions==image.hybrid_protected_regions &&
         after.boot_regions_bounded && after.size>image.size &&
         after.descriptors==image.descriptors &&
         after.boot_regions==image.boot_regions &&
         after.boot_entries==image.boot_entries &&
         after.boot_lbas==image.boot_lbas &&
         after.boot_descriptor_lbas==image.boot_descriptor_lbas,
         "staged VAT bridge changed ISO/El Torito geometry");
}
GptGrowthPlan plan_vat_gpt_bridge(Image& image,const EditProtectedRanges& immutable);
void validate_vat_gpt_bridge(const std::filesystem::path& staged,
                             const Image& before,GptGrowthPlan plan,bool remastered=false);

// Fixed-size partitioned authoring has two independent guards: the
// original optical envelope before ISO coordination, and this final
// check after all approved ISO directory/descriptor writes.
void verify_fixed_partition_envelope(const std::filesystem::path& original,
        const std::filesystem::path& staged,const Image& before,
        const Image& after,const EditProgress& progress) {
    need(after.size==before.size &&
         after.hybrid_system_area==before.hybrid_system_area &&
         after.gpt_hybrid==before.gpt_hybrid &&
         after.gpt_first_usable==before.gpt_first_usable &&
         after.gpt_last_usable==before.gpt_last_usable &&
         after.hybrid_protected_regions==before.hybrid_protected_regions,
         "fixed writable bridge changed partition geometry");
    if(!before.hybrid_system_area)return;
    OpticalEditGuard envelope(before.size);
    envelope.protect(0,16ull*block);
    for(const auto& [at,length]:before.hybrid_protected_regions)
        envelope.protect(at,length);
    envelope.verify(original,staged,progress);
}
void coordinate_shared_bridge_stage(
        const std::filesystem::path& path,const std::filesystem::path& staged,
        const Image& image,const std::map<std::string,const Node*>& targets,
        const CoordinatedIsoUpdate& plan,
        const SharedIsoDeleteSectors& deletion_sectors,
        const EditProgress& progress,
        const MbrGrowthPlan* mbr_growth=nullptr,
        const GptGrowthPlan* gpt_growth=nullptr,
        bool sequential_vat=false) {
    if(sequential_vat) {
        need(!mbr_growth && image.hybrid_system_area==(gpt_growth!=nullptr) &&
             image.gpt_hybrid==(gpt_growth!=nullptr),
             "unsupported sequential shared-file envelope");
        if(gpt_growth)validate_vat_gpt_bridge(staged,image,*gpt_growth);
        else validate_vat_bridge_envelope(staged,image);
    } else protect_iso_udf_stage(path,staged,image,progress,mbr_growth,gpt_growth);
    const auto size=std::filesystem::file_size(staged);
    const bool fixed=plan.type1_fixed_shared_existing;
    need(!fixed || plan.type1_fixed_partitioned==image.hybrid_system_area,
         "fixed shared existing partition envelope authorization differs");
    need(size%block==0 && size/block<0xffffffffu &&
         (fixed?(size==image.size && !sequential_vat &&
                 !mbr_growth && !gpt_growth &&
                 plan.shared_additions.empty() && plan.shared_directories.empty()):
                size>image.size),
         "shared ISO/UDF stage has unplanned physical size");
    const auto volume_blocks=gpt_growth?
        (sequential_vat?size/block-gpt_growth->trailer_blocks:gpt_growth->logical_blocks):
        size/block;
    const auto payload_limit=(fixed?std::uint64_t(image.joliet?
        std::min(image.primary_volume_blocks,image.supplementary_volume_blocks):
        image.primary_volume_blocks):volume_blocks)*block;
    std::map<const Node*,FileSection> sections;
    std::set<const Node*> deleted;
    {
        const Disc udf(staged);
        need(udf.format()=="UDF","cannot read staged coordinated UDF");
        for(const auto& [key,node]:targets) {
            const auto item=std::find_if(udf.items().begin(),udf.items().end(),
                [&](const Item& v){return v.path==key && !v.directory;});
            if(plan.shared_deletions.count(key)) {
                need(item==udf.items().end(),"shared deleted file is still in UDF");
                deleted.insert(node);
                continue;
            }
            need(item!=udf.items().end() && item->size>0 &&
                 item->size<=0xffffffffull && item->inline_data.empty() &&
                 !item->extents.empty(),
                 "staged shared UDF file lacks an ISO-compatible extent");
            const auto start=item->extents.front().offset;
            need(start>=(fixed?257ull*block:image.size) && start%block==0 &&
                 start<=payload_limit && item->size<=payload_limit-start,
                 "shared replacement is outside the authorized optical data area");
            auto next=start;
            for(const auto& extent:item->extents) {
                need(!extent.sparse && extent.offset==next &&
                     extent.length<=start+item->size-next,
                     "shared replacement is not contiguous");
                next+=extent.length;
            }
            need(next-start==item->size,"shared replacement size mismatch");
            sections.emplace(node,FileSection{
                static_cast<std::uint32_t>(start/block),
                static_cast<std::uint32_t>(item->size)});
        }
    }
    std::fstream out(staged,std::ios::binary|std::ios::in|std::ios::out);
    need(bool(out),"cannot open coordinated ISO stage");
    auto patch=[&](std::uint64_t at,Bytes old,Bytes replacement) {
        edit_tick(progress);
        need(old.size()==replacement.size() &&
             std::find(plan.metadata_writes.begin(),plan.metadata_writes.end(),
                std::pair<std::uint64_t,std::uint64_t>{at,old.size()})!=
                     plan.metadata_writes.end(),"unplanned shared ISO metadata write");
        Bytes actual(old.size());
        out.clear();out.seekg(static_cast<std::streamoff>(at));
        out.read(reinterpret_cast<char*>(actual.data()),
                 static_cast<std::streamsize>(actual.size()));
        need(bool(out) && actual==old,"ISO field changed during UDF staging");
        out.clear();out.seekp(static_cast<std::streamoff>(at));
        write(out,replacement);
    };
    auto updated_record=[&](Bytes record,const Node& node) {
        const auto found=sections.find(&node);
        if(found!=sections.end() && !record.empty()) {
            both(record,2,found->second.lba);
            both(record,10,found->second.length);
        }
        return record;
    };
    std::map<std::uint64_t,Bytes> compacted;
    for(const auto& [sector,entry]:deletion_sectors)
        compacted.emplace(sector,entry.original);
    for(const auto& [node,section]:sections) {
        (void)section;
        auto patch_record=[&](std::uint64_t at,const Bytes& record) {
            auto updated=updated_record(record,*node);
            const auto sector=at/block*block;
            auto found=compacted.find(sector);
            if(found!=compacted.end()) {
                auto& data=found->second;
                const auto offset=static_cast<std::size_t>(at-sector)+2;
                need(offset<=data.size() && 16<=data.size()-offset &&
                     std::equal(record.begin()+2,record.begin()+18,
                                data.begin()+static_cast<std::ptrdiff_t>(offset)),
                     "shared replacement conflicts with directory compaction");
                std::copy(updated.begin()+2,updated.begin()+18,
                          data.begin()+static_cast<std::ptrdiff_t>(offset));
            } else patch(at+2,Bytes(record.begin()+2,record.begin()+18),
                              Bytes(updated.begin()+2,updated.begin()+18));
        };
        patch_record(node->record_at,node->record);
        if(image.joliet)patch_record(node->joliet_record_at,node->joliet_record);
    }
    for(const auto& [sector,entry]:deletion_sectors) {
        auto& data=compacted.at(sector);
        auto removed=entry.removed;
        std::sort(removed.rbegin(),removed.rend());
        for(const auto& [at,bytes]:removed) {
            need(at<=data.size() && bytes<=data.size()-at,
                 "shared ISO directory compaction exceeds sector");
            data.erase(data.begin()+static_cast<std::ptrdiff_t>(at),
                       data.begin()+static_cast<std::ptrdiff_t>(at+bytes));
            data.resize(entry.original.size(),0);
        }
        patch(sector,entry.original,std::move(data));
    }
    auto adjusted_record_at=[&](std::uint64_t at) {
        const auto sector=at/block*block;
        const auto found=deletion_sectors.find(sector);
        if(found==deletion_sectors.end())return at;
        const auto offset=at-sector;
        for(const auto& [begin,bytes]:found->second.removed)
            if(begin<offset)at-=bytes;
        return at;
    };
    auto expected=image.descriptors;
    // Fixed-size writable edits never normalize the original PVD/SVD
    // volume lengths; only the approved directory records may change.
    if(!fixed)for(auto& [lba,vd]:expected) {
        Bytes old(vd.begin()+80,vd.begin()+88);
        both(vd,80,static_cast<std::uint32_t>(volume_blocks));
        patch(std::uint64_t(lba)*block+80,std::move(old),
              Bytes(vd.begin()+80,vd.begin()+88));
    }
    out.flush();need(bool(out),"cannot flush coordinated ISO stage");out.close();
    Image checked(staged,true);
    need(checked.udf_bridge && checked.size==size &&
         checked.descriptors==expected &&
         checked.boot_regions==image.boot_regions &&
         checked.boot_entries==image.boot_entries &&
         checked.boot_lbas==image.boot_lbas &&
         checked.boot_descriptor_lbas==image.boot_descriptor_lbas,
         "coordinated ISO descriptors or boot resources changed");
    if(fixed)verify_fixed_partition_envelope(path,staged,image,checked,progress);
    if(sequential_vat && gpt_growth)
        validate_vat_gpt_bridge(staged,image,*gpt_growth,true);
    auto verify=[&](auto&& self,const Node& a,const Node& b)->void {
        const auto found=sections.find(&a);
        const auto lba=found==sections.end()?a.lba:found->second.lba;
        const auto length=found==sections.end()?a.size:found->second.length;
        auto parts=a.sections;
        if(found!=sections.end())parts={found->second};
        need(a.name==b.name && a.logical==b.logical &&
             a.directory==b.directory && lba==b.lba && length==b.size &&
             a.identifier==b.identifier && a.joliet_identifier==b.joliet_identifier &&
             adjusted_record_at(a.record_at)==b.record_at &&
             adjusted_record_at(a.joliet_record_at)==b.joliet_record_at &&
             parts==b.sections && updated_record(a.record,a)==b.record &&
             updated_record(a.joliet_record,a)==b.joliet_record,
             "coordinated ISO/Joliet namespace differs from edit plan");
        std::size_t next=0;
        for(const auto& child:a.children) {
            if(deleted.count(child.get()))continue;
            need(next<b.children.size(),"shared ISO deletion removed unrelated entry");
            self(self,*child,*b.children[next++]);
        }
        need(next==b.children.size(),"deleted ISO entry remains visible");
    };
    verify(verify,*image.root,*checked.root);
    checked.file.close();
    const Disc final_udf(staged);
    need(final_udf.format()=="UDF" &&
         (!sequential_vat || final_udf.udf_has_virtual_partition()),
         "coordinated image lost its UDF namespace");
    for(const auto& [key,node]:targets) {
        const auto item=std::find_if(final_udf.items().begin(),final_udf.items().end(),
            [&](const Item& v){return v.path==key && !v.directory;});
        if(deleted.count(node)) {
            need(item==final_udf.items().end(),"deleted UDF entry remains visible");
            continue;
        }
        const auto& section=sections.at(node);
        Node expected_file;
        expected_file.lba=section.lba;
        expected_file.size=section.length;
        expected_file.sections={section};
        need(item!=final_udf.items().end() &&
             shared_physical_mapping(*item,expected_file,true),
             "final ISO/Joliet/UDF file mapping differs");
    }
}
// A new file is mirrored only when the old ISO and UDF trees are
// demonstrably the same namespace. Boot-only or split bridges retain
// their established UDF-only creation policy.
using IsoNodeIndex=std::map<std::string,const Node*>;
IsoNodeIndex index_iso_tree(const Node& root) {
    IsoNodeIndex result;
    auto gather=[&](auto&& self,const Node& parent,const std::string& prefix)->void {
        for(const auto& child:parent.children) {
            const auto key=prefix.empty()?child->logical:prefix+"/"+child->logical;
            need(result.emplace(upper(key),child.get()).second,
                 "ambiguous ISO namespace");
            if(child->directory)self(self,*child,key);
        }
    };
    gather(gather,root,"");
    return result;
}
// Reauthor only the two ISO directory trees and their path tables in
// a dedicated append area; UDF remains the owner of the file payloads.
// Retain every old raw file record and directory attribute byte.
struct SharedTreePlan {
    std::unique_ptr<Node> root;
    std::vector<Node*> dirs;
    std::map<const Node*,std::array<std::pair<Bytes,Bytes>,2>> dots;
    std::map<std::string,Node*> added;
    std::map<std::string,Node*> replaced;
    // Independent ISO payloads have no corresponding VAT mapping.
    std::map<std::string,Node*> iso_only_payloads;
    std::uint64_t iso_payload_blocks=0;
    // Preserve independent paths on both sides of a partial bridge.
    std::map<std::string,bool> independent_udf_paths;
    std::set<std::string> independent_iso_paths;
    // Read-only Type-1 remastering with an existing multi-extent
    // mirrored file requires the same full readback proof as VAT.
    bool verify_full_udf_mapping=false;
    std::map<const Node*,std::array<Bytes,2>> fixed_original_dirs;
    FixedIsoMetadataReservation fixed_metadata;
    std::size_t removed=0;
    std::array<std::vector<Node*>,2> path_dirs;
    std::array<std::uint32_t,2> table_size{};
    std::array<std::array<std::uint32_t,2>,2> table_lba{};
};
enum class VatEditScope { iso_only,udf_only,shared };
using VatEditScopes=std::map<std::string,VatEditScope>;

// New entries inherit their namespace only from an existing directory
// or explicitly created ancestors. Never infer a scope for a new root
// name. Preserve the old single-scope routes for ordinary batches.
VatEditScopes classify_mixed_vat(const IsoNodeIndex& iso,const Disc& udf,
        const std::vector<ArchiveChange>& changes,bool boot_namespace) {
    if(changes.size()<2 || changes.size()>4096)return {};
    std::map<std::string,const Item*> ud;
    for(const auto& item:udf.items())
        if(!ud.emplace(upper(item.path),&item).second)return {};
    std::map<std::string,const ArchiveChange*> requests;
    for(const auto& c:changes) {
        const auto key=upper(edit_path(c.path));
        if(!requests.emplace(key,&c).second ||
           (boot_namespace && (key=="BOOT.IMAGES" || key.starts_with("BOOT.IMAGES/"))))
            return {};
    }
    VatEditScopes scopes;
    std::set<VatEditScope> distinct;
    for(const auto& [key,c]:requests) {
        auto ancestor=key;
        for(;;) {
            const auto a=iso.find(ancestor);
            const auto b=ud.find(ancestor);
            if(a!=iso.end() || b!=ud.end()) {
                const bool optical=a!=iso.end(),virtual_udf=b!=ud.end();
                if(optical && virtual_udf && a->second->directory!=b->second->directory)
                    return {};
                if(ancestor!=key &&
                   ((optical && !a->second->directory) ||
                    (virtual_udf && !b->second->directory)))return {};
                if(ancestor==key && virtual_udf && b->second->path!=edit_path(c->path))
                    return {};
                const auto scope=optical?(virtual_udf?VatEditScope::shared:VatEditScope::iso_only):
                                           VatEditScope::udf_only;
                scopes.emplace(key,scope);
                distinct.insert(scope);
                break;
            }
            if(ancestor==key) {
                if(c->remove)return {};
            } else {
                const auto parent=requests.find(ancestor);
                if(parent==requests.end() || parent->second->remove ||
                   !parent->second->directory)return {};
            }
            const auto slash=ancestor.rfind('/');
            if(slash==std::string::npos)return {};
            ancestor.resize(slash);
        }
    }
    return distinct.size()>1?scopes:VatEditScopes{};
}

EditProtectedRanges bridge_metadata_protected_ranges(const Image&);
EditProtectedRanges merge_vat_bridge_ranges(EditProtectedRanges,std::uint64_t);
bool vat_bridge_range_disjoint(const EditProtectedRanges&,std::uint64_t,std::uint64_t);

// Independently expand both sides against the original namespaces.
// A directory removal cannot implicitly consume another scope, even
// when that descendant is explicitly selected elsewhere in the batch.
void plan_mixed_vat_changes(const IsoNodeIndex& iso_files,
        const std::map<std::string,bool>& original_udf_paths,
        const VatEditScopes& scopes,const std::vector<ArchiveChange>& changes,
        CoordinatedIsoUpdate& plan,SharedTreePlan& tree,
        std::set<std::string>& independent_iso,
        std::map<std::string,bool>& independent_udf,
        std::set<std::string>& iso_removals,
        std::vector<ArchiveChange>& expanded,
        std::vector<ArchiveChange>& udf_changes) {
    std::map<std::string,std::string> udf_exact;
    for(const auto& [key,directory]:original_udf_paths) {
        (void)directory;
        need(udf_exact.emplace(upper(key),key).second,"ambiguous mixed VAT UDF name");
    }
    auto original_scope=[&](const std::string& folded) {
        const bool optical=iso_files.count(folded)!=0,udf=udf_exact.count(folded)!=0;
        need(optical || udf,"mixed VAT target missing from original namespaces");
        return optical?(udf?VatEditScope::shared:VatEditScope::iso_only):VatEditScope::udf_only;
    };
    std::map<std::string,ArchiveChange> iso_deleted;
    auto remove_iso=[&](const std::string& folded,VatEditScope scope) {
        need(original_scope(folded)==scope,
             "mixed VAT directory removal crosses namespace ownership");
        const auto* n=iso_files.at(folded);
        const auto key=scope==VatEditScope::shared?udf_exact.at(folded):folded;
        iso_deleted.emplace(folded,ArchiveChange{key,{},true,n->directory});
        need(iso_deleted.size()<=200000,"mixed VAT ISO deletion exceeds namespace limit");
        if(scope==VatEditScope::iso_only)iso_removals.insert(folded);
    };
    auto remove_udf=[&](const std::string& key,VatEditScope scope) {
        need(original_scope(upper(key))==scope,
             "mixed VAT directory removal crosses namespace ownership");
        plan.vat_tree_deletions.insert(key);
        need(plan.vat_tree_deletions.size()<=200000,"mixed VAT UDF deletion exceeds namespace limit");
    };
    for(const auto& change:changes) {
        auto c=change;
        c.path=edit_path(c.path);
        const auto key=upper(c.path);
        const auto scope=scopes.at(key);
        const bool optical=scope!=VatEditScope::udf_only;
        const bool virtual_udf=scope!=VatEditScope::iso_only;
        const auto a=iso_files.find(key);
        const auto b=udf_exact.find(key);
        const bool exists=a!=iso_files.end() || b!=udf_exact.end();
        if(exists) {
            need(original_scope(key)==scope &&
                 (!virtual_udf || (b!=udf_exact.end() && b->second==c.path)),
                 "mixed VAT request differs from original namespace");
            const bool directory=optical?a->second->directory:original_udf_paths.at(c.path);
            need(c.remove?(!c.directory || directory):(!directory && !c.directory),
                 "mixed VAT request has incompatible target type");
        } else need(!c.remove,"mixed VAT deletion target does not exist");
        if(virtual_udf) {
            udf_changes.push_back(c);
            if(scope==VatEditScope::udf_only) {
                auto& set=c.remove?plan.vat_private_deletions:
                    (exists?plan.vat_private_replacements:
                     (c.directory?plan.vat_private_directories:plan.vat_private_additions));
                need(set.insert(c.path).second,"duplicate private UDF request");
            } else if(c.remove)plan.shared_deletions.insert(c.path);
        }
        if(c.remove) {
            const auto prefix=key+"/";
            if(optical) {
                remove_iso(key,scope);
                if(a->second->directory)
                    for(auto it=iso_files.lower_bound(prefix);
                        it!=iso_files.end() && it->first.starts_with(prefix);++it)
                        remove_iso(it->first,scope);
            }
            if(virtual_udf) {
                remove_udf(c.path,scope);
                if(original_udf_paths.at(c.path)) {
                    const auto exact_prefix=c.path+"/";
                    for(auto it=original_udf_paths.lower_bound(exact_prefix);
                        it!=original_udf_paths.end() && it->first.starts_with(exact_prefix);++it)
                        remove_udf(it->first,scope);
                }
            }
            continue;
        }
        if(optical) {
            if(scope==VatEditScope::iso_only) {
                c.path=key;
                if(!exists)independent_iso.insert(key);
            }
            expanded.push_back(c);
        } else if(!exists) {
            need(independent_udf.emplace(c.path,c.directory).second,
                 "new private UDF name collides with expected namespace");
        }
    }
    need(!expanded.empty() || !iso_deleted.empty(),"mixed VAT requires an ISO operation");
    for(const auto& [key,change]:iso_deleted) {
        if(!iso_removals.count(key))
            need(plan.vat_tree_deletions.count(change.path),
                 "mixed VAT shared ISO/UDF removal sets differ");
        expanded.push_back(change);
    }
    for(const auto& key:plan.vat_tree_deletions) {
        if(independent_udf.erase(key))continue;
        const auto at=iso_deleted.find(upper(key));
        need(at!=iso_deleted.end() && at->second.path==key && !iso_removals.count(upper(key)),
             "mixed VAT shared UDF/ISO removal sets differ");
    }
    for(const auto& key:iso_removals)
        need(independent_iso.erase(key)==1,"mixed VAT ISO removal lost namespace proof");
    // Explicitly reject replacements/creation below any deleted path.
    // The public edit entry point also checks this; retain the local
    // proof because both expanded plans are consumed independently.
    std::set<std::string> removed;
    for(const auto& [key,c]:iso_deleted) { (void)c;removed.insert(key); }
    for(const auto& key:plan.vat_tree_deletions)removed.insert(upper(key));
    for(const auto& c:changes) {
        if(c.remove)continue;
        auto key=upper(edit_path(c.path));
        for(;;) {
            need(!removed.count(key),"mixed VAT edit conflicts with deleted subtree");
            const auto slash=key.rfind('/');
            if(slash==std::string::npos)break;
            key.resize(slash);
        }
    }
    tree.independent_iso_paths=std::move(independent_iso);
    tree.independent_udf_paths=std::move(independent_udf);
    plan.vat_mixed_remaster=true;
}

bool iso_identifier_less(const Bytes& a,const Bytes& b) {
    const auto n=std::min(a.size(),b.size());
    for(std::size_t i=0;i<n;++i)if(a[i]!=b[i])return a[i]<b[i];
    return a.size()<b.size();
}
Bytes directory_identifier(const Bytes& r) {
    need(r.size()>=34 && r[32] && 33u+r[32]<=r.size(),
         "invalid ISO directory identifier");
    return Bytes(r.begin()+33,r.begin()+33+r[32]);
}
const Bytes& view_id(const Node& n,unsigned view) {
    return view?n.joliet_identifier:n.identifier;
}
Bytes shared_tree_record(const Node& n,unsigned view,std::size_t part=0) {
    const auto& old=view?n.joliet_record:n.record;
    const auto& continuation=view?n.joliet_continuation_records:n.continuation_records;
    if(n.directory) {
        need(!part,"directory cannot have multiple ISO records");
        if(old.empty())return record(n,view_id(n,view),view);
        auto result=old;
        both(result,2,n.new_lba[view]);both(result,10,n.new_size[view]);
        return result;
    }
    // Changed mirrored payloads have their section count planned
    // before directory sizing and their LBAs assigned after UDF staging.
    if(n.regenerate_sections) {
        need(part<n.sections.size(),"missing planned ISO section");
        const auto& section=n.sections[part];
        const bool more=part+1<n.sections.size();
        if(old.empty())return record(n,view_id(n,view),view,nullptr,&section,more);
        auto result=old;
        both(result,2,section.lba);both(result,10,section.length);
        result[25]=static_cast<unsigned char>((result[25]&0x7fu)|(more?0x80u:0u));
        return result;
    }
    // Unchanged Level-3 chains retain every original raw record.
    // Ordinary small Type-1 additions retain the single-record path.
    if(part) {
        need(part< n.sections.size() && part<=continuation.size(),
             "missing original ISO continuation record");
        return continuation[part-1];
    }
    if(old.empty())return record(n,view_id(n,view),view);
    return old;
}
void plan_shared_iso_sections(Node& n) {
    constexpr auto limit=0xffffffffull*block;
    need(n.size<limit,"shared ISO payload exceeds optical address space");
    n.regenerate_sections=true;
    n.sections.clear();
    // The nonfinal lengths are block aligned. Plan one record even
    // for an empty file; the section consumes no payload blocks.
    auto left=n.size;
    do {
        const auto bytes=static_cast<std::uint32_t>(std::min(left,iso_max_section));
        n.sections.push_back({0,bytes});
        left-=bytes;
    } while(left);
    need(n.sections.size()<=65536,"excessive shared ISO payload sections");
}
// Reserve enough directory records for any ShortAD chain that could
// fit inside one 2048-byte FE. These are sizing placeholders only;
// the staged UDF mapping supplies the actual sections before writing.
void plan_fragmented_shared_sections(Node& n) {
    need(n.size && n.size<0xffffffffull*block,
         "fragmented shared file exceeds optical address space");
    const auto count=std::min<std::uint64_t>((n.size+block-1)/block,block/8);
    n.regenerate_sections=true;
    n.sections.assign(static_cast<std::size_t>(count),FileSection{0,block});
}
void assign_fragmented_shared_sections(Node& n,const Item& item,
                                      std::uint64_t limit) {
    need(n.regenerate_sections && !n.sections.empty() &&
         item.size==n.size && n.size && !item.extents.empty() &&
         item.inline_data.empty() && item.direct_source.empty(),
         "fragmented shared file has no planned external mapping");
    const auto capacity=n.sections.size();
    std::vector<std::pair<std::uint64_t,std::uint64_t>> runs;
    auto left=n.size;
    for(std::size_t i=0;i<item.extents.size();++i) {
        const auto& e=item.extents[i];
        need(!e.sparse && e.length && e.length<=left &&
             e.offset%block==0 && e.offset/block>=257 &&
             e.offset/block<limit &&
             (e.length+block-1)/block<=limit-e.offset/block &&
             (i+1==item.extents.size() || e.length%block==0),
             "fragmented shared extent outside authorized optical bounds");
        left-=e.length;
        if(!runs.empty() && runs.back().first+runs.back().second==e.offset)
            runs.back().second+=e.length;
        else runs.emplace_back(e.offset,e.length);
    }
    need(!left,"fragmented shared mapping does not cover payload");
    n.sections.clear();
    for(const auto& [at,length]:runs) {
        auto lba=at/block;
        for(auto remaining=length;remaining;) {
            const auto bytes=static_cast<std::uint32_t>(std::min(remaining,iso_max_section));
            need(n.sections.size()<capacity && lba<0xffffffffull,
                 "fragmented shared mapping exceeds reserved ISO records");
            n.sections.push_back({static_cast<std::uint32_t>(lba),bytes});
            lba+=(std::uint64_t(bytes)+block-1)/block;
            remaining-=bytes;
        }
    }
    need(!n.sections.empty(),"empty fragmented shared ISO section chain");
    n.lba=n.sections.front().lba;
    need(shared_physical_mapping(item,n),
         "fragmented shared ISO/UDF mapping differs");
}
void plan_independent_iso_payload(SharedTreePlan& tree,Node& n,
        const std::string& key,const std::filesystem::path& source) {
    plan_shared_iso_sections(n);
    n.source=source;
    const auto blocks=(n.size+block-1)/block;
    need(tree.iso_payload_blocks<=0xffffffffull &&
         blocks<=0xffffffffull-tree.iso_payload_blocks,
         "ISO-only payloads exceed optical block address space");
    tree.iso_payload_blocks+=blocks;
    need(tree.iso_only_payloads.emplace(upper(key),&n).second,
         "duplicate independent ISO payload");
}
void assign_shared_iso_sections(Node& n,std::uint64_t first,std::uint64_t end) {
    need(n.regenerate_sections && !n.sections.empty() &&
         first<=end && (n.size+block-1)/block<=end-first &&
         first<0xffffffffull,"shared ISO payload outside planned bounds");
    n.lba=static_cast<std::uint32_t>(first);
    auto next=first;
    auto remaining=n.size;
    for(std::size_t part=0;part<n.sections.size();++part) {
        auto& section=n.sections[part];
        const bool more=part+1<n.sections.size();
        need(section.length<=remaining && next<=end && next<0xffffffffull &&
             (std::uint64_t(section.length)+block-1)/block<=end-next &&
             (!more || (section.length && section.length%block==0)),
             "invalid planned shared ISO section");
        section.lba=static_cast<std::uint32_t>(next);
        next+=(std::uint64_t(section.length)+block-1)/block;
        remaining-=section.length;
    }
    need(!remaining && next-first==(n.size+block-1)/block,
         "shared ISO sections do not cover payload");
}
Bytes shared_tree_directory(const SharedTreePlan& tree,const Node& dir,
                            unsigned view) {
    Bytes data;
    auto append=[&](const Bytes& r) {
        need(r.size()>=34 && r.size()<=255 && r[0]==r.size(),
             "invalid mirrored directory record");
        if(data.size()%block+r.size()>block)
            data.resize((data.size()/block+1)*block,0);
        data.insert(data.end(),r.begin(),r.end());
        need(data.size()<=8u*1024u*1024u,"mirrored ISO directory exceeds budget");
    };
    const auto& dot=tree.dots.at(&dir)[view];
    auto make_dot=[&](const Bytes& old,const Node& dest,unsigned char id) {
        if(old.empty())return record(dir,Bytes{id},view,&dest);
        auto r=old;
        both(r,2,dest.new_lba[view]);both(r,10,dest.new_size[view]);
        return r;
    };
    append(make_dot(dot.first,dir,0));
    append(make_dot(dot.second,dir.parent?*dir.parent:dir,1));
    std::vector<const Node*> sorted;
    for(const auto& child:dir.children)sorted.push_back(child.get());
    std::sort(sorted.begin(),sorted.end(),[&](const Node* a,const Node* b){
        return iso_identifier_less(view_id(*a,view),view_id(*b,view));
    });
    for(const auto* child:sorted) {
        const auto count=child->directory?std::size_t{1}:
            std::max(std::size_t{1},child->sections.size());
        for(std::size_t part=0;part<count;++part)
            append(shared_tree_record(*child,view,part));
    }
    data.resize((data.size()+block-1)/block*block,0);
    return data;
}
Bytes shared_tree_path_table(const SharedTreePlan& tree,unsigned view,bool big) {
    const auto& dirs=tree.path_dirs[view];
    std::map<const Node*,std::uint32_t> numbers;
    for(std::size_t i=0;i<dirs.size();++i)
        numbers.emplace(dirs[i],static_cast<std::uint32_t>(i+1));
    Bytes table;
    for(const auto* d:dirs) {
        const auto id=d==tree.root.get()?Bytes{0}:view_id(*d,view);
        const auto at=table.size();
        table.resize(at+8+id.size()+(id.size()%2),0);
        table[at]=static_cast<unsigned char>(id.size());
        put(table,at+2,d->new_lba[view],4,big);
        put(table,at+6,numbers.at(d->parent?d->parent:d),2,big);
        std::copy(id.begin(),id.end(),table.begin()+static_cast<std::ptrdiff_t>(at+8));
    }
    return table;
}
// Authorize reclamation by physical sectors, not just logical file
// length. The strict UDF writer separately proves that every original
// ShortAD covers exactly this mapping and has one owner.
void validate_writable_shared_reclaim(const Image& image,
        const IsoNodeIndex& iso_files,const Node& node) {
    need(!node.directory && !node.sections.empty(),
         "writable shared reclamation requires an optical file");
    std::vector<std::pair<std::uint64_t,std::uint64_t>> ranges;
    for(std::size_t i=0;i<node.sections.size();++i) {
        const auto& part=node.sections[i];
        const auto start=std::uint64_t(part.lba)*block;
        const auto length=(std::uint64_t(part.length)+block-1)/block*block;
        need(part.length && (i+1==node.sections.size() || part.length%block==0) &&
             start>=257ull*block && start<=image.size && length<=image.size-start,
             "writable shared reclamation exceeds optical extent bounds");
        for(const auto& [at,bytes]:ranges)
            need(!intersect(start,length,at,bytes),
                 "writable shared allocation overlaps itself");
        ranges.emplace_back(start,length);
    }
    const auto exclusive=[&](std::uint64_t at,std::uint64_t bytes) {
        for(const auto& [start,length]:ranges)
            need(!intersect(start,length,at,bytes),
                 "writable shared edit aliases protected optical data");
    };
    for(const auto* protected_ranges:{&image.boot_regions,&image.udf_metadata_regions,
                                      &image.iso_auxiliary_regions,
                                      &image.hybrid_protected_regions})
        for(const auto& [at,bytes]:*protected_ranges)exclusive(at,bytes);
    auto check_other=[&](const Node& other) {
        if(&other==&node)return;
        each_extent(other,exclusive);
        if(other.directory && image.joliet)
            exclusive(std::uint64_t(le(other.joliet_record,2))*block,
                      le(other.joliet_record,10));
    };
    check_other(*image.root);
    for(const auto& [key,other]:iso_files) {
        (void)key;
        check_other(*other);
    }
}
bool plan_shared_additions(const std::filesystem::path& path,Image& image,
        const IsoNodeIndex& iso_files,const std::vector<ArchiveChange>& changes,
        CoordinatedIsoUpdate& plan,SharedTreePlan& tree,bool sequential_vat=false,
        bool iso_only_remaster=false,const VatEditScopes* mixed_scopes=nullptr,
        std::vector<ArchiveChange>* mixed_udf_changes=nullptr,
        bool fragmented_payload=false) {
    const bool mixed=mixed_scopes!=nullptr;
    if(image.iso_system_use || changes.empty())return false;
    // Preserve the established single-record coordinator for ordinary
    // Type-1 mutations. Only a proven fragmented mirrored namespace
    // needs the fresh tree remaster for existing-file changes.
    const bool type1_existing=!sequential_vat &&
        std::any_of(changes.begin(),changes.end(),[&](const ArchiveChange& c){
            return c.remove || iso_files.count(upper(edit_path(c.path)));
        });
    const bool type1_level3=!sequential_vat &&
        std::any_of(changes.begin(),changes.end(),[](const ArchiveChange& c) {
            return !c.remove && !c.directory &&
                   std::filesystem::is_regular_file(std::filesystem::symlink_status(c.source)) &&
                   std::filesystem::file_size(c.source)>0xffffffffull;
        });
    std::map<std::string,bool> original_udf_paths,independent;
    std::set<std::string> udf_names,independent_iso;
    const bool partial_partitioned=sequential_vat && image.hybrid_system_area;
    bool shared_multi_mapping=false,multi_mapping_conflict=false;
    bool sparable_subtree_removal=false;
    bool sparable_mixed_shared=false;
    if((iso_only_remaster || mixed) && !partial_partitioned)return false;
    need(!mixed || (!iso_only_remaster && mixed_udf_changes),
         "invalid mixed VAT coordinator contract");
    {
        const Disc udf(path);
        if(udf.format()!="UDF" ||
           (!partial_partitioned && udf.items().size()!=iso_files.size()))return false;
        // A forced fixed-tree plan may combine new and existing shared
        // regular-file edits on a fully mirrored Sparable volume.
        // Existing directory deletion remains a separate delete-only route.
        sparable_mixed_shared=!sequential_vat && fragmented_payload &&
            type1_existing && udf.udf_has_sparable_partition() &&
            std::any_of(changes.begin(),changes.end(),[&](const ArchiveChange& c) {
                return !c.remove && !iso_files.count(upper(edit_path(c.path)));
            });
        // The Sparable entry point expands an entire selected subtree.
        // The optical planner independently proves deletion coverage
        // and exact mirrored paths before cloning or reserving anything.
        sparable_subtree_removal=!sequential_vat && fragmented_payload &&
            udf.udf_has_sparable_partition() &&
            std::any_of(changes.begin(),changes.end(),[](const ArchiveChange& c) {
                return c.remove && c.directory;
            }) &&
            std::all_of(changes.begin(),changes.end(),[&](const ArchiveChange& c) {
                const auto found=iso_files.find(upper(edit_path(c.path)));
                return c.remove && found!=iso_files.end() &&
                       found->second->directory==c.directory;
            });
        if(sparable_subtree_removal) {
            std::set<std::string> selected;
            for(const auto& c:changes)
                need(selected.insert(upper(edit_path(c.path))).second,
                     "duplicate expanded Sparable deletion");
            for(const auto& c:changes)if(c.directory) {
                const auto prefix=upper(edit_path(c.path))+"/";
                for(auto it=iso_files.lower_bound(prefix);
                    it!=iso_files.end() && it->first.starts_with(prefix);++it)
                    need(selected.count(it->first)!=0,
                         "Sparable optical deletion omits a descendant");
            }
        }
        std::size_t common_count=0;
        bool common_data=false;
        for(const auto& item:udf.items()) {
            const auto key=upper(item.path);
            const auto at=iso_files.find(key);
            if(!udf_names.insert(key).second)return false;
            if(!original_udf_paths.emplace(item.path,item.directory).second)return false;
            if(at==iso_files.end()) {
                if(!partial_partitioned)return false;
                independent.emplace(item.path,item.directory);
                continue;
            }
            if(at->second->directory!=item.directory)return false;
            ++common_count;
            if(item.directory)continue;
            const auto* n=at->second;
            const bool multi=n->sections.size()>1 || item.extents.size()>1;
            if(!shared_physical_mapping(item,*n)) {
                if(sequential_vat || !multi)return false;
                // Defer this conflict until the entire mirrored Type-1
                // namespace and read-only mastering profile are proven.
                multi_mapping_conflict=true;
            }
            common_data=true;
            shared_multi_mapping=shared_multi_mapping || multi;
        }
        // A fully mirrored directory-only namespace remains writable
        // after its last regular file is removed. Type-1 keeps its
        // original requirement for a demonstrated shared payload.
        if(common_count!=iso_files.size()) {
            if(!partial_partitioned)return false;
            for(const auto& [key,node]:iso_files) {
                (void)node;
                if(!udf_names.count(key))independent_iso.insert(key);
            }
        }
        if(!common_data && !sparable_subtree_removal &&
           (!sequential_vat || !independent.empty() ||
            !independent_iso.empty()))return false;
        if(sequential_vat && !udf.udf_has_virtual_partition())return false;
        if(type1_existing && !shared_multi_mapping && !type1_level3 &&
           !fragmented_payload)return false;
        if(mixed) {
            need(classify_mixed_vat(iso_files,udf,changes,
                     !image.boot_descriptor_lbas.empty())==*mixed_scopes,
                 "mixed VAT namespace classification changed");
            const auto ranges=merge_vat_bridge_ranges(
                bridge_metadata_protected_ranges(image),image.size);
            for(const auto& item:udf.items()) {
                if(!independent.count(item.path))continue;
                for(const auto& e:item.extents) {
                    if(e.sparse || !e.length)continue;
                    need(e.offset<=image.size && e.length<=image.size-e.offset &&
                         vat_bridge_range_disjoint(ranges,e.offset,e.length),
                         "mixed VAT private UDF extent overlaps protected ISO/boot data");
                }
            }
        }
        if(!independent_iso.empty()) {
            // An ISO-only alias of a live UDF extent is not independent.
            // Build a bounded, sorted union of actual UDF payload ranges.
            EditProtectedRanges ranges,merged;
            for(const auto& item:udf.items())
                for(const auto& e:item.extents) {
                    if(e.sparse || !e.length)continue;
                    need(e.offset<=image.size && e.length<=image.size-e.offset,
                         "partial VAT payload outside source");
                    ranges.emplace_back(e.offset,e.length);
                }
            std::sort(ranges.begin(),ranges.end());
            for(const auto& [at,length]:ranges) {
                if(!merged.empty() && at<=merged.back().first+merged.back().second)
                    merged.back().second=std::max(merged.back().first+merged.back().second,
                                                   at+length)-merged.back().first;
                else merged.emplace_back(at,length);
            }
            for(const auto& key:independent_iso) {
                const auto* node=iso_files.at(key);
                if(node->directory)continue;
                EditProtectedRanges sections;
                each_extent(*node,[&](auto at,auto length) {
                    need(at<=image.size && length<=image.size-at,
                         "independent ISO extent outside source");
                    if(length)sections.emplace_back(at,length);
                    if(!length)return;
                    const auto overlap=std::lower_bound(merged.begin(),merged.end(),at,
                        [](const auto& range,std::uint64_t offset) {
                            return range.first+range.second<=offset;
                        });
                    need(overlap==merged.end() || overlap->first>=at+length,
                         "independent ISO file aliases live VAT data");
                });
                std::sort(sections.begin(),sections.end());
                for(std::size_t part=1;part<sections.size();++part)
                    need(sections[part-1].second<=sections[part].first-sections[part-1].first,
                         "independent ISO file has overlapping physical sections");
            }
        }
    }
    std::set<std::string> iso_removals;
    std::vector<ArchiveChange> expanded;
    if(mixed) {
        plan_mixed_vat_changes(iso_files,original_udf_paths,*mixed_scopes,
            changes,plan,tree,independent_iso,independent,iso_removals,expanded,
            *mixed_udf_changes);
    } else if(iso_only_remaster) {
        // Existing independent ISO paths and genuinely new entries
        // beneath a proven independent ISO directory can be edited
        // without synthesizing UDF changes. New root names and new
        // children of shared directories retain their existing policy.
        if(independent_iso.empty() || changes.size()>4096)return false;
        std::set<std::string> requests;
        std::map<std::string,bool> additions;
        for(const auto& change:changes) {
            const auto key=upper(edit_path(change.path));
            const auto found=iso_files.find(key);
            if(udf_names.count(key))return false;
            need(requests.insert(key).second,
                 "duplicate or case-colliding independent ISO request");
            if(found==iso_files.end()) {
                if(change.remove)return false;
                const auto prefix=key+"/";
                const auto udf_child=udf_names.lower_bound(prefix);
                need(udf_child==udf_names.end() || !udf_child->starts_with(prefix),
                     "new independent ISO path would shadow UDF entries");
                additions.emplace(key,change.directory);
                continue;
            }
            if(!independent_iso.count(key))return false;
            need(!change.directory || (change.remove && found->second->directory),
                 "invalid independent ISO request type");
            if(!change.remove) {
                need(!found->second->directory &&
                     std::filesystem::is_regular_file(std::filesystem::symlink_status(change.source)),
                     "ISO-only remaster replacement requires an existing regular file");
                continue;
            }
            const auto prefix=key+"/";
            const auto udf_child=udf_names.lower_bound(prefix);
            need(udf_child==udf_names.end() || !udf_child->starts_with(prefix),
                 "independent ISO removal would affect a UDF descendant");
            iso_removals.insert(key);
            if(found->second->directory)
                for(auto it=iso_files.lower_bound(prefix);
                    it!=iso_files.end() && it->first.starts_with(prefix);++it) {
                    need(independent_iso.count(it->first)!=0,
                         "independent ISO subtree contains a shared entry");
                    iso_removals.insert(it->first);
                    need(iso_removals.size()<=200000,
                         "independent ISO removal exceeds namespace limit");
                }
        }
        // Prove parent membership against the original namespaces,
        // not merely against the absence of the new name in UDF.
        for(const auto& [key,directory]:additions) {
            (void)directory;
            auto ancestor=key;
            for(;;) {
                const auto slash=ancestor.rfind('/');
                if(slash==std::string::npos)return false;
                ancestor.resize(slash);
                if(udf_names.count(ancestor))return false;
                const auto existing=iso_files.find(ancestor);
                if(existing!=iso_files.end()) {
                    if(!existing->second->directory || !independent_iso.count(ancestor))
                        return false;
                    protect_boot(*existing->second,image.boot_lbas);
                    protect_hybrid_target(*existing->second,image);
                    break;
                }
                const auto created=additions.find(ancestor);
                if(created==additions.end() || !created->second)return false;
            }
        }
        for(const auto& change:changes) {
            if(change.remove)continue;
            auto ancestor=upper(edit_path(change.path));
            for(;;) {
                need(!iso_removals.count(ancestor),
                     "ISO-only addition/replacement conflicts with removed subtree");
                const auto slash=ancestor.rfind('/');
                if(slash==std::string::npos)break;
                ancestor.resize(slash);
            }
        }
        for(const auto& key:iso_removals)independent_iso.erase(key);
        for(const auto& [key,directory]:additions) {
            (void)directory;
            need(independent_iso.insert(key).second,"duplicate ISO-only addition");
        }
        tree.independent_iso_paths=std::move(independent_iso);
        tree.independent_udf_paths=std::move(independent);
        plan.vat_iso_only_remaster=true;
    } else if(!independent.empty() || !independent_iso.empty()) {
        // Root placement in a mixed image is ambiguous. Permit new
        // entries only in an existing shared non-root directory or in
        // its newly created descendants. Existing shared paths may be
        // changed, but never consume independent UDF-only descendants.
        std::map<std::string,bool> additions;
        std::set<std::string> requests,independent_folded;
        for(const auto& [key,directory]:independent) {
            (void)directory;
            independent_folded.insert(upper(key));
        }
        bool original_records_only=!shared_multi_mapping;
        for(const auto& change:changes) {
            const auto key=edit_path(change.path);
            const auto folded=upper(key);
            need(requests.insert(folded).second,
                 "duplicate or case-colliding partial VAT request");
            need(!independent_folded.count(folded) && !independent_iso.count(folded),
                 "partial VAT request targets an independent entry");
            const auto existing=iso_files.find(folded);
            if(existing!=iso_files.end()) {
                const auto* node=existing->second;
                const auto udf=original_udf_paths.find(key);
                need(udf!=original_udf_paths.end() && udf->second==node->directory,
                     "partial VAT target does not match exact shared path");
                if(change.remove && node->directory) {
                    const auto prefix=folded+"/";
                    const auto child=independent_folded.lower_bound(prefix);
                    need(child==independent_folded.end() || !child->starts_with(prefix),
                         "partial VAT removal would delete independent UDF entries");
                    const auto iso_child=independent_iso.lower_bound(prefix);
                    need(iso_child==independent_iso.end() || !iso_child->starts_with(prefix),
                         "partial VAT removal would delete independent ISO entries");
                }
                if(node->directory || change.directory ||
                   (!change.remove && std::filesystem::is_regular_file(
                        std::filesystem::symlink_status(change.source)) &&
                    std::filesystem::file_size(change.source)>0xffffffffull) ||
                   node->record_at>=256ull*block ||
                   (image.joliet && node->joliet_record_at>=256ull*block))
                    original_records_only=false;
                continue;
            }
            if(change.remove || udf_names.count(folded))return false;
            additions.emplace(folded,change.directory);
            original_records_only=false;
        }
        // GPT already supports a narrower original-record coordinator.
        // MBR partial trees always use a fresh reservation, even for
        // pre-anchor file-only batches; the VAT backend therefore keeps
        // its existing requirement for a coordinated MBR tree append.
        if(original_records_only && image.gpt_hybrid && independent_iso.empty())return false;
        for(const auto& [key,directory]:additions) {
            (void)directory;
            auto ancestor=key;
            for(;;) {
                const auto slash=ancestor.rfind('/');
                if(slash==std::string::npos)return false;
                ancestor.resize(slash);
                const auto existing=iso_files.find(ancestor);
                if(existing!=iso_files.end()) {
                    need(existing->second->directory && !independent_iso.count(ancestor),
                         "partial VAT addition requires a shared directory");
                    break;
                }
                const auto created=additions.find(ancestor);
                if(created==additions.end() || !created->second)return false;
            }
        }
        tree.independent_udf_paths=std::move(independent);
        tree.independent_iso_paths=std::move(independent_iso);
    }
    if(!sequential_vat) {
        const auto inspection=inspect_udf_edit(path,true,image.hybrid_system_area);
        const bool writable=inspection.parser_compatible &&
            (inspection.partition_access_type==3 || inspection.partition_access_type==4) &&
            (inspection.allocation_bitmap != inspection.allocation_table);
        if(writable) {
            // Do not silently extend the optical tree for a split bridge.
            // This route has already proven complete shared namespace identity.
            // The validated Image envelope and protected-range allocator
            // also support fixed-size partition-bearing bridges. Never
            // permit a partition resize or a partition-backed payload edit.
            // Existing fragmented files and Level-3 replacements need a
            // fresh optical tree. Keep mixed new/existing requests outside
            // this profile.
            if(type1_existing) {
                if(!shared_multi_mapping && !type1_level3 &&
                   !fragmented_payload)return false;
                for(const auto& change:changes) {
                    const auto found=iso_files.find(upper(edit_path(change.path)));
                    if(found==iso_files.end()) {
                        if(!sparable_mixed_shared || change.remove ||
                           udf_names.count(upper(edit_path(change.path))))return false;
                        continue;
                    }
                    if(!sparable_subtree_removal &&
                       (found->second->directory || change.directory))return false;
                }
                plan.type1_fixed_shared_existing=true;
            } else if(!std::all_of(changes.begin(),changes.end(),[](const ArchiveChange& c) {
                return !c.remove;
            }))return false;
            for(const auto& change:changes) {
                const auto key=edit_path(change.path);
                need(image.boot_descriptor_lbas.empty() ||
                     upper(key.substr(0,key.find('/')))!="BOOT.IMAGES",
                     "writable shared addition conflicts with virtual boot namespace");
            }
            plan.type1_fixed_shared_add=true;
            plan.type1_fixed_partitioned=image.hybrid_system_area;
            plan.type1_fragmented_payload=fragmented_payload;
        } else if(fragmented_payload || !inspection.parser_compatible ||
                  inspection.partition_access_type!=1 ||
                  inspection.allocation_bitmap || inspection.allocation_table)return false;
        need(!multi_mapping_conflict,
             "fragmented Type-1 shared path has conflicting physical mapping");
        tree.verify_full_udf_mapping=shared_multi_mapping || type1_level3 ||
                                     plan.type1_fixed_shared_add;
        if(type1_existing) {
            // Do not use the VAT recursive-deletion contract for ROM
            // mastering. Require exact UDF paths and regular-file edits.
            std::set<std::string> requests;
            for(const auto& change:changes) {
                const auto key=edit_path(change.path);
                const auto folded=upper(key);
                need(requests.insert(folded).second,
                     "duplicate fragmented Type-1 request");
                const auto old=iso_files.find(folded);
                if(old==iso_files.end()) {
                    need(!change.remove && !udf_names.count(folded),
                         "fragmented Type-1 target is missing or ambiguous");
                    continue;
                }
                const auto udf=original_udf_paths.find(key);
                need(udf!=original_udf_paths.end() &&
                     (sparable_subtree_removal?
                         (change.remove && old->second->directory==change.directory &&
                          udf->second==change.directory):
                         (!old->second->directory && !change.directory && !udf->second)),
                     "fixed Type-1 edits require exact validated paths");
                if(plan.type1_fixed_shared_existing && !old->second->directory)
                    validate_writable_shared_reclaim(image,iso_files,*old->second);
            }
        }
    }
    if(sequential_vat || tree.verify_full_udf_mapping) {
        const auto matching_views=[&]() {
            // Do not infer a mirrored tree from the merged Joliet listing.
            // Independently confirm the same names and extents in BOTH views.
            // parse_iso can append a synthetic boot.images folder; it is not
            // an on-disc namespace entry when the ISO tree has no such root.
            for(bool primary:{true,false}) {
                const auto view=inspect_iso_namespace(path,primary);
                if(view.format!="ISO 9660" && view.format!="Joliet")return false;
                std::set<std::string> seen;
                for(const auto& item:view.items) {
                    const auto key=upper(item.path);
                    if(!image.boot_descriptor_lbas.empty() &&
                       !iso_files.count("BOOT.IMAGES") &&
                       (key=="BOOT.IMAGES" || key.starts_with("BOOT.IMAGES/")))continue;
                    const auto at=iso_files.find(key);
                    if(!seen.insert(key).second || at==iso_files.end() ||
                       item.directory!=at->second->directory)return false;
                    if(!item.directory && !iso_item_matches_sections(item,*at->second))
                        return false;
                }
                if(seen.size()!=iso_files.size())return false;
            }
            return true;
        };
        if(!matching_views()) {
            need(sequential_vat,
                 "fragmented Type-1 edits require matching ISO/Joliet views");
            return false;
        }
    }
    // For a proven mirrored VAT namespace, expand selected directory
    // removals independently from the strict UDF mutation planner.
    // Keep the original exact requests as a distinct contract, so a
    // case alias or a missing descendant cannot be silently coalesced.
    if(mixed) {
        // The independently classified plans have already been expanded.
    } else if(iso_only_remaster) {
        for(const auto& key:iso_removals)
            expanded.push_back({key,{},true,iso_files.at(key)->directory});
        for(const auto& change:changes)
            if(!change.remove)expanded.push_back(change);
    } else if(sequential_vat) {
        need(changes.size()<=4096,"VAT mirrored request exceeds batch limit");
        std::set<std::string> names;
        std::map<std::string,bool> selected;
        for(const auto& change:changes) {
            auto key=edit_path(change.path);
            need(names.insert(upper(key)).second,
                 "duplicate or case-colliding mirrored VAT request");
            if(change.remove) {
                const auto at=original_udf_paths.find(key);
                need(at!=original_udf_paths.end() &&
                     (!change.directory || at->second),
                     "mirrored VAT removal target does not exist or has wrong type");
                selected.emplace(key,at->second);
                plan.shared_deletions.insert(key);
            } else {
                auto normalized=change;
                normalized.path=std::move(key);
                expanded.push_back(std::move(normalized));
            }
        }
        for(const auto& [key,directory]:selected) {
            if(!plan.vat_tree_deletions.insert(key).second)continue;
            if(!directory)continue;
            const auto prefix=key+"/";
            for(auto at=original_udf_paths.lower_bound(prefix);
                at!=original_udf_paths.end() && at->first.starts_with(prefix);++at)
                plan.vat_tree_deletions.insert(at->first);
        }
        need(plan.vat_tree_deletions.size()<=200000,
             "VAT mirrored recursive deletion exceeds namespace limit");
        for(const auto& key:plan.vat_tree_deletions)
            need(!tree.independent_udf_paths.count(key) &&
                 !tree.independent_iso_paths.count(upper(key)) &&
                 iso_files.count(upper(key)),
                 "VAT expanded deletion includes a nonshared entry");
        std::set<std::string> removed_folded;
        for(const auto& key:plan.vat_tree_deletions)
            removed_folded.insert(upper(key));
        for(const auto& change:expanded) {
            auto ancestor=upper(change.path);
            for(;;) {
                need(!removed_folded.count(ancestor),
                     "VAT mirrored addition/replacement conflicts with deleted subtree");
                const auto slash=ancestor.rfind('/');
                if(slash==std::string::npos)break;
                ancestor.resize(slash);
            }
        }
        for(const auto& key:plan.vat_tree_deletions)
            expanded.push_back({key,{},true,original_udf_paths.at(key)});
    }
    const unsigned views=image.joliet?2u:1u;
    std::map<std::string,Node*> index;
    std::uint64_t original_bytes=0;
    auto clone=[&](auto&& self,const Node& old,Node* parent,
                   const std::string& key)->std::unique_ptr<Node> {
        auto n=std::make_unique<Node>();
        n->name=old.name;n->logical=old.logical;n->directory=old.directory;
        n->parent=parent;n->record=old.record;n->joliet_record=old.joliet_record;
        n->identifier=old.identifier;n->joliet_identifier=old.joliet_identifier;
        n->lba=old.lba;n->size=old.size;n->sections=old.sections;
        n->continuation_records=old.continuation_records;
        n->joliet_continuation_records=old.joliet_continuation_records;
        if(!old.directory && old.sections.size()>1)
            need((sequential_vat || tree.verify_full_udf_mapping) &&
                 old.continuation_records.size()+1==old.sections.size() &&
                 (!image.joliet || old.joliet_continuation_records.size()+1==old.sections.size()),
                 "shared ISO multi-extent continuation records missing");
        need(index.emplace(upper(key),n.get()).second,"duplicate mirrored ISO path");
        if(n->directory) {
            tree.dirs.push_back(n.get());
            auto& dots=tree.dots[n.get()];
            for(unsigned view=0;view<views;++view) {
                const auto& r=view?old.joliet_record:old.record;
                need(r.size()>=34,"missing original ISO directory record");
                const auto at=std::uint64_t(le(r,2))*block;
                const auto bytes=le(r,10);
                need(bytes && bytes%block==0 && bytes<=8u*1024u*1024u &&
                     original_bytes+bytes<=64ull*1024*1024,
                     "unsupported original mirrored directory geometry");
                original_bytes+=bytes;
                if(plan.type1_fixed_shared_add) {
                    n->new_lba[view]=le(r,2);
                    n->new_size[view]=bytes;
                }
                const auto data=image.read(at,bytes);
                std::size_t count=0;
                for(std::size_t p=0;p<data.size();) {
                    const auto length=std::size_t(data[p]);
                    if(!length) {
                        const auto end=std::min(data.size(),(p/block+1)*block);
                        need(std::all_of(data.begin()+static_cast<std::ptrdiff_t>(p),
                               data.begin()+static_cast<std::ptrdiff_t>(end),
                               [](auto c){return c==0;}),
                             "nonzero old ISO directory padding");
                        p=end;continue;
                    }
                    need(length>=34 && length<=data.size()-p && p%block+length<=block,
                         "invalid old mirrored ISO directory record");
                    if(count<2) {
                        Bytes dot(data.begin()+static_cast<std::ptrdiff_t>(p),
                                  data.begin()+static_cast<std::ptrdiff_t>(p+length));
                        need(directory_identifier(dot)==Bytes{static_cast<unsigned char>(count)} &&
                             (dot[25]&2u),"missing original ISO dot record");
                        if(!count)dots[view].first=std::move(dot);
                        else dots[view].second=std::move(dot);
                    }
                    ++count;p+=length;
                }
                std::size_t expected_records=2;
                for(const auto& child:old.children)
                    expected_records+=child->directory?1:child->sections.size();
                need(count==expected_records,
                     "old mirrored ISO directory has unsupported extra records");
            }
        }
        for(const auto& child:old.children) {
            const auto child_key=key.empty()?child->logical:key+"/"+child->logical;
            n->children.push_back(self(self,*child,n.get(),child_key));
        }
        return n;
    };
    tree.root=clone(clone,*image.root,nullptr,"");
    std::vector<const ArchiveChange*> sorted;
    const auto& operations=sequential_vat?expanded:changes;
    sorted.reserve(operations.size());
    for(const auto& c:operations)sorted.push_back(&c);
    std::stable_sort(sorted.begin(),sorted.end(),[](const auto* a,const auto* b){
        if(a->remove!=b->remove)return a->remove;
        const auto da=std::count(a->path.begin(),a->path.end(),'/');
        const auto db=std::count(b->path.begin(),b->path.end(),'/');
        return a->remove?da>db:da<db;
    });
    for(const auto* c:sorted) {
        const auto key=edit_path(c->path);
        const auto folded=upper(key);
        const bool private_iso=iso_only_remaster ||
            (mixed && (tree.independent_iso_paths.count(folded) || iso_removals.count(folded)));
        const auto slash=key.rfind('/');
        const auto parent_key=slash==std::string::npos?std::string{}:key.substr(0,slash);
        const auto component=slash==std::string::npos?key:key.substr(slash+1);
        const auto found=index.find(upper(parent_key));
        need(found!=index.end() && found->second->directory,
             "new shared entry requires an existing or explicitly created parent");
        auto* parent=found->second;
        if(sequential_vat || type1_existing) {
            const auto existing=index.find(upper(key));
            if(existing!=index.end()) {
                auto* n=existing->second;
                // Descendant removals were expanded before cloning.
                // An existing directory can only be unlinked once its
                // children have been removed from this private tree.
                need(n->parent==parent &&
                     (c->remove?(n->directory==c->directory && n->children.empty()):
                                (!n->directory && !c->directory)),
                     "VAT mirrored target has invalid type or surviving children");
                protect_boot(*n,image.boot_lbas);
                if(image.hybrid_system_area)protect_hybrid_target(*n,image);
                each_extent(*n,[&](auto start,auto length) {
                    for(const auto& [at,bytes]:image.boot_regions)
                        need(!intersect(start,length,at,bytes),
                             "VAT mirrored file overlaps protected boot data");
                });
                if(private_iso && !n->directory)
                    each_extent(*n,[&](auto start,auto length) {
                        need(start>=std::uint64_t(image.terminator_lba+1)*block,
                             "independent ISO target aliases volume descriptors");
                        for(const auto* ranges:{&image.udf_metadata_regions,
                                                &image.iso_auxiliary_regions})
                            for(const auto& [at,bytes]:*ranges)
                                need(!intersect(start,length,at,bytes),
                                     "independent ISO target aliases UDF or ISO metadata");
                    });
                if(c->remove) {
                    if(type1_existing) {
                        need((!n->directory || sparable_subtree_removal) &&
                             plan.shared_deletions.insert(key).second,
                             "invalid fixed Type-1 deletion");
                    } else {
                        need(private_iso?iso_removals.count(upper(key))!=0:
                                             plan.vat_tree_deletions.count(key)!=0,
                             "VAT mirrored removal differs from expanded contract");
                    }
                    if(n->directory) {
                        // No path tables have been assigned yet. Remove
                        // all non-owning references before freeing Node.
                        if(image.joliet) {
                            const auto at=std::uint64_t(le(n->joliet_record,2))*block;
                            const auto bytes=le(n->joliet_record,10);
                            for(const auto* ranges:{&image.boot_regions,
                                                    &image.hybrid_protected_regions})
                                for(const auto& [start,length]:*ranges)
                                    need(!intersect(at,bytes,start,length),
                                         "VAT mirrored Joliet directory overlaps boot/partition data");
                        }
                        tree.dots.erase(n);
                        tree.dirs.erase(std::remove(tree.dirs.begin(),tree.dirs.end(),n),
                                        tree.dirs.end());
                    }
                    ++tree.removed;
                    auto child=std::find_if(parent->children.begin(),parent->children.end(),
                        [&](const auto& p){return p.get()==n;});
                    need(child!=parent->children.end(),"missing mirrored deletion target");
                    index.erase(existing);
                    parent->children.erase(child);
                } else {
                    need(std::filesystem::is_regular_file(
                             std::filesystem::symlink_status(c->source)),
                         "VAT shared replacement source must be a regular file");
                    n->size=std::filesystem::file_size(c->source);
                    need(private_iso || (n->size>0 &&
                         (sequential_vat || type1_level3 || n->size<=0xffffffffull)),
                         "shared replacement requires a nonempty ISO-compatible file");
                    if(private_iso) {
                        plan_independent_iso_payload(tree,*n,key,c->source);
                    } else {
                        // Regenerate the chain, including continuation
                        // flags, before reserving the new ISO directory area.
                        if(plan.type1_fragmented_payload)
                            plan_fragmented_shared_sections(*n);
                        else plan_shared_iso_sections(*n);
                        plan.shared_replacements.insert(key);
                        tree.replaced.emplace(key,n);
                    }
                }
                continue;
            }
            need(!c->remove,"VAT mirrored removal target does not exist");
            const auto top=upper(key.substr(0,key.find('/')));
            need(image.boot_descriptor_lbas.empty() || top!="BOOT.IMAGES",
                 "VAT mirrored addition conflicts with virtual boot namespace");
        }
        auto n=std::make_unique<Node>();
        n->parent=parent;n->logical=component;n->directory=c->directory;
        if(!c->directory) {
            need(std::filesystem::is_regular_file(
                     std::filesystem::symlink_status(c->source)),
                 "shared addition source must be a regular file");
            n->size=std::filesystem::file_size(c->source);
            need(private_iso || (n->size>0 &&
                 (sequential_vat || type1_level3 || n->size<=0xffffffffull)),
                 "shared ISO addition requires a nonempty ISO-compatible file");
        }
        auto collision=[&](const Bytes& id,unsigned view) {
            const auto name=upper(decode(id,view!=0,n->directory));
            return std::any_of(parent->children.begin(),parent->children.end(),
                [&](const auto& child) {
                    return upper(decode(view_id(*child,view),view!=0,
                                        child->directory))==name;
                });
        };
        try {n->identifier=identifier(component,false,n->directory);}
        catch(const EditUnsupported&) {
            need(!sequential_vat && !tree.verify_full_udf_mapping && image.joliet,
                 "shared name cannot be represented in ISO9660 without an alias");
            for(unsigned salt=0;salt<128;++salt) {
                n->identifier=identifier(iso_alias(component,n->directory,salt),
                                         false,n->directory);
                if(!collision(n->identifier,0))break;
            }
        }
        need(!collision(n->identifier,0),"shared primary ISO name collision");
        n->name=decode(n->identifier,false,n->directory);
        need(!(sequential_vat || tree.verify_full_udf_mapping) ||
             upper(n->name)==upper(component),
             "mirrored primary identifier must match the UDF component");
        if(image.joliet) {
            n->joliet_identifier=identifier(component,true,n->directory);
            need(!collision(n->joliet_identifier,1),"shared Joliet name collision");
        } else n->logical=n->name;
        // Generated record() uses this minimal header for timestamps.
        // Leave the raw-record members empty until serialization.
        if(private_iso)
            need(tree.independent_iso_paths.count(upper(key)) &&
                 !udf_names.count(upper(key)),
                 "new ISO-only entry differs from independent namespace plan");
        if(n->directory) {
            if(!private_iso)plan.shared_directories.insert(key);
            tree.dirs.push_back(n.get());
            tree.dots[n.get()]={};
        } else if(private_iso) {
            plan_independent_iso_payload(tree,*n,key,c->source);
        } else {
            if(plan.type1_fragmented_payload)plan_fragmented_shared_sections(*n);
            else if(sequential_vat || type1_level3)plan_shared_iso_sections(*n);
            plan.shared_additions.insert(key);
        }
        need(index.emplace(upper(key),n.get()).second &&
             tree.added.emplace(private_iso?upper(key):key,n.get()).second,
             "duplicate new mirrored entry");
        parent->children.push_back(std::move(n));
        need(index.size()<=200000 && tree.dirs.size()<=65535,
             "mirrored directory tree exceeds entry limit");
    }
    bool fixed_tree=false;
    if(plan.type1_fixed_shared_add) {
        // Even if the current directory could fit the extra record,
        // a Level-3 allocation requires the explicit reserved-tree
        // contract, rather than the legacy single-record F5 route.
        fixed_tree=plan.type1_fragmented_payload || type1_level3 ||
                   plan.type1_fixed_shared_existing || !plan.shared_directories.empty();
        if(!fixed_tree) {
            std::set<const Node*> parents;
            for(const auto& [key,node]:tree.added) {
                (void)key;
                const auto* parent=node->parent;
                need(parent && parent->directory,
                     "fixed shared addition lacks a parent directory");
                parents.insert(parent);
            }
            // Measure each affected directory only once, rather than
            // serializing a large directory once per newly added file.
            for(const auto* parent:parents) {
                for(unsigned view=0;view<views;++view)
                    if(shared_tree_directory(tree,*parent,view).size()>
                       parent->new_size[view])fixed_tree=true;
                if(fixed_tree)break;
            }
        }
    }
    if(plan.type1_fixed_shared_add && !fixed_tree) {
        // Fixed authoring only changes existing parent directory sectors.
        // A second set of physical spans includes the supplementary
        // directories (paired file extents are identical in both views).
        std::set<const Node*> affected;
        for(const auto& [key,node]:tree.added) {
            (void)key;
            need(!node->directory && node->parent,
                 "fixed shared addition requires existing directory");
            affected.insert(node->parent);
        }
        struct Span {std::uint64_t at,length;const Node* owner;unsigned view;};
        std::vector<Span> spans;
        for(const auto* dir:tree.dirs)
            for(unsigned view=0;view<views;++view)
                spans.push_back({std::uint64_t(dir->new_lba[view])*block,
                                 dir->new_size[view],dir,view});
        for(const auto& [key,old]:iso_files) {
            (void)key;
            if(!old->directory)each_extent(*old,[&](auto at,auto bytes) {
                if(bytes)spans.push_back({at,bytes,nullptr,0});
            });
        }
        for(const auto* dir:affected) {
            auto& saved=tree.fixed_original_dirs[dir];
            for(unsigned view=0;view<views;++view) {
                const auto at=std::uint64_t(dir->new_lba[view])*block;
                const auto bytes=dir->new_size[view];
                const auto limit=std::uint64_t(view?image.supplementary_volume_blocks:
                                                   image.primary_volume_blocks)*block;
                need(at>=std::uint64_t(image.terminator_lba+1)*block &&
                     at<=limit && bytes<=limit-at && at<=image.size &&
                     bytes<=image.size-at,
                     "fixed shared directory outside optical volume");
                for(const auto& other:spans)
                    if(other.owner!=dir || other.view!=view)
                        need(!intersect(at,bytes,other.at,other.length),
                             "fixed shared directory aliases another optical extent");
                for(const auto* ranges:{&image.boot_regions,&image.udf_metadata_regions,
                                        &image.iso_auxiliary_regions,
                                        &image.hybrid_protected_regions})
                    for(const auto& [start,length]:*ranges)
                        need(!intersect(at,bytes,start,length),
                             "fixed shared directory overlaps protected metadata");
                // Preserve VRS sectors discovered by the bridge scan even
                // if a malformed ISO record claims them as directory data.
                for(auto lba=at/block;lba<(at+bytes)/block && lba<256;++lba) {
                    const auto head=image.read(lba*block,8);
                    for(const char* id:{"BEA01","NSR02","NSR03","TEA01","BOOT2","CD001"})
                        need(std::memcmp(head.data()+1,id,5)!=0,
                             "fixed shared directory overlaps a recognition descriptor");
                }
                const auto& dots=tree.dots.at(dir)[view];
                const auto* parent=dir->parent?dir->parent:dir;
                need(le(dots.first,2)==dir->new_lba[view] &&
                     le(dots.first,10)==dir->new_size[view] &&
                     le(dots.second,2)==parent->new_lba[view] &&
                     le(dots.second,10)==parent->new_size[view],
                     "fixed shared directory has inconsistent dot records");
                need(shared_tree_directory(tree,*dir,view).size()<=bytes,
                     "fixed shared directory lacks room for new ISO records");
                saved[view]=image.read(at,bytes);
                plan.metadata_writes.emplace_back(at,bytes);
            }
        }
        return true;
    }
    // The existing strict ISO/Joliet pairer accepts equal directory sizes.
    // Pad each pair to the larger size, preserving both views' record data.
    for(auto* dir:tree.dirs) {
        std::size_t largest=0;
        for(unsigned view=0;view<views;++view)
            largest=std::max(largest,shared_tree_directory(tree,*dir,view).size());
        for(unsigned view=0;view<views;++view)
            dir->new_size[view]=static_cast<std::uint32_t>(largest);
    }
    std::uint64_t blocks=0;
    for(unsigned view=0;view<views;++view) {
        auto& order=tree.path_dirs[view];
        order.push_back(tree.root.get());
        for(std::size_t i=0;i<order.size();++i) {
            std::vector<Node*> children;
            for(const auto& child:order[i]->children)
                if(child->directory)children.push_back(child.get());
            std::sort(children.begin(),children.end(),[&](const Node* a,const Node* b){
                return iso_identifier_less(view_id(*a,view),view_id(*b,view));
            });
            for(auto* child:children)order.push_back(child);
        }
        need(order.size()==tree.dirs.size(),"invalid mirrored path table count");
        const auto size=shared_tree_path_table(tree,view,false).size();
        need(size && size<=0xffffffffu,"mirrored path table exceeds size limit");
        tree.table_size[view]=static_cast<std::uint32_t>(size);
        for(const auto* dir:tree.dirs)blocks+=dir->new_size[view]/block;
        blocks+=2*((size+block-1)/block);
    }
    need(blocks && blocks<=32768,"ISO metadata exceeds 64 MiB budget");
    need(tree.iso_payload_blocks<=0xffffffffull-blocks &&
         (iso_only_remaster || mixed || !tree.iso_payload_blocks),
         "ISO payload and metadata exceed optical block address space");
    plan.iso_metadata_blocks=blocks;
    plan.iso_payload_blocks=tree.iso_payload_blocks;
    if(fixed_tree) {
        // Preserve the original optical volume sizes, even if the UDF
        // partition or physical container extends beyond either view.
        tree.fixed_metadata.limit_lba=image.joliet?
            std::min(image.primary_volume_blocks,image.supplementary_volume_blocks):
            image.primary_volume_blocks;
        plan.type1_fixed_metadata=&tree.fixed_metadata;
    }
    for(const auto& [lba,vd]:image.descriptors) {
        (void)vd;
        plan.metadata_writes.emplace_back(std::uint64_t(lba)*block+132,58);
    }
    return true;
}

void coordinate_shared_add_stage(const std::filesystem::path& path,
        const std::filesystem::path& staged,const Image& image,
        const IsoNodeIndex& original,const CoordinatedIsoUpdate& plan,
        SharedTreePlan& tree,const EditProgress& progress,
        const MbrGrowthPlan* mbr_growth=nullptr,
        const GptGrowthPlan* gpt_growth=nullptr,
        bool sequential_vat=false) {
    if(sequential_vat) {
        // VAT already relocated and independently checked GPT.
        // Never use ROM end-anchor growth for sequential media.
        need(!mbr_growth && image.gpt_hybrid==(gpt_growth!=nullptr),
             "invalid sequential VAT remaster envelope");
        if(gpt_growth)validate_vat_gpt_bridge(staged,image,*gpt_growth);
        else validate_vat_bridge_envelope(staged,image,image.hybrid_system_area);
    } else protect_iso_udf_stage(path,staged,image,progress,mbr_growth,gpt_growth);
    const auto size=std::filesystem::file_size(staged);
    const bool fixed=plan.type1_fixed_shared_add;
    need(!fixed || plan.type1_fixed_partitioned==image.hybrid_system_area,
         "fixed shared tree partition envelope authorization differs");
    const bool fixed_tree=fixed && plan.iso_metadata_blocks!=0;
    const bool in_place=fixed && !fixed_tree;
    need(size%block==0 && size/block<0xffffffffu &&
         (fixed?(size==image.size && !sequential_vat && !mbr_growth &&
                 !gpt_growth && !plan.iso_payload_blocks &&
                 (tree.replaced.empty() || (fixed_tree && plan.type1_fixed_shared_existing)) &&
                 (!tree.removed || (fixed_tree && plan.type1_fixed_shared_existing)) &&
                 (fixed_tree?plan.type1_fixed_metadata==&tree.fixed_metadata:
                             plan.type1_fixed_metadata==nullptr)):
                size>image.size),
         "shared addition has unplanned stage geometry");
    const auto volume_blocks=gpt_growth?
        (sequential_vat?size/block-gpt_growth->trailer_blocks:gpt_growth->logical_blocks):
        size/block;
    const unsigned views=image.joliet?2u:1u;
    std::uint64_t first=0,main=0;
    const auto fixed_limit=image.joliet?std::min(image.primary_volume_blocks,
                                                image.supplementary_volume_blocks):
                                       image.primary_volume_blocks;
    if(fixed_tree) {
        first=tree.fixed_metadata.first_lba;
        need(tree.fixed_metadata.limit_lba==fixed_limit && first>=257 &&
             first<=fixed_limit && plan.iso_metadata_blocks<=fixed_limit-first,
             "fixed ISO metadata reservation exceeds optical volume");
        main=first+plan.iso_metadata_blocks;
        for(const auto& [at,bytes]:bridge_metadata_protected_ranges(image))
            need(!intersect(first*block,(main-first)*block,at,bytes),
                 "fixed ISO metadata reservation overlaps original optical data");
    } else if(in_place) {
        first=fixed_limit;
        main=first;
    } else if(sequential_vat) {
        // The VAT planner places an unmapped, zero-filled ISO metadata
        // reservation immediately before the optional external VAT table
        // and final VAT ICB. Derive its location from that final ICB.
        Image mapped(staged,true);
        const auto fe=mapped.read((volume_blocks-1)*block,block);
        need(le(fe,0,2)==261 && (fe[27]==0 || fe[27]==248),
             "missing final sequential VAT ICB");
        const auto mode=le(fe,34,2);
        const auto count=std::uint64_t(le(fe,64)) |
                         (std::uint64_t(le(fe,68))<<32);
        need((mode==3 && !count) ||
             (mode==0 && le(fe,172)==8 && count && count<=8192),
             "unsupported final sequential VAT storage");
        need(count<volume_blocks && plan.iso_metadata_blocks &&
             plan.iso_metadata_blocks<=volume_blocks-1-count &&
             plan.iso_payload_blocks<=volume_blocks-1-count-plan.iso_metadata_blocks &&
             plan.iso_payload_blocks==tree.iso_payload_blocks &&
             (!plan.iso_payload_blocks || plan.vat_iso_only_remaster ||
                                         plan.vat_mixed_remaster),
             "invalid sequential ISO metadata/payload reservation");
        main=volume_blocks-1-count;
        first=main-plan.iso_metadata_blocks-plan.iso_payload_blocks;
        need(first>=image.size/block,"sequential ISO reservation overlaps source");
        if(mode==0) {
            const auto anchor=mapped.read(256ull*block,block);
            const auto vds=le(anchor,20);
            const auto vds_blocks=le(anchor,16)/block;
            bool match=false;
            for(std::uint64_t j=0;j<vds_blocks;++j) {
                const auto d=mapped.read((std::uint64_t(vds)+j)*block,block);
                if(le(d,0,2)==8)break;
                if(le(d,0,2)==5) {
                    need(!match && std::uint64_t(le(d,188))+le(fe,180)==main,
                         "VAT table is not directly after ISO reservation");
                    match=true;
                }
            }
            need(match,"missing sequential physical partition");
        }
    } else {
        Image mapped(staged,true);
        const auto anchor=mapped.read(256ull*block,block);
        main=le(anchor,20);
        need(main>=plan.iso_metadata_blocks &&
             main<size/block,"invalid reserved ISO metadata area");
        first=main-plan.iso_metadata_blocks;
        need(first>=image.size/block,"reserved ISO metadata overlaps source image");
        const auto vds_blocks=le(anchor,16)/block;
        need(vds_blocks && vds_blocks<=8192 && vds_blocks<=size/block-main,
             "invalid remastered UDF VDS bounds");
        bool pd=false;
        for(std::uint64_t i=0;i<vds_blocks;++i) {
            const auto d=mapped.read((main+i)*block,block);
            if(le(d,0,2)==8)break;
            if(le(d,0,2)!=5)continue;
            need(!pd && std::uint64_t(le(d,188))+le(d,192)==first,
                 "reserved ISO metadata overlaps UDF partition");
            pd=true;
        }
        need(pd,"missing remastered physical UDF partition");
    }
    const auto payload_limit=fixed?std::uint64_t(fixed_limit):first;
    {
        const Disc udf(staged);
        need(udf.format()=="UDF","cannot read staged UDF additions");
        auto changed=tree.added;
        changed.insert(tree.replaced.begin(),tree.replaced.end());
        for(const auto& [key,n]:changed) {
            if((plan.vat_iso_only_remaster || plan.vat_mixed_remaster) &&
               tree.independent_iso_paths.count(upper(key)))continue;
            const auto found=std::find_if(udf.items().begin(),udf.items().end(),
                [&](const Item& item){return item.path==key;});
            need(found!=udf.items().end() && found->directory==n->directory,
                 "new shared UDF path missing or wrong type");
            if(n->directory)continue;
            need(found->size==n->size && found->inline_data.empty() &&
                 !found->extents.empty(),"shared UDF addition has no ISO extent");
            if(plan.type1_fragmented_payload) {
                need(fixed_tree,"fragmented payload lacks fixed optical tree reservation");
                assign_fragmented_shared_sections(*n,*found,payload_limit);
                continue;
            }
            const auto start=found->extents.front().offset;
            need(start>=(fixed?257ull*block:image.size) &&
                 start%block==0 && start<=payload_limit*block &&
                 found->size<=payload_limit*block-start,
                 "shared addition outside authorized optical payload area");
            auto next=start;
            for(const auto& e:found->extents) {
                need(!e.sparse && e.offset==next &&
                     e.length<=start+found->size-next,
                     "shared addition data is not contiguous");
                next+=e.length;
            }
            need(next-start==found->size,"shared addition extent size mismatch");
            if(n->regenerate_sections) {
                assign_shared_iso_sections(*n,start/block,payload_limit);
                need(shared_physical_mapping(*found,*n,true),
                     "new shared mapping differs from ISO sections");
            } else {
                need(n->size<=0xffffffffull,
                     "single ISO record cannot represent shared payload");
                n->lba=static_cast<std::uint32_t>(start/block);
                n->sections={{n->lba,static_cast<std::uint32_t>(n->size)}};
                if(tree.replaced.count(key) && !n->regenerate_sections) {
                    both(n->record,2,n->lba);
                    both(n->record,10,static_cast<std::uint32_t>(n->size));
                    if(image.joliet) {
                        both(n->joliet_record,2,n->lba);
                        both(n->joliet_record,10,static_cast<std::uint32_t>(n->size));
                    }
                }
            }
        }
        if(sequential_vat || fixed_tree)for(const auto& item:udf.items())
            for(const auto& e:item.extents)
                need(e.sparse || !intersect(e.offset,e.length,first*block,
                                            (main-first)*block),
                     "ISO metadata reservation overlaps live UDF extent");
    }
    auto expected=image.descriptors;
    if(in_place) {
        std::fstream out(staged,std::ios::binary|std::ios::in|std::ios::out);
        need(bool(out),"cannot open fixed shared ISO stage");
        for(const auto& [dir,original_dirs]:tree.fixed_original_dirs)
            for(unsigned view=0;view<views;++view) {
                edit_tick(progress);
                const auto at=std::uint64_t(dir->new_lba[view])*block;
                const auto& old=original_dirs[view];
                need(std::find(plan.metadata_writes.begin(),plan.metadata_writes.end(),
                        std::pair<std::uint64_t,std::uint64_t>{at,old.size()})!=
                         plan.metadata_writes.end(),
                     "unplanned fixed shared directory write");
                Bytes actual(old.size());
                out.clear();out.seekg(static_cast<std::streamoff>(at));
                out.read(reinterpret_cast<char*>(actual.data()),
                         static_cast<std::streamsize>(actual.size()));
                need(bool(out) && actual==old,
                     "fixed shared directory changed during UDF staging");
                auto data=shared_tree_directory(tree,*dir,view);
                need(data.size()<=old.size(),"fixed shared directory exceeded its capacity");
                data.resize(old.size(),0);
                out.clear();out.seekp(static_cast<std::streamoff>(at));write(out,data);
            }
        out.flush();need(bool(out),"cannot flush fixed shared ISO stage");
        out.close();
    } else {
    // Independent replacements occupy the beginning of the same
    // unmapped reservation, before the newly mastered ISO metadata.
    // UDF never maps these sectors or changes its existing file layouts.
    auto next=first;
    need(tree.iso_only_payloads.empty() ||
         (sequential_vat && (plan.vat_iso_only_remaster || plan.vat_mixed_remaster)),
         "independent ISO payloads require the VAT-only remaster contract");
    for(const auto& [key,n]:tree.iso_only_payloads) {
        need(tree.independent_iso_paths.count(key),
             "independent ISO replacement missing namespace proof");
        assign_shared_iso_sections(*n,next,main);
        next+=(n->size+block-1)/block;
        // Keep original record templates intact: each generated
        // continuation gets its own checked LBA, length and flag.
    }
    need(next-first==tree.iso_payload_blocks &&
         next<=main && main-next==plan.iso_metadata_blocks,
         "independent ISO payload reservation mismatch");
    // Assign every directory and path table LBA before serializing any
    // parent, child, '.' or '..' reference.
    for(unsigned view=0;view<views;++view) {
        for(auto* dir:tree.dirs) {
            dir->new_lba[view]=static_cast<std::uint32_t>(next);
            next+=dir->new_size[view]/block;
        }
        for(unsigned big=0;big<2;++big) {
            tree.table_lba[view][big]=static_cast<std::uint32_t>(next);
            next+=(tree.table_size[view]+block-1)/block;
        }
    }
    need(next==main,"mirrored ISO metadata reservation mismatch");
    std::fstream out(staged,std::ios::binary|std::ios::in|std::ios::out);
    need(bool(out),"cannot open staged mirrored ISO metadata");
    auto write_reserved=[&](std::uint64_t at,const Bytes& data) {
        edit_tick(progress);
        need(at>=first*block && at<=main*block &&
             data.size()<=main*block-at,"mirrored ISO metadata outside reservation");
        Bytes old(data.size());
        out.clear();out.seekg(static_cast<std::streamoff>(at));
        out.read(reinterpret_cast<char*>(old.data()),
                 static_cast<std::streamsize>(old.size()));
        need(bool(out) && std::all_of(old.begin(),old.end(),[](auto c){return c==0;}),
             "reserved ISO metadata space is not empty");
        out.clear();out.seekp(static_cast<std::streamoff>(at));write(out,data);
    };
    for(const auto& [key,n]:tree.iso_only_payloads) {
        (void)key;
        std::ifstream source(n->source,std::ios::binary);
        need(bool(source),"cannot open independent ISO replacement source");
        auto at=std::uint64_t(n->lba)*block;
        for(auto left=n->size;left;) {
            const auto bytes=static_cast<std::size_t>(std::min<std::uint64_t>(left,256u*1024u));
            Bytes data((bytes+block-1)/block*block,0);
            source.read(reinterpret_cast<char*>(data.data()),static_cast<std::streamsize>(bytes));
            need(source.gcount()==static_cast<std::streamsize>(bytes),
                 "independent ISO replacement source shortened");
            write_reserved(at,data);
            at+=data.size();left-=bytes;
        }
        need(source.peek()==std::char_traits<char>::eof(),
             "independent ISO replacement source grew");
    }
    for(unsigned view=0;view<views;++view) {
        for(const auto* dir:tree.dirs) {
            auto data=shared_tree_directory(tree,*dir,view);
            need(data.size()<=dir->new_size[view],"mirrored ISO directory size changed");
            data.resize(dir->new_size[view],0);
            write_reserved(std::uint64_t(dir->new_lba[view])*block,data);
        }
        for(unsigned big=0;big<2;++big) {
            auto data=shared_tree_path_table(tree,view,big!=0);
            need(data.size()==tree.table_size[view],"mirrored path table size changed");
            data.resize((data.size()+block-1)/block*block,0);
            write_reserved(std::uint64_t(tree.table_lba[view][big])*block,data);
        }
    }
    for(auto& [lba,vd]:expected) {
        const auto old=vd;
        const unsigned view=vd[0]==2?1u:0u;
        if(!fixed)both(vd,80,static_cast<std::uint32_t>(volume_blocks));
        both(vd,132,tree.table_size[view]);
        put(vd,140,tree.table_lba[view][0]);put(vd,144,0);
        put(vd,148,tree.table_lba[view][1],4,true);put(vd,152,0);
        const auto& root_record=view?tree.root->joliet_record:tree.root->record;
        need(root_record.size()==34,"invalid original ISO root record");
        auto root=root_record;
        both(root,2,tree.root->new_lba[view]);both(root,10,tree.root->new_size[view]);
        std::copy(root.begin(),root.end(),vd.begin()+156);
        for(const auto& [offset,length]:{std::pair<std::size_t,std::size_t>{80,8},{132,58}}) {
            if(fixed && offset==80)continue;
            const auto at=std::uint64_t(lba)*block+offset;
            need(std::find(plan.metadata_writes.begin(),plan.metadata_writes.end(),
                    std::pair<std::uint64_t,std::uint64_t>{at,length})!=
                         plan.metadata_writes.end(),"unplanned mirrored ISO descriptor field");
            Bytes actual(length);
            out.clear();out.seekg(static_cast<std::streamoff>(at));
            out.read(reinterpret_cast<char*>(actual.data()),
                     static_cast<std::streamsize>(actual.size()));
            need(bool(out) && std::equal(actual.begin(),actual.end(),old.begin()+offset),
                 "original ISO descriptor changed during UDF mastering");
            out.clear();out.seekp(static_cast<std::streamoff>(at));
            write(out,Bytes(vd.begin()+offset,vd.begin()+offset+length));
        }
    }
    out.flush();need(bool(out),"cannot flush mirrored ISO tree");out.close();
    }
    Image checked(staged,true);
    need(checked.udf_bridge && checked.size==size && checked.descriptors==expected &&
         checked.boot_regions==image.boot_regions &&
         checked.boot_entries==image.boot_entries &&
         checked.boot_lbas==image.boot_lbas &&
         checked.boot_descriptor_lbas==image.boot_descriptor_lbas,
         "shared tree remaster changed boot descriptors");
    if(fixed)verify_fixed_partition_envelope(path,staged,image,checked,progress);
    if(sequential_vat) {
        if(gpt_growth)validate_vat_gpt_bridge(staged,image,*gpt_growth,true);
        else need(checked.hybrid_system_area==image.hybrid_system_area &&
                  !checked.gpt_hybrid &&
                  checked.hybrid_protected_regions==image.hybrid_protected_regions,
                  "VAT mirrored remaster changed independent partitions");
    }
    const auto after=index_iso_tree(*checked.root);
    const auto wanted=index_iso_tree(*tree.root);
    need(tree.removed<=original.size() &&
         after.size()==original.size()-tree.removed+tree.added.size() &&
         after.size()==wanted.size(),
         "shared tree remaster changed unrelated namespace");
    for(const auto& [key,n]:wanted) {
        const auto found=after.find(key);
        need(found!=after.end(),"remastered shared ISO entry missing");
        const auto* got=found->second;
        need(n->directory==got->directory && n->name==got->name &&
             n->logical==got->logical &&
             n->identifier==got->identifier && n->joliet_identifier==got->joliet_identifier &&
             got->record==shared_tree_record(*n,0) &&
             (!image.joliet || got->joliet_record==shared_tree_record(*n,1)) &&
             (n->directory?
                (got->lba==n->new_lba[0] && got->size==n->new_size[0]):
                (got->lba==n->lba && got->size==n->size && got->sections==n->sections)),
             "remastered shared ISO entry differs from plan");
        if(!n->directory)for(unsigned view=0;view<views;++view) {
            const auto& records=view?got->joliet_continuation_records:got->continuation_records;
            need(!n->sections.empty() && records.size()+1==n->sections.size(),
                 "remastered ISO section record count differs");
            for(std::size_t part=1;part<n->sections.size();++part)
                need(records[part-1]==shared_tree_record(*n,view,part),
                     "remastered ISO continuation record differs");
        }
    }
    for(unsigned view=0;view<views;++view) {
        for(const auto* dir:tree.dirs) {
            if(in_place && !tree.fixed_original_dirs.count(dir))continue;
            auto data=shared_tree_directory(tree,*dir,view);
            data.resize(dir->new_size[view],0);
            need(checked.read(std::uint64_t(dir->new_lba[view])*block,data.size())==data,
                 "remastered ISO directory readback differs from plan");
        }
        if(!in_place)for(unsigned big=0;big<2;++big) {
            auto data=shared_tree_path_table(tree,view,big!=0);
            data.resize((data.size()+block-1)/block*block,0);
            need(checked.read(std::uint64_t(tree.table_lba[view][big])*block,data.size())==data,
                 "remastered ISO path table readback differs from plan");
        }
    }
    for(const auto& [key,n]:tree.iso_only_payloads) {
        (void)key;
        std::ifstream source(n->source,std::ios::binary);
        need(bool(source),"cannot reopen independent ISO replacement source");
        auto at=std::uint64_t(n->lba)*block;
        for(auto left=n->size;left;) {
            edit_tick(progress);
            const auto bytes=static_cast<std::size_t>(std::min<std::uint64_t>(left,256u*1024u));
            Bytes expected((bytes+block-1)/block*block,0);
            source.read(reinterpret_cast<char*>(expected.data()),static_cast<std::streamsize>(bytes));
            need(source.gcount()==static_cast<std::streamsize>(bytes) &&
                 checked.read(at,expected.size())==expected,
                 "independent ISO replacement or padding differs from source");
            at+=expected.size();left-=bytes;
        }
        need(source.peek()==std::char_traits<char>::eof(),
             "independent ISO replacement grew during readback");
    }
    checked.file.close();
    const Disc udf(staged);
    need(udf.format()=="UDF" &&
         (!sequential_vat || udf.udf_has_virtual_partition()),
         "mirrored remaster lost UDF namespace");
    if(sequential_vat || tree.verify_full_udf_mapping) {
        need(tree.independent_iso_paths.size()<=wanted.size() &&
             udf.items().size()==wanted.size()-tree.independent_iso_paths.size()+
                                 tree.independent_udf_paths.size(),
             "coordinated namespace size differs");
        for(const auto& key:tree.independent_iso_paths)
            need(wanted.count(key) &&
                 (original.count(key) ||
                  ((plan.vat_iso_only_remaster || plan.vat_mixed_remaster) &&
                   tree.added.count(key))),
                 "independent ISO path differs from remaster plan");
        std::set<std::string> seen;
        for(const auto& item:udf.items()) {
            const auto key=upper(item.path);
            const auto found=wanted.find(key);
            need(seen.insert(key).second && !tree.independent_iso_paths.count(key),
                 "duplicate VAT path or independent ISO path became shared");
            const auto independent=tree.independent_udf_paths.find(item.path);
            if(independent!=tree.independent_udf_paths.end()) {
                need(found==wanted.end() && independent->second==item.directory,
                     "independent VAT entry became a shared ISO entry");
                // The VAT backend subsequently verifies its expected
                // layout, replacement payload and protected old prefix.
                continue;
            }
            need(found!=wanted.end() && found->second->directory==item.directory,
                 "mirrored UDF namespace differs from ISO plan");
            if(item.directory)continue;
            const auto* n=found->second;
            need(shared_physical_mapping(item,*n),
                 "mirrored file is not the planned complete ISO mapping");
        }
    }
    auto changed=tree.added;
    changed.insert(tree.replaced.begin(),tree.replaced.end());
    for(const auto& [key,n]:changed) {
        if((plan.vat_iso_only_remaster || plan.vat_mixed_remaster) &&
               tree.independent_iso_paths.count(upper(key)))continue;
        const auto found=std::find_if(udf.items().begin(),udf.items().end(),
            [&](const Item& item){return item.path==key;});
        need(found!=udf.items().end() && found->directory==n->directory &&
             (n->directory || shared_physical_mapping(*found,*n,
                                        !plan.type1_fragmented_payload)),
             "final shared ISO/Joliet/UDF mapping differs");
    }
}
// The synchronous UDF transaction may call back into the ISO coordinator.
// Own its complete plan independently of the planning stack frame. Keep
// partition preflight, protected-range enumeration and staged verification
// in separate functions. MSVC x64 ASan reported use-after-poison at the
// edit_udf call in the previously monolithic function. Do not suppress
// instrumentation or weaken any original readback/protection checks.
struct BridgeMetadataEdit {
    IsoNodeIndex iso_files;
    CoordinatedIsoUpdate plan;
    SharedIsoDeleteSectors deletion_sectors;
    SharedTreePlan add_tree;
    IsoNodeIndex shared;
    std::optional<MbrGrowthPlan> mbr_append;
    std::optional<GptGrowthPlan> gpt_append;
    bool adding_shared=false;
    std::vector<ArchiveChange> mixed_udf_changes;
};

std::unique_ptr<BridgeMetadataEdit> prepare_bridge_metadata_edit(
        const std::filesystem::path& path,Image& image,
        const std::vector<ArchiveChange>& changes,bool sequential_vat=false,
        bool iso_only_remaster=false,const VatEditScopes* mixed_scopes=nullptr,
        bool fragmented_payload=false) {
    auto edit=std::make_unique<BridgeMetadataEdit>();
    need(image.udf_bridge && image.boot_regions_bounded,
         "ISO/UDF metadata edit requires bounded El Torito boot images");
    // Shared regular files can be remastered or unlinked from both
    // namespaces; ISO-only and ambiguous aliases remain protected.
    auto& iso_files=edit->iso_files;
    auto gather=[&](auto&& self,const Node& node,const std::string& prefix)->void {
        for(const auto& child:node.children) {
            const auto key=prefix.empty()?child->logical:prefix+"/"+child->logical;
            need(iso_files.emplace(upper(key),child.get()).second,
                 "ambiguous ISO/UDF path");
            if(child->directory)self(self,*child,key);
        }
    };
    gather(gather,*image.root,"");
    if(image.hybrid_system_area)
        need(!image.iso_system_use,
             "partitioned UDF metadata edits require plain ISO/Joliet");
    auto& plan=edit->plan;
    auto& deletion_sectors=edit->deletion_sectors;
    auto& add_tree=edit->add_tree;
    auto& shared=edit->shared;
    edit->adding_shared=plan_shared_additions(path,image,iso_files,changes,
                                              plan,add_tree,sequential_vat,iso_only_remaster,
                                              mixed_scopes,&edit->mixed_udf_changes,
                                              fragmented_payload);
    const bool adding_shared=edit->adding_shared;
    // Never downgrade a failed fragmented retry to UDF-only or ROM
    // editing. The entire mirrored writable profile must still hold.
    need(!fragmented_payload || (adding_shared && plan.type1_fragmented_payload &&
                                 plan.type1_fixed_metadata),
         "fragmented shared retry requires a proven writable mirrored tree");
    if(sequential_vat && !adding_shared)return nullptr;
    const bool existing_shared=!adding_shared && std::any_of(changes.begin(),changes.end(),
        [&](const ArchiveChange& c){
            return iso_files.count(upper(edit_path(c.path)))!=0;
        });
    if(image.hybrid_system_area && !adding_shared && !existing_shared) {
        // Never downgrade a common namespace to a UDF-only addition
        // when the mirrored planner rejects an unsupported layout.
        const Disc udf(path);
        need(udf.format()=="UDF" &&
             std::any_of(udf.items().begin(),udf.items().end(),[&](const Item& item) {
                 return !item.directory && !iso_files.count(upper(item.path));
             }),
             "partitioned ISO/UDF requires coordinated or demonstrably split namespace");
    }
    if(existing_shared) {
        need(!image.iso_system_use,
             "shared ISO/UDF resize needs a plain ISO/Joliet bridge");
        const Disc udf(path);
        // Existing regular files can be relocated or unlinked without
        // changing image size on a validated rewritable Type-1 volume.
        // Keep the ordinary ROM and VAT coordinators separate.
        if(!sequential_vat &&
           std::all_of(changes.begin(),changes.end(),[](const ArchiveChange& c) {
               return !c.directory;
           })) {
            const auto info=inspect_udf_edit(path,true,image.hybrid_system_area);
            plan.type1_fixed_shared_existing=info.parser_compatible &&
                (info.partition_access_type==3 || info.partition_access_type==4) &&
                (info.allocation_bitmap != info.allocation_table);
            if(plan.type1_fixed_shared_existing && image.hybrid_system_area) {
                // The narrow existing-record route must independently
                // prove both original optical views, not trust a merged
                // Joliet listing that might conceal a primary alias.
                for(bool primary:{true,false}) {
                    const auto view=inspect_iso_namespace(path,primary);
                    need(view.format=="ISO 9660" || view.format=="Joliet",
                         "fixed partitioned shared edit requires plain ISO/Joliet");
                    std::set<std::string> seen;
                    for(const auto& item:view.items) {
                        const auto key=upper(item.path);
                        if(!image.boot_descriptor_lbas.empty() &&
                           !iso_files.count("BOOT.IMAGES") &&
                           (key=="BOOT.IMAGES" || key.starts_with("BOOT.IMAGES/")))continue;
                        const auto at=iso_files.find(key);
                        need(seen.insert(key).second && at!=iso_files.end() &&
                             item.directory==at->second->directory &&
                             (item.directory || iso_item_matches_sections(item,*at->second)),
                             "fixed partitioned shared edit has inconsistent optical views");
                    }
                    need(seen.size()==iso_files.size(),
                         "fixed partitioned shared edit lost an optical path");
                }
                plan.type1_fixed_partitioned=true;
            }
        }
        for(const auto& change:changes) {
            const auto key=edit_path(change.path);
            const auto found=iso_files.find(upper(key));
            need(found!=iso_files.end() && !found->second->directory &&
                 !change.directory &&
                 (change.remove || std::filesystem::is_regular_file(
                     std::filesystem::symlink_status(change.source))),
                 "shared ISO/UDF edits require existing regular files");
            const auto* node=found->second;
            const auto item=std::find_if(udf.items().begin(),udf.items().end(),
                [&](const Item& v){return v.path==key && !v.directory;});
            need(item!=udf.items().end() && node->sections.size()==1 &&
                 (plan.type1_fixed_shared_existing || item->extents.size()==1) &&
                 shared_physical_mapping(*item,*node,true),
                 "ISO and UDF original shared extents disagree");
            if(!change.remove) {
                const auto length=std::filesystem::file_size(change.source);
                need(length>0 && length<=0xffffffffull,
                     "shared replacement exceeds single ISO extent bounds");
            }
            protect_boot(*node,image.boot_lbas);
            if(image.hybrid_system_area)protect_hybrid_target(*node,image);
            for(const auto& [at,bytes]:image.boot_regions)
                need(!intersect(item->extents[0].offset,item->size,at,bytes),
                     "shared replacement overlaps boot data");
            if(plan.type1_fixed_shared_existing)
                validate_writable_shared_reclaim(image,iso_files,*node);
            need(node->record_at && (!image.joliet || node->joliet_record_at),
                 "missing shared ISO directory record location");
            shared.emplace(key,node);
            if(change.remove) {
                plan.shared_deletions.insert(key);
                plan_shared_iso_delete(image,*node,false,deletion_sectors);
                if(image.joliet)
                    plan_shared_iso_delete(image,*node,true,deletion_sectors);
            } else plan.shared_replacements.insert(key);
        }
        for(const auto& [key,node]:shared) {
            if(plan.shared_deletions.count(key))continue;
            auto add_field=[&](std::uint64_t at) {
                if(!deletion_sectors.count(at/block*block))
                    plan.metadata_writes.emplace_back(at+2,16);
            };
            add_field(node->record_at);
            if(image.joliet)add_field(node->joliet_record_at);
        }
        for(const auto& [sector,entry]:deletion_sectors)
            plan.metadata_writes.emplace_back(sector,entry.original.size());
    }
    if(adding_shared || !shared.empty()) {
        if(!plan.type1_fixed_shared_existing && !plan.type1_fixed_shared_add)
        for(const auto& [lba,vd]:image.descriptors) {
            (void)vd;
            plan.metadata_writes.emplace_back(std::uint64_t(lba)*block+80,8);
        }
        // Verify every planned record field is disjoint from immutable
        // payload, boot resources, path tables and existing UDF anchors.
        std::sort(plan.metadata_writes.begin(),plan.metadata_writes.end());
        std::uint64_t end=0;
        for(const auto& [at,bytes]:plan.metadata_writes) {
            need(at>=end && at<=image.size && bytes<=image.size-at,
                 "overlapping or invalid shared ISO metadata fields");
            end=at+bytes;
            for(const auto* ranges:{&image.boot_regions,&image.udf_metadata_regions,
                                   &image.iso_auxiliary_regions,
                                   &image.hybrid_protected_regions})
                for(const auto& [start,length]:*ranges)
                    need(!intersect(at,bytes,start,length),
                         "shared ISO metadata field overlaps protected data");
            for(const auto& [key,node]:iso_files) {
                (void)key;
                if(!node->directory)each_extent(*node,[&](auto start,auto length) {
                    need(!intersect(at,bytes,start,length),
                         "shared ISO metadata field overlaps a file payload");
                });
            }
        }
    }
    // ROM mastering may grow a validated MBR or protective-only GPT.
    // Do not alter the fixed-size allocator route on rewritable media.
    auto& mbr_append=edit->mbr_append;
    auto& gpt_append=edit->gpt_append;
    if(image.hybrid_system_area && !sequential_vat) {
        const auto info=inspect_udf_edit(path,true,true);
        if(info.parser_compatible && info.partition_access_type==1 &&
           !info.allocation_bitmap && !info.allocation_table) {
            HybridTailPlan snapshot;
            for(const auto& [key,node]:iso_files) {
                (void)key;
                each_extent(*node,[&](auto at,auto length) {
                    if(length)snapshot.original_extents.emplace_back(at,length);
                });
            }
            each_extent(*image.root,[&](auto at,auto length) {
                if(length)snapshot.original_extents.emplace_back(at,length);
            });
            for(const auto* ranges:{&image.boot_regions,&image.joliet_regions,
                                   &image.udf_metadata_regions,
                                   &image.iso_auxiliary_regions})
                snapshot.original_extents.insert(snapshot.original_extents.end(),
                                                 ranges->begin(),ranges->end());
            if(image.gpt_hybrid) {
                // The GPT metadata itself is intentionally relocated;
                // independent partition extents are not.
                const auto backup=image.read(image.size-512,512);
                const auto old_table=le64(backup,72)*512;
                for(const auto& range:image.hybrid_protected_regions)
                    if(range.first>=16ull*block && range.first<old_table)
                        snapshot.original_extents.push_back(range);
                gpt_append=plan_gpt_growth(image,snapshot,1,true);
                need(gpt_append->trailer_blocks<256,
                     "GPT backup is too large for separate UDF end anchor");
            } else {
                snapshot.original_extents.insert(snapshot.original_extents.end(),
                    image.hybrid_protected_regions.begin(),
                    image.hybrid_protected_regions.end());
                mbr_append=plan_mbr_growth(image,snapshot,1,true);
            }
        }
    }
    return edit;
}

void validate_bridge_metadata_stage(
        const std::filesystem::path& path,const std::filesystem::path& staged,
        const Image& image,BridgeMetadataEdit& edit,const EditProgress& progress) {
    const auto& gpt_append=edit.gpt_append;
    const auto& mbr_append=edit.mbr_append;
    const auto& plan=edit.plan;
    const auto& shared=edit.shared;
    const auto& iso_files=edit.iso_files;
    auto& add_tree=edit.add_tree;
    const auto& deletion_sectors=edit.deletion_sectors;
    const bool adding_shared=edit.adding_shared;
    std::optional<GptGrowthPlan> gpt_growth;
    std::optional<MbrGrowthPlan> mbr_growth;
    if(gpt_append && std::filesystem::file_size(staged)>image.size) {
        gpt_growth=*gpt_append;
        auto& growth=*gpt_growth;
        const auto bytes=std::filesystem::file_size(staged);
        need(bytes%block==0,"GPT/UDF mastering produced unaligned volume");
        set_gpt_growth_size(growth,bytes/block);
        {
            std::fstream out(staged,std::ios::in|std::ios::out|std::ios::binary);
            need(bool(out),"cannot update staged GPT/UDF metadata");
            write_gpt_growth(out,growth,image.size,bytes/block,progress);
            out.flush();
            need(bool(out),"staged GPT/UDF flush failed");
        }
    } else if(mbr_append && std::filesystem::file_size(staged)>image.size) {
        // UDF already verified the staged filesystem. Update only
        // the MBR container CHS/length before the independent ISO
        // validator authorizes the single atomic commit.
        mbr_growth=*mbr_append;
        auto& growth=*mbr_growth;
        growth.physical_size=std::filesystem::file_size(staged);
        const auto sectors=growth.physical_size/512u;
        need(growth.physical_size%block==0 &&
             sectors<=0xffffffffull &&
             (growth.physical_size/block)%growth.alignment_blocks==0,
             "UDF mastering did not honor MBR geometry");
        const auto cylinder=std::min<std::uint64_t>(
             sectors/growth.geometry_sectors-1,1023);
        auto& header=growth.mbr;
        header[growth.end_chs_at+1]=static_cast<unsigned char>(
            (header[growth.end_chs_at+1]&0x3fu)|((cylinder>>2)&0xc0u));
        header[growth.end_chs_at+2]=static_cast<unsigned char>(cylinder&0xffu);
        put(header,growth.length_at,static_cast<std::uint32_t>(sectors));
        edit_tick(progress);
        {
            std::fstream out(staged,std::ios::in|std::ios::out|std::ios::binary);
            need(bool(out),"cannot update staged MBR/UDF header");
            write(out,header);
            out.flush();
            need(bool(out),"staged MBR/UDF header flush failed");
        }
    }
    const auto* mbr=mbr_growth?&*mbr_growth:nullptr;
    const auto* gpt=gpt_growth?&*gpt_growth:nullptr;
    if(adding_shared)
        coordinate_shared_add_stage(path,staged,image,iso_files,plan,
                                    add_tree,progress,mbr,gpt);
    else if(shared.empty())
        protect_iso_udf_stage(path,staged,image,progress,mbr,gpt);
    else coordinate_shared_bridge_stage(path,staged,image,shared,plan,
                                        deletion_sectors,progress,mbr,gpt);
}

EditProtectedRanges bridge_metadata_protected_ranges(const Image& image) {
    // UDF may advertise free blocks that ISO9660 owns exclusively, e.g.
    // boot.catalog, BIOS/EFI image extents or a shared old ISO filename.
    // Exclude them *before* UDF's allocation scan so a new file uses a
    // genuinely unshared bitmap run rather than failing after a full copy.
    // All spans still go through the mandatory byte-exact staged guard.
    EditProtectedRanges immutable;
    immutable.emplace_back(0,256ull*block);
    immutable.insert(immutable.end(),image.hybrid_protected_regions.begin(),
                     image.hybrid_protected_regions.end());
    immutable.insert(immutable.end(),image.boot_regions.begin(),
                     image.boot_regions.end());
    immutable.insert(immutable.end(),image.udf_metadata_regions.begin(),
                     image.udf_metadata_regions.end());
    immutable.insert(immutable.end(),image.joliet_regions.begin(),
                     image.joliet_regions.end());
    immutable.insert(immutable.end(),image.iso_auxiliary_regions.begin(),
                     image.iso_auxiliary_regions.end());
    std::vector<const Node*> nodes{image.root.get()};
    for(std::size_t at=0;at<nodes.size();++at) {
        const auto* node=nodes[at];
        // ISO9660 multi-extent sections may live in unrelated blocks.
        // Protect the actual physical intervals, not the fictitious
        // contiguous range [first LBA, first LBA + logical file size).
        each_extent(*node,[&](auto start,auto length) {
            if(length)immutable.emplace_back(start,length);
        });
        for(const auto& child:node->children)
            nodes.push_back(child.get());
        need(nodes.size()<=200000,"ISO/UDF immutable namespace exceeds limit");
    }
    return immutable;
}

void execute_bridge_metadata_edit(const std::filesystem::path& path,
        Image& image,const std::vector<ArchiveChange>& changes,
        const EditProgress& progress,BridgeMetadataEdit& edit) {
    const auto immutable=bridge_metadata_protected_ranges(image);
    const CoordinatedIsoUpdate* coordinated=nullptr;
    if(edit.adding_shared || !edit.shared.empty())coordinated=&edit.plan;
    std::uint64_t mbr_alignment=0,gpt_trailer=0;
    if(edit.mbr_append)mbr_alignment=edit.mbr_append->alignment_blocks;
    if(edit.gpt_append)gpt_trailer=edit.gpt_append->trailer_blocks;
    const bool partitioned=image.hybrid_system_area;
    // The callback is invoked synchronously by edit_udf before commit.
    // The owning edit plan outlives this entire call, including rollback.
    const EditStageValidator validate=
        [&path,&image,&edit,&progress](const std::filesystem::path& staged) {
            validate_bridge_metadata_stage(path,staged,image,edit,progress);
        };
    image.file.close();
    edit_udf(path,changes,progress,true,validate,immutable,coordinated,
             partitioned,mbr_alignment,gpt_trailer);
}

// Initial shared-file VAT profile. The established ISO coordinator
// rewrites only explicitly planned ISO record fields and volume sizes.
// The VAT backend additionally requires all these fields to precede
// sector 256, outside the UDF descriptors and backing partition.
void edit_iso_vat_shared_bridge(const std::filesystem::path& path,Image& image,
        const std::vector<ArchiveChange>& changes,const EditProgress& progress) {
    auto edit=prepare_bridge_metadata_edit(path,image,changes);
    need(!edit->adding_shared && !edit->shared.empty() &&
         edit->shared.size()==changes.size() &&
         !edit->mbr_append && !edit->gpt_append,
         "VAT shared bridge supports existing regular-file replacements and removals only");
    // Require the actual extent to be independently visible in both
    // ISO views. A same-name but different-extent entry, a primary alias
    // of another name, or any extra payload alias is not this profile.
    for(bool primary:{true,false}) {
        const auto view=inspect_iso_namespace(path,primary);
        need(view.format=="ISO 9660" || view.format=="Joliet",
             "VAT shared bridge requires ordinary ISO/Joliet namespaces");
        for(const auto& [key,node]:edit->shared) {
            edit_tick(progress);
            const auto wanted=upper(key);
            std::size_t matches=0;
            const auto at=std::uint64_t(node->lba)*block;
            for(const auto& item:view.items) {
                if(upper(item.path)==wanted) {
                    need(!item.directory && item.size==node->size &&
                         item.extents.size()==1 && !item.extents[0].sparse &&
                         item.extents[0].offset==at &&
                         item.extents[0].length==node->size,
                         "VAT shared ISO view disagrees with UDF extent");
                    ++matches;
                } else {
                    for(const auto& e:item.extents)
                        need(e.sparse || !intersect(at,node->size,e.offset,e.length),
                             "VAT shared target aliases another ISO entry");
                }
            }
            need(matches==1,"VAT shared target missing or ambiguous in ISO view");
        }
    }
    auto immutable=bridge_metadata_protected_ranges(image);
    std::optional<GptGrowthPlan> gpt;
    if(image.gpt_hybrid) {
        // The primary and Joliet views may contain different independent
        // ISO-only resources. Include both before retiring the old GPT.
        for(bool primary:{true,false}) {
            const auto view=inspect_iso_namespace(path,primary);
            for(const auto& item:view.items)
                for(const auto& e:item.extents)
                    if(e.length && !e.sparse)immutable.emplace_back(e.offset,e.length);
        }
        gpt=plan_vat_gpt_bridge(image,immutable);
    }
    auto* owner=edit.get();
    const auto* gpt_plan=gpt?&*gpt:nullptr;
    const EditStageValidator validate=
        [&path,&image,&progress,owner,gpt_plan](const std::filesystem::path& staged) {
            coordinate_shared_bridge_stage(path,staged,image,owner->shared,
                owner->plan,owner->deletion_sectors,progress,nullptr,gpt_plan,true);
        };
    image.file.close();
    edit_udf(path,changes,progress,true,validate,immutable,&edit->plan,
             gpt_plan!=nullptr,0,gpt_plan?gpt_plan->trailer_blocks:0);
}

// Fully mirrored VAT trees use a fresh ISO directory/path-table
// reservation. This supports repeat edits even after the previous
// directory tree was appended inside the recorded partition.
// The first protection span covers the whole system area. Exclude
// only this synthetic blanket range from the geometry preflight;
// retain every real ISO/UDF/EFI/boot extent, even in the system area.
std::uint64_t vat_mbr_alignment(Image& image,const EditProtectedRanges& immutable) {
    if(!image.hybrid_system_area)return 0;
    need(!image.gpt_hybrid && !immutable.empty() &&
         immutable.front().first==0 && immutable.front().second==256ull*block,
         "missing VAT MBR system-area protection");
    HybridTailPlan tail;
    tail.original_extents.assign(std::next(immutable.begin()),immutable.end());
    return plan_mbr_growth(image,tail,1,true).alignment_blocks;
}
bool try_edit_iso_vat_mirrored_tree(const std::filesystem::path& path,Image& image,
        const std::vector<ArchiveChange>& changes,const EditProgress& progress,
        bool iso_only_remaster=false,const VatEditScopes* mixed_scopes=nullptr) {
    auto edit=prepare_bridge_metadata_edit(path,image,changes,true,iso_only_remaster,mixed_scopes);
    if(!edit)return false;
    const auto immutable=bridge_metadata_protected_ranges(image);
    std::optional<GptGrowthPlan> gpt;
    if(image.gpt_hybrid)gpt=plan_vat_gpt_bridge(image,immutable);
    const auto alignment=gpt?0u:vat_mbr_alignment(image,immutable);
    auto* owner=edit.get();
    const auto* gpt_plan=gpt?&*gpt:nullptr;
    const EditStageValidator validate=
        [&path,&image,&progress,owner,gpt_plan](const std::filesystem::path& staged) {
            coordinate_shared_add_stage(path,staged,image,owner->iso_files,
                owner->plan,owner->add_tree,progress,nullptr,gpt_plan,true);
        };
    image.file.close();
    const std::vector<ArchiveChange> no_udf_changes;
    const auto& udf_changes=mixed_scopes?edit->mixed_udf_changes:
        (iso_only_remaster?no_udf_changes:changes);
    edit_udf(path,udf_changes,progress,true,validate,
             immutable,&edit->plan,alignment!=0 || gpt_plan!=nullptr,alignment,
             gpt_plan?gpt_plan->trailer_blocks:0);
    return true;
}

// Sequential VAT media may grow only by appending a new transaction.
// This initial bridge profile intentionally supports disjoint top-level
// trees, not a mirrored namespace. All original ISO/El Torito bytes stay
// unchanged, including the original ISO VolumeSpaceSize. The UDF anchor
// at sector 256 discovers the VAT ICB at actual EOF.
GptGrowthPlan plan_vat_gpt_bridge(Image& image,const EditProtectedRanges& immutable) {
    need(image.gpt_hybrid && image.hybrid_system_area &&
         immutable.size()>=1+image.hybrid_protected_regions.size() &&
         image.hybrid_protected_regions.size()>=5,
         "missing VAT GPT protected geometry");
    const auto header=image.read(512,512);
    need(le64(header,72)==2 && le(header,80)==128 && le(header,84)==128,
         "VAT GPT requires a standard 128-entry partition array");
    // The ISO parser lists GPT metadata before partition data. Exclude
    // only its structural metadata entries from the relocation check.
    // Independent ISO/UDF/boot extents at those addresses remain in
    // the snapshot and therefore cannot be mistaken for GPT metadata.
    const auto& regions=image.hybrid_protected_regions;
    need(regions[0]==std::pair<std::uint64_t,std::uint64_t>{512,512} &&
         regions[1]==std::pair<std::uint64_t,std::uint64_t>{image.size-512,512} &&
         regions[2]==std::pair<std::uint64_t,std::uint64_t>{1024,16384} &&
         regions[3]==std::pair<std::uint64_t,std::uint64_t>{image.size-33*512,16384},
         "VAT GPT requires protective-only standard GPT geometry");
    HybridTailPlan tail;
    tail.original_extents.assign(immutable.begin()+1+regions.size(),immutable.end());
    tail.original_extents.insert(tail.original_extents.end(),regions.begin()+4,regions.end());
    auto plan=plan_gpt_growth(image,tail,1,true);
    need(plan.trailer_blocks==9 &&
         std::uint64_t(image.declared_volume_blocks)<=image.size/block-9,
         "VAT GPT backup must follow the recorded optical volume");
    return plan;
}
void validate_vat_gpt_bridge(const std::filesystem::path& staged,
                             const Image& before,GptGrowthPlan plan,bool remastered) {
    const auto size=std::filesystem::file_size(staged);
    need(size>before.size && size%block==0 && size/block>plan.trailer_blocks,
         "invalid staged VAT GPT size");
    set_gpt_growth_size(plan,size/block-plan.trailer_blocks);
    Image after(staged,true);
    auto expected=before.hybrid_protected_regions;
    expected[1].first=plan.new_header;
    expected[3].first=plan.new_table;
    need(after.udf_bridge && after.gpt_hybrid && after.hybrid_system_area &&
         after.hybrid_protected_regions==expected &&
         after.gpt_first_usable==before.gpt_first_usable &&
         after.gpt_last_usable==plan.new_table/512-1 &&
         after.boot_regions_bounded &&
         (remastered?after.declared_volume_blocks==plan.logical_blocks:
                     after.descriptors==before.descriptors) &&
         after.boot_regions==before.boot_regions &&
         after.boot_entries==before.boot_entries &&
         after.boot_lbas==before.boot_lbas &&
         after.boot_descriptor_lbas==before.boot_descriptor_lbas &&
         after.read(0,512)==plan.mbr && after.read(512,512)==plan.primary &&
         after.read(plan.new_header,512)==plan.backup &&
         after.read(plan.new_table,plan.entries.size())==plan.entries,
         "staged VAT GPT geometry differs from independent growth plan");
}

EditProtectedRanges merge_vat_bridge_ranges(EditProtectedRanges ranges,std::uint64_t size) {
    std::sort(ranges.begin(),ranges.end());
    EditProtectedRanges merged;
    for(const auto& [at,length]:ranges) {
        need(at<=size && length<=size-at,
             "VAT bridge protected extent outside recorded image");
        if(!length)continue;
        if(!merged.empty() && at<=merged.back().first+merged.back().second)
            merged.back().second=std::max(merged.back().first+merged.back().second,
                                         at+length)-merged.back().first;
        else merged.emplace_back(at,length);
    }
    return merged;
}
bool vat_bridge_range_disjoint(const EditProtectedRanges& merged,
                               std::uint64_t start,std::uint64_t length) {
    if(!length)return true;
    const auto at=std::lower_bound(merged.begin(),merged.end(),start,
        [](const auto& range,std::uint64_t offset) {
            return range.first+range.second<=offset;
        });
    return at==merged.end() || at->first>=start+length;
}

// Pure UDF-only transactions may append without changing the ISO tree.
// Keep this distinct from mixed shared-tree batches: placement must be
// proved from the original namespaces, not inferred from a missing name.
bool try_edit_iso_vat_independent_udf(const std::filesystem::path& path,
        Image& image,const Disc& udf,const std::vector<ArchiveChange>& changes,
        const EditProgress& progress) {
    if(!image.hybrid_system_area || changes.empty())return false;
    const auto iso=index_iso_tree(*image.root);
    std::map<std::string,const Item*> udf_paths;
    for(const auto& item:udf.items()) {
        edit_tick(progress);
        need(udf_paths.emplace(upper(item.path),&item).second,
             "ambiguous UDF path in VAT bridge");
    }
    std::map<std::string,bool> created;
    std::set<std::string> selected;
    for(const auto& change:changes) {
        const auto key=edit_path(change.path);
        const auto folded=upper(key);
        if(iso.count(folded))return false;
        if(!selected.insert(folded).second)return false;
        const auto found=udf_paths.find(folded);
        if(found!=udf_paths.end()) {
            if(found->second->path!=key)return false;
        } else {
            if(change.remove)return false;
            created.emplace(folded,change.directory);
        }
    }
    for(const auto& [key,directory]:created) {
        (void)directory;
        auto ancestor=key;
        for(;;) {
            const auto slash=ancestor.rfind('/');
            if(slash==std::string::npos)return false;
            ancestor.resize(slash);
            if(iso.count(ancestor))return false;
            const auto old=udf_paths.find(ancestor);
            if(old!=udf_paths.end()) {
                if(!old->second->directory)return false;
                break;
            }
            const auto added=created.find(ancestor);
            if(added==created.end() || !added->second)return false;
        }
    }
    // Do not replace the existing split-tree policy for new root paths.
    // The new profile is needed only if some original top-level paths
    // overlap between the two namespaces.
    std::set<std::string> roots;
    auto top=[](const std::string& key){return key.substr(0,key.find('/'));};
    for(const auto& [key,node]:iso) {
        (void)node;
        roots.insert(top(key));
    }
    if(std::none_of(udf_paths.begin(),udf_paths.end(),[&](const auto& entry) {
           return roots.count(top(entry.first))!=0;
       }))return false;
    // Both ISO views must prove that selected UDF-only paths really
    // are absent. A synthetic boot.images listing is reserved as well.
    auto immutable=bridge_metadata_protected_ranges(image);
    for(bool primary:{true,false}) {
        const auto view=inspect_iso_namespace(path,primary);
        need(view.format=="ISO 9660" || view.format=="Joliet",
             "independent VAT edit requires ordinary ISO/Joliet views");
        std::set<std::string> seen;
        for(const auto& item:view.items) {
            edit_tick(progress);
            const auto key=upper(item.path);
            if(!image.boot_descriptor_lbas.empty() && !iso.count("BOOT.IMAGES") &&
               (key=="BOOT.IMAGES" || key.starts_with("BOOT.IMAGES/"))) {
                need(!udf_paths.count(key) && !selected.count(key),
                     "UDF path collides with virtual boot namespace");
                continue;
            }
            const auto old=iso.find(key);
            need(seen.insert(key).second && old!=iso.end() &&
                 old->second->directory==item.directory,
                 "independent VAT edit requires matching ISO/Joliet paths");
            if(!item.directory) {
                const auto* n=old->second;
                need(iso_item_matches_sections(item,*n),
                     "independent VAT edit requires matching ISO/Joliet extents");
            }
            for(const auto& e:item.extents)
                if(e.length && !e.sparse)immutable.emplace_back(e.offset,e.length);
        }
        need(seen.size()==iso.size(),"independent VAT edit lost an ISO path");
    }
    if(!image.boot_descriptor_lbas.empty())
        for(const auto& key:selected)
            need(top(key)!="BOOT.IMAGES","independent VAT edit targets virtual boot namespace");
    // All UDF-only data must be disjoint from the entire protected ISO
    // layout. Shared files may overlap only their corresponding ISO
    // payload; an unrelated ISO-only extent alias is never independent.
    EditProtectedRanges iso_only_ranges;
    for(const auto& [key,node]:iso)
        if(!node->directory && !udf_paths.count(key))
            each_extent(*node,[&](auto at,auto length) {
                if(length)iso_only_ranges.emplace_back(at,length);
            });
    const auto iso_only=merge_vat_bridge_ranges(std::move(iso_only_ranges),image.size);
    std::optional<GptGrowthPlan> gpt;
    if(image.gpt_hybrid)gpt=plan_vat_gpt_bridge(image,immutable);
    const auto alignment=gpt?0u:vat_mbr_alignment(image,immutable);
    const auto merged=merge_vat_bridge_ranges(std::move(immutable),image.size);
    for(const auto& [key,item]:udf_paths) {
        edit_tick(progress);
        const auto found=iso.find(key);
        const bool shared=found!=iso.end();
        if(shared) {
            const auto* n=found->second;
            need(n->directory==item->directory,
                 "shared VAT path has conflicting type");
            if(!item->directory)
                need(shared_physical_mapping(*item,*n),
                     "shared VAT path has conflicting physical mapping");
        }
        for(const auto& e:item->extents) {
            if(e.sparse || !e.length)continue;
            need(e.offset<=image.size && e.length<=image.size-e.offset,
                 "VAT bridge UDF payload outside original image");
            need(vat_bridge_range_disjoint(shared?iso_only:merged,e.offset,e.length),
                 "independent VAT edit aliases protected ISO data");
        }
    }
    // No selected subtree may contain a shared ISO descendant. Check
    // exact prefix boundaries in the folded original ISO namespace.
    for(const auto& change:changes) {
        if(!change.remove)continue;
        const auto key=upper(edit_path(change.path));
        const auto prefix=key+"/";
        const auto hit=iso.lower_bound(prefix);
        need(hit==iso.end() || !hit->first.starts_with(prefix),
             "independent VAT removal would delete a shared path");
    }
    const auto* gpt_plan=gpt?&*gpt:nullptr;
    const EditStageValidator validate=[&image,gpt_plan](const std::filesystem::path& staged) {
        if(gpt_plan)validate_vat_gpt_bridge(staged,image,*gpt_plan);
        else validate_vat_bridge_envelope(staged,image,true);
    };
    image.file.close();
    edit_udf(path,changes,progress,true,validate,merged,nullptr,true,
             alignment,gpt_plan?gpt_plan->trailer_blocks:0);
    return true;
}

// Existing ISO-only payloads before the primary UDF anchor can be
// patched at equal length without modifying any VAT session. The UDF
// writer's read-only strict proof independently checks the physical
// partition, VRS, descriptor sequences and current VAT mapping.
bool try_edit_iso_vat_independent_iso_payloads(const std::filesystem::path& path,
        Image& image,const Disc& udf,const std::vector<ArchiveChange>& changes,
        const EditProgress& progress) {
    if(!image.hybrid_system_area || changes.empty() || changes.size()>4096)return false;
    {
        const auto initial=index_iso_tree(*image.root);
        std::set<std::string> udf_names;
        for(const auto& item:udf.items())udf_names.insert(upper(item.path));
        for(const auto& c:changes) {
            const auto key=upper(edit_path(c.path));
            const auto found=initial.find(key);
            if(c.remove || c.directory || found==initial.end() ||
               found->second->directory || udf_names.count(key))return false;
            // Equal-size pre-anchor replacements retain the existing
            // stricter byte-only route. Resizing or an appended ISO
            // payload needs a fresh tree and reserved data sectors.
            if(!std::filesystem::is_regular_file(std::filesystem::symlink_status(c.source)) ||
               std::filesystem::file_size(c.source)!=found->second->size ||
               !found->second->size || found->second->sections.size()!=1 ||
               found->second->lba>=256)return false;
        }
    }
    // Pin the source before the authoritative preflight and never
    // base a byte-write exemption on a stale caller-side namespace.
    EditTransaction tx(path);
    Image before(path,true);
    const Disc current(path);
    need(before.udf_bridge && before.hybrid_system_area && !before.iso_system_use &&
         before.boot_regions_bounded && current.format()=="UDF" &&
         current.udf_has_virtual_partition(),
         "ISO-only VAT patch requires a bounded sequential bridge");
    const auto index=index_iso_tree(*before.root);
    std::set<std::string> udf_names;
    for(const auto& item:current.items())
        need(udf_names.insert(upper(item.path)).second,
             "ambiguous UDF path in ISO-only VAT patch");
    std::map<std::string,const Node*> selected;
    std::vector<BridgePatch> patches;
    for(const auto& c:changes) {
        edit_tick(progress);
        const auto key=upper(edit_path(c.path));
        const auto found=index.find(key);
        need(found!=index.end() && !udf_names.count(key) &&
             !found->second->directory && selected.emplace(key,found->second).second,
             "ISO-only VAT target is missing, shared or ambiguous");
        const auto* node=found->second;
        need(node->size && node->sections.size()==1 &&
             node->sections.front().lba==node->lba &&
             node->sections.front().length==node->size,
             "ISO-only VAT target requires one nonempty physical extent");
        need(std::filesystem::is_regular_file(std::filesystem::symlink_status(c.source)) &&
             std::filesystem::file_size(c.source)==node->size,
             "ISO-only VAT replacement must be a regular file of exactly the original size");
        const auto at=std::uint64_t(node->lba)*block;
        const auto limit=std::uint64_t(before.declared_volume_blocks)*block;
        need(at>=std::uint64_t(before.terminator_lba+1)*block &&
             at<256ull*block && node->size<=256ull*block-at &&
             at<=limit && node->size<=limit-at,
             "ISO-only VAT target must be wholly before the UDF anchor");
        protect_boot(*node,before.boot_lbas);
        protect_hybrid_target(*node,before);
        patches.push_back({key,c.source,at,node->size});
    }
    const auto envelope=bridge_metadata_protected_ranges(before);
    const auto trailer=before.gpt_hybrid?
        plan_vat_gpt_bridge(before,envelope).trailer_blocks:0u;
    if(!trailer)(void)vat_mbr_alignment(before,envelope);
    EditProtectedRanges forbidden;
    forbidden.emplace_back(0,std::uint64_t(before.terminator_lba+1)*block);
    for(const auto* ranges:{&before.hybrid_protected_regions,&before.boot_regions,
                            &before.udf_metadata_regions,&before.iso_auxiliary_regions})
        forbidden.insert(forbidden.end(),ranges->begin(),ranges->end());
    // Protect the complete original directory tree, including root
    // and separate Joliet directory locations, not merely its listing.
    auto protect_node=[&](const Node& n,bool exempt) {
        if(!exempt)each_extent(n,[&](auto at,auto length) {
            if(length)forbidden.emplace_back(at,length);
        });
        if(before.joliet && n.directory) {
            need(n.joliet_record.size()>=34,"missing Joliet directory record");
            forbidden.emplace_back(std::uint64_t(le(n.joliet_record,2))*block,
                                    le(n.joliet_record,10));
        }
    };
    protect_node(*before.root,false);
    for(const auto& [key,node]:index)protect_node(*node,selected.count(key)!=0);
    for(const auto& item:current.items())
        for(const auto& e:item.extents)
            if(!e.sparse && e.length)forbidden.emplace_back(e.offset,e.length);
    // Independently parse both ISO views. A target must be the same
    // unique, single physical extent in each applicable view; all
    // other payloads, even differently named aliases, are immutable.
    auto check_views=[&](const std::filesystem::path& file,bool collect) {
        for(bool primary:{true,false}) {
            const auto view=inspect_iso_namespace(file,primary);
            need(view.format=="ISO 9660" || view.format=="Joliet",
                 "ISO-only VAT patch requires ordinary ISO/Joliet views");
            std::set<std::string> seen;
            for(const auto& item:view.items) {
                edit_tick(progress);
                const auto key=upper(item.path);
                if(!before.boot_descriptor_lbas.empty() && !index.count("BOOT.IMAGES") &&
                   (key=="BOOT.IMAGES" || key.starts_with("BOOT.IMAGES/"))) {
                    need(!selected.count(key),"ISO-only patch targets virtual boot data");
                    continue;
                }
                const auto original=index.find(key);
                need(seen.insert(key).second && original!=index.end() &&
                     original->second->directory==item.directory,
                     "ISO-only VAT patch requires matching ISO/Joliet paths");
                const auto* node=original->second;
                if(!item.directory) {
                    need(iso_item_matches_sections(item,*node),
                         "ISO-only VAT patch requires matching ISO/Joliet extents");
                }
                if(collect && !selected.count(key))
                    for(const auto& e:item.extents)
                        if(e.length && !e.sparse)forbidden.emplace_back(e.offset,e.length);
            }
            need(seen.size()==index.size(),"ISO-only VAT patch lost an ISO path");
        }
    };
    check_views(path,true);
    const auto merged=merge_vat_bridge_ranges(std::move(forbidden),before.size);
    std::sort(patches.begin(),patches.end(),[](const auto& a,const auto& b){return a.at<b.at;});
    EditProtectedRanges writes;
    std::uint64_t end=0;
    for(const auto& patch:patches) {
        need(end<=patch.at && vat_bridge_range_disjoint(merged,patch.at,patch.bytes),
             "ISO-only VAT payload aliases protected metadata or another file");
        writes.emplace_back(patch.at,patch.bytes);
        end=patch.at+patch.bytes;
    }
    validate_udf_vat_iso_payloads(path,writes,trailer,progress);
    tx.assert_source_unchanged();
    {
        auto out=prepare_iso_stage(tx,path,before.file,before.size,progress);
        for(const auto& patch:patches) {
            edit_tick(progress);
            std::ifstream input(patch.source,std::ios::binary);
            need(bool(input),"cannot open ISO-only replacement source");
            out.clear();out.seekp(static_cast<std::streamoff>(patch.at));
            need(bool(out),"cannot seek staged ISO-only payload");
            copy_bytes(input,out,patch.bytes,progress);
            need(input.peek()==std::char_traits<char>::eof(),
                 "ISO-only replacement source grew during staging");
        }
        out.flush();need(bool(out),"cannot flush ISO-only VAT stage");
    }
    before.file.close();
    image.file.close();
    {
        const Image after(tx.output,true);
        need(after.size==before.size && after.udf_bridge &&
             after.hybrid_system_area==before.hybrid_system_area &&
             after.gpt_hybrid==before.gpt_hybrid &&
             after.hybrid_protected_regions==before.hybrid_protected_regions &&
             after.descriptors==before.descriptors &&
             after.boot_regions==before.boot_regions &&
             after.boot_entries==before.boot_entries &&
             after.boot_lbas==before.boot_lbas &&
             after.boot_descriptor_lbas==before.boot_descriptor_lbas,
             "staged ISO-only VAT envelope changed");
    }
    check_views(tx.output,false);
    validate_udf_vat_iso_payloads(tx.output,writes,trailer,progress);
    OpticalEditGuard unchanged(before.size);
    end=0;
    for(const auto& patch:patches) {
        unchanged.protect(end,patch.at-end);
        end=patch.at+patch.bytes;
    }
    unchanged.protect(end,before.size-end);
    unchanged.verify(path,tx.output,progress);
    {
        std::ifstream staged(tx.output,std::ios::binary);
        need(bool(staged),"cannot reopen ISO-only VAT stage");
        Bytes a(256u*1024u),b(a.size());
        for(const auto& patch:patches) {
            std::ifstream source(patch.source,std::ios::binary);
            need(bool(source),"cannot reopen ISO-only replacement source");
            staged.clear();staged.seekg(static_cast<std::streamoff>(patch.at));
            need(bool(staged),"cannot seek staged ISO-only verification payload");
            for(auto left=patch.bytes;left;) {
                edit_tick(progress);
                const auto n=static_cast<std::streamsize>(std::min<std::uint64_t>(left,a.size()));
                source.read(reinterpret_cast<char*>(a.data()),n);
                staged.read(reinterpret_cast<char*>(b.data()),n);
                need(source.gcount()==n && staged.gcount()==n &&
                     std::memcmp(a.data(),b.data(),static_cast<std::size_t>(n))==0,
                     "staged ISO-only payload differs from source");
                left-=static_cast<std::uint64_t>(n);
            }
            need(source.peek()==std::char_traits<char>::eof(),
                 "ISO-only replacement grew during verification");
        }
    }
    tx.commit(progress);
    return true;
}

void edit_iso_vat_bridge(const std::filesystem::path& path,Image& image,
        const Disc& udf,const std::vector<ArchiveChange>& changes,
        const EditProgress& progress) {
    need(!image.iso_system_use &&
         image.boot_regions_bounded && udf.udf_has_virtual_partition(),
         "VAT bridge requires bounded plain ISO/Joliet");
    if(image.hybrid_system_area) {
        const auto mixed=classify_mixed_vat(index_iso_tree(*image.root),udf,changes,
                                             !image.boot_descriptor_lbas.empty());
        if(!mixed.empty()) {
            need(try_edit_iso_vat_mirrored_tree(path,image,changes,progress,false,&mixed),
                 "mixed VAT batch requires a fully validated common namespace");
            return;
        }
    }
    if(try_edit_iso_vat_independent_iso_payloads(path,image,udf,changes,progress))return;
    if(try_edit_iso_vat_independent_udf(path,image,udf,changes,progress))return;
    if(image.hybrid_system_area && !changes.empty()) {
        const auto index=index_iso_tree(*image.root);
        std::set<std::string> udf_names;
        for(const auto& item:udf.items())udf_names.insert(upper(item.path));
        const bool independent=std::all_of(changes.begin(),changes.end(),
            [&](const ArchiveChange& c) {
                const auto key=upper(edit_path(c.path));
                return !udf_names.count(key) && (index.count(key) || !c.remove);
            });
        if(independent && try_edit_iso_vat_mirrored_tree(path,image,changes,progress,true))return;
    }
    if(try_edit_iso_vat_mirrored_tree(path,image,changes,progress))return;
    {
        const auto index=index_iso_tree(*image.root);
        const bool shared=std::any_of(changes.begin(),changes.end(),
            [&](const ArchiveChange& c){return index.count(upper(edit_path(c.path)))!=0;});
        if(shared) {
            need(!image.hybrid_system_area || image.gpt_hybrid,
                 "MBR VAT shared edits require a supported mirrored namespace");
            edit_iso_vat_shared_bridge(path,image,changes,progress);
            return;
        }
    }
    std::set<std::string> iso_roots;
    auto top=[](const std::string& key) {
        return upper(key.substr(0,key.find('/')));
    };
    // Inspect both views separately, including aliases that the merged
    // Image tree may otherwise present under only one visible name.
    auto immutable=bridge_metadata_protected_ranges(image);
    for(bool primary:{true,false}) {
        const auto view=inspect_iso_namespace(path,primary);
        need(view.format=="ISO 9660" || view.format=="Joliet",
             "VAT bridge requires ordinary ISO/Joliet namespaces");
        for(const auto& item:view.items) {
            iso_roots.insert(top(item.path));
            for(const auto& e:item.extents)
                if(e.length && !e.sparse)immutable.emplace_back(e.offset,e.length);
        }
    }
    std::optional<GptGrowthPlan> gpt;
    if(image.gpt_hybrid)gpt=plan_vat_gpt_bridge(image,immutable);
    const auto mbr_alignment=gpt?0u:vat_mbr_alignment(image,immutable);
    const auto merged=merge_vat_bridge_ranges(std::move(immutable),image.size);
    for(const auto& item:udf.items()) {
        edit_tick(progress);
        need(!iso_roots.count(top(item.path)),
             "VAT bridge shared ISO/UDF namespace requires coordinated mastering");
        for(const auto& e:item.extents) {
            if(e.sparse || !e.length)continue;
            need(e.offset<=image.size && e.length<=image.size-e.offset,
                 "VAT bridge UDF payload outside original image");
            need(vat_bridge_range_disjoint(merged,e.offset,e.length),
                 "VAT bridge UDF payload overlaps protected ISO/boot data");
        }
    }
    for(const auto& change:changes)
        need(!iso_roots.count(top(edit_path(change.path))),
             "VAT bridge edit would change a protected ISO namespace");
    // Prefix verification in the VAT backend covers every original byte,
    // not just these ranges. Reparse the staged ISO/boot structures as an
    // additional independent contract; do NOT require ROM end anchors,
    // since a sequential VAT ICB, rather than AVDP, occupies the last LBA.
    const bool mbr=mbr_alignment!=0;
    const auto* gpt_plan=gpt?&*gpt:nullptr;
    const EditStageValidator validate=[&image,mbr,gpt_plan](const std::filesystem::path& staged) {
        if(gpt_plan)validate_vat_gpt_bridge(staged,image,*gpt_plan);
        else validate_vat_bridge_envelope(staged,image,mbr);
    };
    image.file.close();
    edit_udf(path,changes,progress,true,validate,merged,nullptr,
             mbr || gpt_plan!=nullptr,mbr_alignment,gpt_plan?gpt_plan->trailer_blocks:0);
}

// Fixed-size Sparable bridges, including validated MBR/GPT envelopes:
// private UDF edits, existing shared files and mirrored additions. Fragmented payloads
// use a fixed-size optical tree reservation. Never use the legacy
// payload-only shortcut: it cannot validate sparing tables or FE ownership.
void edit_iso_sparable_bridge(const std::filesystem::path& path,Image& image,
        const Disc& udf,const std::vector<ArchiveChange>& requested_changes,
        const EditProgress& progress,bool fragmented_payload=false) {
    auto changes=requested_changes;
    const bool rr_private=image.iso_system_use;
    need(image.boot_regions_bounded &&
         (!rr_private || (image.rr_bridge_preservable && image.susp_skip &&
                          *image.susp_skip==0)),
         "UDF Sparable Bridge requires bounded plain ISO/Joliet or recognized independent RRIP");
    const bool partitioned=image.hybrid_system_area;
    // Image construction has already validated the MBR and both GPT
    // copies, including CRCs and independently addressed partitions.
    // Every physical partition span remains immutable. Do not enable
    // growth or GPT relocation in this rewritable profile.
    auto immutable=bridge_metadata_protected_ranges(image);
    std::set<std::string> optical_paths;
    // Independent snapshots are required because the default reader
    // prefers RRIP even when primary_only is false. Enumerate literal
    // primary aliases, RRIP names and the actual Joliet tree separately.
    struct OpticalSnapshot {
        bool primary,ignore_rr;
        IsoNamespaceView view;
    };
    std::vector<OpticalSnapshot> rr_snapshots;
    const auto capture=[&](bool primary,bool ignore_rr,std::string_view expected) {
        auto view=inspect_iso_namespace(path,primary,ignore_rr);
        need(view.format==expected,
             "UDF Sparable Bridge cannot validate requested optical namespace");
        for(const auto& item:view.items) {
            optical_paths.insert(upper(item.path));
            for(const auto& e:item.extents)
                if(e.length && !e.sparse)
                    immutable.emplace_back(e.offset,e.length);
        }
        if(rr_private)rr_snapshots.push_back({primary,ignore_rr,std::move(view)});
    };
    if(rr_private) {
        capture(true,false,"Rock Ridge");
        capture(true,true,"ISO 9660");
        if(image.joliet)capture(false,true,"Joliet");
    } else {
        capture(true,false,"ISO 9660");
        capture(false,false,image.joliet?"Joliet":"ISO 9660");
    }
    const auto optical=index_iso_tree(*image.root);
    if(rr_private) {
        // The reader presents NM names, while Image retains ISO aliases.
        // Protect both names, all raw directories and all CE spans. Do
        // not allow any shared optical path or its subtree to be changed.
        for(const auto& [key,node]:optical) {
            (void)node;
            optical_paths.insert(key);
        }
        const auto conflicts=[&](std::string key) {
            if(optical_paths.count(key))return true;
            const auto prefix=key+"/";
            const auto descendant=optical_paths.lower_bound(prefix);
            if(descendant!=optical_paths.end() && descendant->starts_with(prefix))
                return true;
            for(auto slash=key.rfind('/');slash!=std::string::npos;
                slash=key.rfind('/')) {
                key.resize(slash);
                if(optical_paths.count(key))return true;
            }
            return false;
        };
        need(!rr_snapshots.empty(),"RRIP edit requires independent optical snapshots");
        // Shared RRIP authoring: a bounded batch of new files in a
        // completely mirrored namespace. Existing parent directories
        // must have identical paths in each literal optical view.
        const auto synthetic_boot=[&](const Item& item) {
            const auto key=upper(item.path);
            return !image.boot_descriptor_lbas.empty() &&
                   !optical.count("BOOT.IMAGES") &&
                   ((item.directory && key=="BOOT.IMAGES") ||
                    key.starts_with("BOOT.IMAGES/"));
        };
        const auto same_extent=[&](const Item& a,const Item& b) {
            if(image.has_multi_extent) {
                // A logical optical file may contain a chain of sections
                // while UDF splits adjacent allocation descriptors. Compare
                // their complete physical mapping in logical order.
                Node mapping;
                mapping.size=a.size;
                if(a.directory || a.extents.empty() || !a.inline_data.empty() ||
                   !a.direct_source.empty())return false;
                for(const auto& e:a.extents) {
                    if(e.sparse || !e.length || e.length>0xffffffffull ||
                       e.offset%block || e.offset/block>0xffffffffull)return false;
                    mapping.sections.push_back({static_cast<std::uint32_t>(e.offset/block),
                                                static_cast<std::uint32_t>(e.length)});
                }
                mapping.lba=mapping.sections.front().lba;
                return shared_physical_mapping(b,mapping);
            }
            return !a.directory && !b.directory && a.size && a.size==b.size &&
                   a.inline_data.empty() && b.inline_data.empty() &&
                   a.direct_source.empty() && b.direct_source.empty() &&
                   a.extents.size()==1 && b.extents.size()==1 &&
                   !a.extents.front().sparse && !b.extents.front().sparse &&
                   a.extents.front().offset==b.extents.front().offset &&
                   a.extents.front().length==a.size &&
                   b.extents.front().length==b.size;
        };
        const auto parent_path=[](const std::string& key) {
            const auto slash=key.rfind('/');
            return slash==std::string::npos?std::string{}:key.substr(0,slash);
        };
        const auto child_path=[](const std::string& parent,const std::string& leaf) {
            return parent.empty()?leaf:parent+"/"+leaf;
        };
        const auto new_optical_path=[&](const std::string& key) {
            const auto folded=upper(key);
            const auto prefix=folded+"/";
            const auto descendant=optical_paths.lower_bound(prefix);
            return !optical_paths.count(folded) &&
                   (descendant==optical_paths.end() || !descendant->starts_with(prefix)) &&
                   folded!="BOOT.IMAGES" && !folded.starts_with("BOOT.IMAGES/");
        };
        std::set<std::pair<std::string,bool>> rr_visible;
        for(const auto& item:rr_snapshots.front().view.items)
            rr_visible.emplace(item.path,item.directory);
        std::map<std::string,const Item*> udf_named;
        for(const auto& item:udf.items())udf_named.emplace(upper(item.path),&item);
        // Existing Level-3 images must use the independently mirrored
        // tree planner, including exact recursive directory selections.
        // The closure is expanded below before any allocation or write.
        const bool level3_existing=image.has_multi_extent;
        if(level3_existing)
            need(!fragmented_payload && !changes.empty() &&
                 std::all_of(changes.begin(),changes.end(),[&](const ArchiveChange& change) {
                     const auto key=edit_path(change.path);
                     const auto found=udf_named.find(upper(key));
                     if(found==udf_named.end())
                         return !change.remove && (change.directory ||
                             std::filesystem::is_regular_file(
                                 std::filesystem::symlink_status(change.source)));
                     if(found->second->path!=key)return false;
                     if(found->second->directory)return change.remove;
                     return !change.directory &&
                            (change.remove || std::filesystem::is_regular_file(
                                std::filesystem::symlink_status(change.source)));
                 }),"existing RRIP Level-3 input requires exact mirrored edits");
        // Keep the established single-record delete-only planner for
        // non-Level-3 images. Section chains use the expanded tree planner,
        // which verifies every optical view and the exact UDF closure.
        const bool rr_directory_removal=std::any_of(changes.begin(),changes.end(),
            [&](const ArchiveChange& change) {
                const auto found=udf_named.find(upper(edit_path(change.path)));
                return change.remove && found!=udf_named.end() &&
                       found->second->directory && conflicts(found->first);
            });
        const bool rr_mixed_tree_removal=rr_directory_removal &&
            (level3_existing || std::any_of(changes.begin(),changes.end(),
                [&](const ArchiveChange& change) {
                    return !change.remove && !udf_named.count(upper(edit_path(change.path)));
                }));
        if(rr_directory_removal && !rr_mixed_tree_removal) {
            need(!image.rr_bridge_has_hardlinks &&
                 (!image.joliet || image.rr_bridge_joliet_root) &&
                 udf.items().size()<=4096 && udf_named.size()==udf.items().size() &&
                 udf.items().size()==optical.size(),
                 "RRIP recursive deletion requires a bounded mirrored namespace");
            std::set<std::string> selected,deleted;
            for(const auto& change:changes) {
                edit_tick(progress);
                const auto key=edit_path(change.path);
                const auto found=udf_named.find(upper(key));
                need(change.remove && found!=udf_named.end() &&
                     found->second->path==key &&
                     (!change.directory || found->second->directory) &&
                     selected.insert(key).second,
                     "RRIP recursive deletion requires distinct existing delete targets");
                deleted.insert(key);
                if(found->second->directory) {
                    const auto prefix=upper(key)+"/";
                    for(auto it=udf_named.lower_bound(prefix);
                        it!=udf_named.end() && it->first.starts_with(prefix);++it) {
                        need(it->second->path.starts_with(key+"/"),
                             "RRIP recursive deletion has ambiguous descendant names");
                        deleted.insert(it->second->path);
                    }
                }
            }
            // Image::pair may replace primary Node::logical with the
            // Joliet name. The raw identifier still belongs to its own
            // namespace. Build independent literal indices for matching
            // the reader's ignore-RR snapshots; never use paired names.
            const auto literal_index=[&](const Node& root,bool joliet) {
                IsoNodeIndex result;
                const auto gather=[&](auto&& self,const Node& parent,
                                      const std::string& prefix)->void {
                    for(const auto& child:parent.children) {
                        const auto leaf=decode(child->identifier,joliet,child->directory);
                        const auto key=child_path(prefix,leaf);
                        need(result.emplace(upper(key),child.get()).second,
                             "RRIP deletion has ambiguous literal identifiers");
                        if(child->directory)self(self,*child,key);
                    }
                };
                gather(gather,root,"");
                return result;
            };
            const auto primary_literal=literal_index(*image.root,false);
            const auto supplementary=image.joliet?
                literal_index(*image.rr_bridge_joliet_root,true):IsoNodeIndex{};
            const unsigned views=image.joliet?2u:1u;
            std::array<std::set<const Node*>,2> removed_nodes;
            std::vector<std::set<std::string>> removed_names(rr_snapshots.size());
            for(std::size_t i=0;i<rr_snapshots.size();++i) {
                const auto& snapshot=rr_snapshots[i];
                const auto& nodes=snapshot.primary?primary_literal:supplementary;
                std::set<std::string> seen;
                std::set<const Node*> seen_nodes;
                for(const auto& item:snapshot.view.items) {
                    edit_tick(progress);
                    if(synthetic_boot(item))continue;
                    const Item* matched=nullptr;
                    for(const auto& candidate:udf.items()) {
                        if((item.directory && candidate.directory && item.path==candidate.path) ||
                           (same_extent(item,candidate) &&
                            parent_path(item.path)==parent_path(candidate.path))) {
                            need(!matched,"RRIP deletion has ambiguous optical allocation");
                            matched=&candidate;
                        }
                    }
                    need(matched && seen.insert(matched->path).second &&
                         (snapshot.view.format!="Rock Ridge" || item.path==matched->path),
                         "RRIP deletion requires matching directory paths and file mappings");
                    const bool remove=deleted.count(matched->path)!=0;
                    if(remove)removed_names[i].insert(item.path);
                    if(snapshot.ignore_rr) {
                        const auto node=nodes.find(upper(item.path));
                        need(node!=nodes.end() && seen_nodes.insert(node->second).second &&
                             node->second->directory==item.directory &&
                             (item.directory || iso_item_matches_sections(item,*node->second)),
                             "RRIP deletion lacks a unique literal directory record");
                        if(remove)removed_nodes[snapshot.primary?0:1].insert(node->second);
                    }
                }
                need(seen.size()==udf.items().size() &&
                     removed_names[i].size()==deleted.size() &&
                     (!snapshot.ignore_rr || seen_nodes.size()==nodes.size()),
                     "RRIP deletion has incomplete optical namespace coverage");
            }
            for(unsigned view=0;view<views;++view)
                need(removed_nodes[view].size()==deleted.size(),
                     "RRIP deletion has incomplete literal tree coverage");
            // The UDF allocator independently verifies ownership. Also
            // disallow a removed file that overlaps any optical directory,
            // boot resource, auxiliary metadata or another file's sectors.
            std::vector<std::pair<std::uint64_t,std::uint64_t>> payloads;
            for(const auto& item:udf.items()) {
                if(item.directory)continue;
                need(item.extents.size()==1 && !item.extents.front().sparse &&
                     item.size && item.size<=0xffffffffull &&
                     item.extents.front().length==item.size,
                     "RRIP recursive deletion requires single-record external files");
                const auto at=item.extents.front().offset;
                const auto span=(item.size+block-1)/block*block;
                need(at>=257ull*block && at%block==0 && at<=image.size &&
                     span<=image.size-at,"RRIP deletion payload outside optical volume");
                payloads.emplace_back(at,span);
                if(!deleted.count(item.path))continue;
                const auto disjoint=[&](std::uint64_t start,std::uint64_t length) {
                    need(!intersect(at,span,start,length),
                         "RRIP deletion payload aliases protected optical metadata");
                };
                for(const auto* ranges:{&image.boot_regions,&image.udf_metadata_regions,
                                        &image.iso_auxiliary_regions,&image.hybrid_protected_regions,
                                        &image.joliet_directory_regions})
                    for(const auto& [start,length]:*ranges)disjoint(start,length);
                each_extent(*image.root,disjoint);
                for(const auto& [key,node]:optical) {
                    (void)key;
                    if(node->directory)each_extent(*node,disjoint);
                }
            }
            std::sort(payloads.begin(),payloads.end());
            for(std::size_t i=1;i<payloads.size();++i)
                need(payloads[i-1].first+payloads[i-1].second<=payloads[i].first,
                     "RRIP deletion has overlapping file allocations");
            CoordinatedIsoUpdate plan;
            plan.type1_fixed_shared_existing=true;
            plan.type1_fixed_shared_add=true;
            plan.type1_fragmented_payload=true;
            plan.type1_fixed_partitioned=partitioned;
            FixedIsoMetadataReservation reservation;
            reservation.limit_lba=image.joliet?
                std::min(image.primary_volume_blocks,image.supplementary_volume_blocks):
                image.primary_volume_blocks;
            plan.type1_fixed_metadata=&reservation;
            changes.clear();
            for(const auto& key:deleted) {
                const auto* item=udf_named.at(upper(key));
                changes.push_back({key,{},true,item->directory});
                plan.shared_deletions.insert(key);
            }
            // Keep old directories and path tables intact; patch only
            // surviving directories with removed children or new PX counts.
            struct DeletePatch {
                Bytes original;
                std::vector<Bytes> records;
                std::vector<std::size_t> offsets;
                std::set<std::size_t> removed;
            };
            std::map<const Node*,DeletePatch> patches;
            const auto be32=[](const Bytes& b,std::size_t at) {
                return (std::uint32_t(b[at])<<24)|(std::uint32_t(b[at+1])<<16)|
                       (std::uint32_t(b[at+2])<<8)|b[at+3];
            };
            const auto mapping_matches=[&](const Bytes& entry,const Node& node) {
                return entry.size()>=34 && (entry[25]&2u) &&
                       le(entry,2)==node.lba && be32(entry,6)==node.lba &&
                       le(entry,10)==node.size && be32(entry,14)==node.size;
            };
            const auto get_patch=[&](const Node& node)->DeletePatch& {
                const auto found=patches.find(&node);
                if(found!=patches.end())return found->second;
                need(node.directory && node.size && node.size%block==0 &&
                     node.size<=16u*block,
                     "RRIP deletion needs bounded sector-aligned surviving directories");
                const auto at=std::uint64_t(node.lba)*block;
                unsigned owners=0;
                const auto owner=[&](const Node& other) {
                    each_extent(other,[&](auto start,auto length) {
                        if(!intersect(at,node.size,start,length))return;
                        need(&other==&node && start==at && length==node.size,
                             "RRIP deletion directory overlaps another optical extent");
                        ++owners;
                    });
                };
                owner(*image.root);
                for(const auto& [key,other]:optical){(void)key;owner(*other);}
                if(image.joliet) {
                    owner(*image.rr_bridge_joliet_root);
                    for(const auto& [key,other]:supplementary){(void)key;owner(*other);}
                }
                need(owners==1,"RRIP deletion directory ownership is ambiguous");
                for(const auto* ranges:{&image.boot_regions,&image.udf_metadata_regions,
                                        &image.iso_auxiliary_regions,&image.hybrid_protected_regions})
                    for(const auto& [start,length]:*ranges)
                        need(!intersect(at,node.size,start,length),
                             "RRIP deletion directory overlaps protected metadata");
                DeletePatch patch;
                patch.original=image.read(at,static_cast<std::size_t>(node.size));
                for(std::size_t sector=0;sector<patch.original.size();sector+=block) {
                    edit_tick(progress);
                    const auto end=sector+block;
                    auto pos=sector;
                    while(pos<end && patch.original[pos]) {
                        const auto n=std::size_t(patch.original[pos]);
                        need(n>=34 && n<=end-pos,
                             "RRIP deletion has invalid directory record");
                        patch.offsets.push_back(pos);
                        patch.records.emplace_back(patch.original.begin()+static_cast<std::ptrdiff_t>(pos),
                            patch.original.begin()+static_cast<std::ptrdiff_t>(pos+n));
                        pos+=n;
                    }
                    need(std::all_of(patch.original.begin()+static_cast<std::ptrdiff_t>(pos),
                                     patch.original.begin()+static_cast<std::ptrdiff_t>(end),
                                     [](auto value){return value==0;}),
                         "RRIP deletion directory has nonzero sector padding");
                }
                need(patch.records.size()==node.children.size()+2 &&
                     directory_identifier(patch.records[0])==Bytes{0} &&
                     directory_identifier(patch.records[1])==Bytes{1} &&
                     mapping_matches(patch.records[0],node) &&
                     mapping_matches(patch.records[1],node.parent?*node.parent:node),
                     "RRIP deletion directory has inconsistent dot records");
                for(std::size_t i=2;i<patch.records.size();++i)
                    need(patch.records[i]==node.children[i-2]->record &&
                         std::uint64_t(node.children[i-2]->record_at)==at+patch.offsets[i],
                         "RRIP deletion directory does not match literal tree");
                plan.metadata_writes.emplace_back(at,node.size);
                return patches.emplace(&node,std::move(patch)).first->second;
            };
            const auto incoming=[&](const Node& node,DeletePatch& patch) {
                need(node.parent && node.record_at>=std::uint64_t(node.parent->lba)*block,
                     "RRIP deletion lacks incoming record location");
                const auto at=node.record_at-std::uint64_t(node.parent->lba)*block;
                const auto found=std::find(patch.offsets.begin()+2,patch.offsets.end(),at);
                need(found!=patch.offsets.end(),"RRIP deletion lost incoming record");
                const auto index=static_cast<std::size_t>(found-patch.offsets.begin());
                need(node.record.size()==patch.records[index].size() &&
                     std::equal(node.record.begin(),node.record.end(),
                                patch.original.begin()+static_cast<std::ptrdiff_t>(at)),
                     "RRIP deletion incoming record differs from original");
                return index;
            };
            const auto update_px=[&](Bytes& r,std::uint32_t before,std::uint32_t after) {
                bool seen=false;
                const auto id=std::size_t(r[32]);
                for(auto at=33+id+(id%2==0?1u:0u);at<r.size() && r[at];) {
                    need(r.size()-at>=4,"RRIP deletion has truncated SUSP entry");
                    const auto n=std::size_t(r[at+2]);
                    need(n>=4 && n<=r.size()-at,"RRIP deletion has invalid SUSP entry");
                    need(!(r[at]=='C' && r[at+1]=='E'),
                         "RRIP deletion PX continuation requires a specialized writer");
                    if(r[at]=='P' && r[at+1]=='X') {
                        need(!seen && (n==36 || n==44) &&
                             (le(r,at+4)&0170000u)==0040000u &&
                             le(r,at+12)==before && be32(r,at+16)==before,
                             "RRIP deletion PX link count differs from tree");
                        both(r,at+12,after);seen=true;
                    }
                    if(r[at]=='S' && r[at+1]=='T')break;
                    at+=n;
                }
            };
            std::array<Bytes,2> little,big;
            std::array<std::uint64_t,2> table_blocks{};
            const auto table_data=[&](unsigned view,bool big_endian,bool exclude) {
                struct Entry {const Node* node;std::uint32_t parent;};
                const auto* root=view?image.rr_bridge_joliet_root.get():image.root.get();
                std::vector<Entry> order{{root,1}};
                for(std::size_t i=0;i<order.size();++i) {
                    std::vector<const Node*> children;
                    for(const auto& child:order[i].node->children)
                        if(child->directory && (!exclude || !removed_nodes[view].count(child.get())))
                            children.push_back(child.get());
                    std::sort(children.begin(),children.end(),[](const Node* a,const Node* b) {
                        return iso_identifier_less(a->identifier,b->identifier);
                    });
                    for(std::size_t k=1;k<children.size();++k)
                        need(iso_identifier_less(children[k-1]->identifier,children[k]->identifier),
                             "RRIP deletion has ambiguous directory identifiers");
                    for(const auto* child:children)
                        order.push_back({child,static_cast<std::uint32_t>(i+1)});
                    need(order.size()<=65535,"RRIP deletion path table entry budget exceeded");
                }
                Bytes result;
                for(const auto& entry:order) {
                    const auto id=entry.node==root?Bytes{0}:entry.node->identifier;
                    need(!id.empty() && id.size()<=255,"RRIP deletion has invalid path identifier");
                    const auto at=result.size();
                    const auto n=8+id.size()+id.size()%2;
                    need(at<=32u*block && n<=32u*block-at,
                         "RRIP deletion path table byte budget exceeded");
                    result.resize(at+n,0);
                    result[at]=static_cast<unsigned char>(id.size());
                    put(result,at+2,entry.node->lba,4,big_endian);
                    put(result,at+6,entry.parent,2,big_endian);
                    std::copy(id.begin(),id.end(),result.begin()+static_cast<std::ptrdiff_t>(at+8));
                }
                return result;
            };
            auto expected_descriptors=image.descriptors;
            for(unsigned view=0;view<views;++view) {
                const auto& removed=removed_nodes[view];
                std::map<const Node*,std::size_t> lost_subdirs;
                for(const auto* node:removed) {
                    edit_tick(progress);
                    need(node->parent,"RRIP deletion cannot remove the optical root");
                    if(removed.count(node->parent))continue;
                    auto& patch=get_patch(*node->parent);
                    need(patch.removed.insert(incoming(*node,patch)).second,
                         "RRIP deletion selected duplicate directory record");
                    if(!view && node->directory)++lost_subdirs[node->parent];
                }
                for(const auto& [parent,lost]:lost_subdirs) {
                    const auto count=rr_subdirs(*parent);
                    need(lost<=count && count<=65533,"RRIP deletion link count is invalid");
                    const auto before=static_cast<std::uint32_t>(2+count);
                    const auto after=static_cast<std::uint32_t>(before-lost);
                    auto& patch=get_patch(*parent);
                    update_px(patch.records[0],before,after);
                    if(!parent->parent)update_px(patch.records[1],before,after);
                    else {
                        auto& up=get_patch(*parent->parent);
                        update_px(up.records[incoming(*parent,up)],before,after);
                    }
                    for(const auto& child:parent->children)
                        if(child->directory && !removed.count(child.get()))
                            update_px(get_patch(*child).records[1],before,after);
                }
                const auto vd=std::find_if(expected_descriptors.begin(),expected_descriptors.end(),
                    [&](const auto& d){return (d.second[0]==2?1u:0u)==view;});
                need(vd!=expected_descriptors.end(),"RRIP deletion lacks volume descriptor");
                const auto& v=vd->second;
                const auto original_le=table_data(view,false,false);
                const auto original_be=table_data(view,true,false);
                need(le(v,132)==original_le.size() && be32(v,136)==original_be.size(),
                     "RRIP deletion original path table size differs from tree");
                for(const auto offset:{140u,144u,148u,152u}) {
                    const bool big_endian=offset>=148;
                    const auto lba=big_endian?be32(v,offset):le(v,offset);
                    need(lba || offset==144u || offset==152u,
                         "RRIP deletion lacks mandatory path table");
                    if(lba) {
                        const auto& original=big_endian?original_be:original_le;
                        need(lba<le(v,80) && original.size()<=std::uint64_t(le(v,80)-lba)*block &&
                             image.read(std::uint64_t(lba)*block,original.size())==original,
                             "RRIP deletion original path table differs from tree");
                    }
                }
                little[view]=table_data(view,false,true);
                big[view]=table_data(view,true,true);
                need(little[view].size()==big[view].size(),
                     "RRIP deletion new path table size mismatch");
                table_blocks[view]=(little[view].size()+block-1)/block;
                plan.iso_metadata_blocks+=2*table_blocks[view];
                plan.metadata_writes.emplace_back(std::uint64_t(vd->first)*block+132,24);
            }
            std::map<std::uint64_t,Bytes> expected_sectors;
            for(const auto& [node,patch]:patches) {
                Bytes data(patch.original.size(),0);
                std::size_t pos=0,sector=0;
                for(std::size_t i=0;i<patch.records.size();++i) {
                    const auto start=patch.offsets[i]/block*block;
                    if(i==0 || start!=sector){sector=start;pos=start;}
                    if(patch.removed.count(i))continue;
                    const auto& rec=patch.records[i];
                    need(pos<=sector+block && rec.size()<=sector+block-pos,
                         "RRIP deletion record exceeds original sector");
                    std::copy(rec.begin(),rec.end(),data.begin()+static_cast<std::ptrdiff_t>(pos));
                    pos+=rec.size();
                }
                need(expected_sectors.emplace(std::uint64_t(node->lba)*block,std::move(data)).second,
                     "RRIP deletion has repeated directory write");
            }
            std::sort(plan.metadata_writes.begin(),plan.metadata_writes.end());
            std::uint64_t end=0;
            for(const auto& [at,length]:plan.metadata_writes) {
                need(at>=end && at<=image.size && length<=image.size-at,
                     "RRIP deletion metadata writes overlap");
                end=at+length;
            }
            OpticalEditGuard guard(image.size);
            for(const auto& [at,length]:immutable)guard.protect(at,length);
            const EditStageValidator validate=[&](const std::filesystem::path& staged) {
                protect_iso_udf_stage(path,staged,image,progress);
                guard.verify(path,staged,progress);
                const Disc final_udf(staged);
                need(final_udf.format()=="UDF" && final_udf.udf_has_sparable_partition() &&
                     final_udf.items().size()+deleted.size()==udf.items().size(),
                     "RRIP deletion staged UDF namespace differs");
                for(const auto& item:final_udf.items())
                    need(!deleted.count(item.path) && udf_named.count(upper(item.path)) &&
                         udf_named.at(upper(item.path))->path==item.path,
                         "RRIP deletion staged UDF contains unexpected path");
                const auto first=reservation.first_lba;
                need(first>=257 && first<=reservation.limit_lba &&
                     plan.iso_metadata_blocks<=reservation.limit_lba-first,
                     "RRIP deletion path reservation exceeds optical volume");
                for(const auto& [at,length]:immutable)
                    need(!intersect(first*block,plan.iso_metadata_blocks*block,at,length),
                         "RRIP deletion reservation overlaps protected data");
                std::fstream out(staged,std::ios::binary|std::ios::in|std::ios::out);
                need(bool(out),"cannot open staged RRIP deletion");
                auto replace=[&](std::uint64_t at,const Bytes& old,const Bytes& data) {
                    edit_tick(progress);
                    need(old.size()==data.size(),"RRIP deletion write length mismatch");
                    Bytes actual(old.size());
                    out.clear();out.seekg(static_cast<std::streamoff>(at));
                    out.read(reinterpret_cast<char*>(actual.data()),static_cast<std::streamsize>(actual.size()));
                    need(bool(out) && actual==old,"RRIP deletion original bytes changed");
                    out.clear();out.seekp(static_cast<std::streamoff>(at));write(out,data);
                };
                for(const auto& [node,patch]:patches) {
                    const auto at=std::uint64_t(node->lba)*block;
                    replace(at,patch.original,expected_sectors.at(at));
                }
                auto next=first;
                for(unsigned view=0;view<views;++view) {
                    const auto size=static_cast<std::uint32_t>(little[view].size());
                    const auto lba=static_cast<std::uint32_t>(next);
                    const auto big_lba=static_cast<std::uint32_t>(next+table_blocks[view]);
                    for(unsigned order=0;order<2;++order) {
                        auto data=order?big[view]:little[view];
                        data.resize(static_cast<std::size_t>(table_blocks[view]*block),0);
                        const auto at=std::uint64_t(order?big_lba:lba)*block;
                        replace(at,Bytes(data.size(),0),data);
                        need(expected_sectors.emplace(at,std::move(data)).second,
                             "RRIP deletion repeated path table write");
                    }
                    auto vd=std::find_if(expected_descriptors.begin(),expected_descriptors.end(),
                        [&](const auto& d){return (d.second[0]==2?1u:0u)==view;});
                    const auto old=vd->second;
                    both(vd->second,132,size);
                    put(vd->second,140,lba);put(vd->second,144,0);
                    put(vd->second,148,big_lba,4,true);put(vd->second,152,0);
                    replace(std::uint64_t(vd->first)*block+132,
                            Bytes(old.begin()+132,old.begin()+156),
                            Bytes(vd->second.begin()+132,vd->second.begin()+156));
                    next+=2*table_blocks[view];
                }
                need(next-first==plan.iso_metadata_blocks,
                     "RRIP deletion path reservation mismatch");
                out.flush();need(bool(out),"cannot flush staged RRIP deletion");out.close();
                Image checked(staged,true);
                need(checked.udf_bridge && checked.iso_system_use && checked.rr_bridge_preservable &&
                     checked.boot_regions_bounded && checked.descriptors==expected_descriptors &&
                     checked.boot_regions==image.boot_regions && checked.boot_entries==image.boot_entries &&
                     checked.boot_lbas==image.boot_lbas &&
                     checked.boot_descriptor_lbas==image.boot_descriptor_lbas,
                     "RRIP deletion changed optical envelope");
                verify_fixed_partition_envelope(path,staged,image,checked,progress);
                for(const auto& [at,data]:expected_sectors)
                    need(checked.read(at,data.size())==data,
                         "RRIP deletion staged bytes differ from plan");
                OpticalEditGuard final_guard(image.size);
                for(const auto& [at,length]:immutable) {
                    auto pos=at;
                    const auto limit=at+length;
                    for(const auto& [field,bytes]:plan.metadata_writes) {
                        if(field+bytes<=pos)continue;
                        if(field>=limit)break;
                        if(field>pos)final_guard.protect(pos,field-pos);
                        pos=std::max(pos,field+bytes);
                        if(pos>=limit)break;
                    }
                    if(pos<limit)final_guard.protect(pos,limit-pos);
                }
                final_guard.verify(path,staged,progress);
                for(std::size_t i=0;i<rr_snapshots.size();++i) {
                    const auto& snapshot=rr_snapshots[i];
                    const auto actual=inspect_iso_namespace(staged,snapshot.primary,snapshot.ignore_rr);
                    std::vector<const Item*> survivors;
                    for(const auto& item:snapshot.view.items)
                        if(!removed_names[i].count(item.path))survivors.push_back(&item);
                    need(actual.format==snapshot.view.format && actual.items.size()==survivors.size() &&
                         std::equal(actual.items.begin(),actual.items.end(),survivors.begin(),
                            [](const Item& a,const Item* b) {
                                return a.path==b->path && a.directory==b->directory &&
                                    a.size==b->size && a.attributes==b->attributes &&
                                    a.dos_time==b->dos_time && a.inline_data==b->inline_data &&
                                    a.extents.size()==b->extents.size() &&
                                    std::equal(a.extents.begin(),a.extents.end(),b->extents.begin(),
                                        [](const Extent& x,const Extent& y) {
                                            return x.offset==y.offset && x.length==y.length &&
                                                   x.sparse==y.sparse;
                                        });
                            }),"RRIP deletion changed an unrelated optical item");
                }
            };
            image.file.close();
            edit_udf(path,changes,progress,true,validate,immutable,&plan,partitioned);
            return;
        }
        // Expand recursive selections only once, before the shared
        // mixed planner. Both the ISO views and the strict UDF parser
        // must independently prove the complete deletion closure.
        if(rr_mixed_tree_removal) {
            need(!image.rr_bridge_has_hardlinks && udf.items().size()<=4096 &&
                 udf_named.size()==udf.items().size() && udf.items().size()==optical.size(),
                 "mixed RRIP tree deletion requires a bounded mirrored namespace");
            std::set<std::string> selections;
            std::map<std::string,ArchiveChange> expanded;
            std::vector<ArchiveChange> other;
            for(const auto& change:changes) {
                edit_tick(progress);
                const auto key=edit_path(change.path);
                need(selections.insert(upper(key)).second,
                     "mixed RRIP tree deletion has duplicate or case-colliding requests");
                if(!change.remove) {
                    other.push_back(change);
                    continue;
                }
                const auto found=udf_named.find(upper(key));
                need(found!=udf_named.end() && found->second->path==key &&
                     (!change.directory || found->second->directory),
                     "mixed RRIP tree deletion requires an exact existing path");
                expanded.emplace(key,ArchiveChange{key,{},true,found->second->directory});
                if(!found->second->directory)continue;
                const auto prefix=upper(key)+"/";
                for(auto it=udf_named.lower_bound(prefix);
                    it!=udf_named.end() && it->first.starts_with(prefix);++it) {
                    edit_tick(progress);
                    const auto* item=it->second;
                    need(item->path.starts_with(key+"/"),
                         "mixed RRIP tree deletion has ambiguous descendant name");
                    expanded.emplace(item->path,ArchiveChange{item->path,{},true,item->directory});
                }
            }
            for(const auto& change:other) {
                const auto key=upper(edit_path(change.path));
                for(const auto& [removed,target]:expanded) {
                    const auto folded=upper(removed);
                    need(key!=folded && (!target.directory || !key.starts_with(folded+"/")),
                         "mixed RRIP cannot edit a removed path or its descendants");
                }
            }
            changes=std::move(other);
            for(auto& [key,change]:expanded) {
                (void)key;changes.push_back(std::move(change));
            }
            need(changes.size()<=block/34,
                 "mixed RRIP recursive deletion exceeds bounded batch limit");
        }
        // Explicit mkdir entries can establish parents for other
        // additions, regardless of their order in the incoming batch.
        std::set<std::string> planned_directories;
        for(const auto& change:changes)
            if(change.directory && !change.remove)
                planned_directories.insert(edit_path(change.path));
        const bool root_mkdir=!planned_directories.empty();
        // Non-Level-3 existing-only edits retain their established
        // route. With existing section chains, reserve the optical
        // tree even for existing-only edits, but authorize reclamation
        // only if this batch actually changes original entries.
        const bool has_new=std::any_of(changes.begin(),changes.end(),
            [&](const ArchiveChange& change) {
                return !change.remove && !udf_named.count(upper(edit_path(change.path)));
            });
        const bool mixed_existing=(level3_existing || has_new) &&
            std::any_of(changes.begin(),changes.end(),[&](const ArchiveChange& change) {
                return udf_named.count(upper(edit_path(change.path)))!=0;
            });
        const bool plan_new_sections=fragmented_payload || level3_existing;
        const bool root_add=!changes.empty() &&
            std::all_of(changes.begin(),changes.end(),[&](const ArchiveChange& change) {
                const auto key=edit_path(change.path);
                const auto parent=parent_path(key);
                const auto old=udf_named.find(upper(parent));
                const auto target=udf_named.find(upper(key));
                if(change.remove || target!=udf_named.end()) {
                    return mixed_existing && target!=udf_named.end() &&
                        target->second->path==key &&
                        (target->second->directory?
                            (rr_mixed_tree_removal && change.remove && change.directory):
                            (!change.directory && (change.remove || std::filesystem::is_regular_file(
                                std::filesystem::symlink_status(change.source)))));
                }
                return (!change.directory || root_mkdir) && new_optical_path(key) &&
                       !udf_named.count(upper(key)) &&
                       (parent.empty() ||
                        (old!=udf_named.end() && old->second->directory &&
                         old->second->path==parent) ||
                        (old==udf_named.end() && planned_directories.count(parent)));
            }) &&
            !udf.items().empty() && udf.items().size()==optical.size() &&
            std::all_of(udf.items().begin(),udf.items().end(),[&](const Item& item) {
                return rr_visible.count({item.path,item.directory})!=0;
            });
        if(root_add) {
            need(!fragmented_payload || (!mixed_existing && !root_mkdir),
                 "RRIP fragmented retry supports only new regular files");
            need(changes.size()<=block/34 && udf.items().size()<=4096 &&
                 udf_named.size()==udf.items().size() &&
                 !image.rr_bridge_has_hardlinks &&
                 (!image.joliet || image.rr_bridge_joliet_root),
                 "RRIP addition requires independent bounded optical trees");
            std::set<std::string> removed_keys,removed_dirs;
            std::set<std::pair<std::uint64_t,std::uint64_t>> removed_extents;
            std::map<std::string,std::set<std::string>> removed_names;
            std::map<std::string,std::map<std::string,std::string>> replacement_names;
            std::map<std::string,std::uint64_t> replacement_sizes;
            std::map<std::string,Node> level3_replacements;
            std::map<std::pair<std::uint64_t,std::uint64_t>,std::string> replacement_extents;
            std::set<std::string> existing_keys;
            for(const auto& change:changes) {
                const auto key=edit_path(change.path);
                const auto found=udf_named.find(upper(key));
                if(found==udf_named.end())continue;
                const auto* item=found->second;
                need(existing_keys.insert(key).second,"mixed RRIP duplicate existing target");
                if(item->directory) {
                    need(rr_mixed_tree_removal && change.remove && change.directory &&
                         removed_keys.insert(key).second && removed_dirs.insert(key).second,
                         "mixed RRIP directory edit requires recursive deletion");
                    continue;
                }
                need(item->size && item->size<=0xffffffffull &&
                     item->inline_data.empty() && item->direct_source.empty() &&
                     !item->extents.empty() &&
                     (level3_existing || item->extents.size()==1),
                     "mixed RRIP deletion requires an independent external file");
                if(change.remove) {
                    need(removed_keys.insert(key).second &&
                         (level3_existing ||
                          removed_extents.emplace(item->extents.front().offset,item->size).second),
                         "mixed RRIP deletion has duplicate allocation");
                } else {
                    const auto length=std::filesystem::file_size(change.source);
                    need(length && length<=0xffffffffull && length<=image.size &&
                         replacement_sizes.emplace(key,length).second &&
                         (level3_existing || replacement_extents.emplace(
                             std::pair{item->extents.front().offset,item->size},key).second),
                         "mixed RRIP replacement needs nonempty bounded data");
                    if(level3_existing) {
                        Node replacement;
                        replacement.size=length;
                        plan_fragmented_shared_sections(replacement);
                        need(level3_replacements.emplace(key,std::move(replacement)).second,
                             "RRIP Level-3 replacement has duplicate section plan");
                    }
                }
                EditProtectedRanges target_allocations;
                auto remaining=item->size;
                for(std::size_t i=0;i<item->extents.size();++i) {
                    edit_tick(progress);
                    const auto& section=item->extents[i];
                    const auto at=section.offset;
                    need(!section.sparse && section.length && section.length<=remaining &&
                         at>=257ull*block && at%block==0 && at<=image.size &&
                         section.length<=image.size-at &&
                         (i+1==item->extents.size() || section.length%block==0),
                         "mixed RRIP existing file has invalid allocation");
                    remaining-=section.length;
                    const auto rounded=(section.length+block-1)/block*block;
                    need(rounded<=image.size-at,"mixed RRIP allocation exceeds image");
                    const auto disjoint=[&](std::uint64_t start,std::uint64_t length) {
                        need(!intersect(at,rounded,start,length),
                             "mixed RRIP deletion aliases protected optical data");
                    };
                    for(const auto& [start,length]:target_allocations)disjoint(start,length);
                    target_allocations.emplace_back(at,rounded);
                    for(const auto* ranges:{&image.boot_regions,&image.udf_metadata_regions,
                                            &image.iso_auxiliary_regions,&image.hybrid_protected_regions,
                                            &image.joliet_directory_regions})
                        for(const auto& [start,length]:*ranges)disjoint(start,length);
                    each_extent(*image.root,disjoint);
                    for(const auto& [name,node]:optical) {
                        (void)name;
                        if(node->directory)each_extent(*node,disjoint);
                    }
                    for(const auto& candidate:udf.items()) {
                        if(candidate.directory || candidate.path==key)continue;
                        for(const auto& extent:candidate.extents)
                            if(!extent.sparse && extent.length) {
                                need(extent.length<=image.size && extent.offset<=image.size &&
                                     extent.length<=image.size-extent.offset,
                                     "mixed RRIP file mapping outside image");
                                const auto start=extent.offset/block*block;
                                const auto end=(extent.offset+extent.length+block-1)/block*block;
                                disjoint(start,end-start);
                            }
                    }
                }
                need(!remaining,"mixed RRIP original allocation does not cover file");
            }
            // Prove each literal view and the RRIP view have a bijective
            // physical mapping to the original UDF files.
            for(const auto& snapshot:rr_snapshots) {
                std::set<std::string> seen;
                for(const auto& item:snapshot.view.items) {
                    edit_tick(progress);
                    if(synthetic_boot(item))continue;
                    const Item* matched=nullptr;
                    for(const auto& candidate:udf.items())
                        if((item.directory && candidate.directory && item.path==candidate.path) ||
                           (same_extent(item,candidate) &&
                            parent_path(item.path)==parent_path(candidate.path))) {
                            need(!matched,"RRIP addition has ambiguous shared extents or directories");
                            matched=&candidate;
                        }
                    need(matched && seen.insert(matched->path).second &&
                         (snapshot.view.format!="Rock Ridge" || item.path==matched->path),
                         "RRIP addition requires mirrored files and identical directory paths");
                    if(removed_keys.count(matched->path))
                        need(removed_names[snapshot.view.format].insert(item.path).second,
                             "mixed RRIP deletion has duplicate optical target");
                    if(replacement_sizes.count(matched->path))
                        need(replacement_names[snapshot.view.format].emplace(
                                 item.path,matched->path).second,
                             "mixed RRIP replacement has duplicate optical target");
                }
                need(seen.size()==udf.items().size() &&
                     removed_names[snapshot.view.format].size()==removed_keys.size() &&
                     replacement_names[snapshot.view.format].size()==replacement_sizes.size(),
                     "RRIP root addition has an incomplete optical namespace");
            }
            struct RootAddition {
                Node node;
                std::string parent;
                std::array<Bytes,2> ids;
            };
            std::map<std::string,RootAddition> additions;
            std::map<std::string,std::string> reserved_names;
            struct RootPatch {
                std::uint64_t at;
                unsigned view;
                std::string parent;
                Bytes original;
                std::vector<Bytes> records;
                std::vector<std::size_t> record_offsets;
                std::size_t relocated_size=0;
                std::uint32_t relocated_lba=0;
                std::set<std::size_t> removed_records{};
                std::map<std::size_t,std::string> replacement_records{};
                std::set<std::size_t> superseded_records{};
                std::size_t removed_logical=0;
            };
            std::vector<RootPatch> roots;
            CoordinatedIsoUpdate plan;
            plan.type1_fixed_shared_add=true;
            plan.type1_fixed_shared_existing=mixed_existing;
            // A delete-only closure is already authorized by the strict
            // UDF planner. Explicit authorization is needed when this
            // transaction also creates or replaces a surviving entry.
            plan.type1_fixed_recursive_delete=rr_mixed_tree_removal &&
                std::any_of(changes.begin(),changes.end(),
                    [](const ArchiveChange& change){return !change.remove;});
            // Mixed edits reserve a tree. The bounded fragmented retry
            // plans Level-3 records for new files. Existing Level-3 input
            // reserves replacement chains using the same ShortAD budget.
            plan.type1_fragmented_payload=mixed_existing || plan_new_sections;
            plan.shared_deletions=removed_keys;
            for(const auto& [key,length]:replacement_sizes) {
                (void)length;plan.shared_replacements.insert(key);
            }
            plan.type1_fixed_partitioned=partitioned;
            FixedIsoMetadataReservation directory_reservation;
            if(root_mkdir || mixed_existing || plan_new_sections) {
                directory_reservation.limit_lba=image.joliet?
                    std::min(image.primary_volume_blocks,image.supplementary_volume_blocks):
                    image.primary_volume_blocks;
                // The exact per-view directory sizes are determined
                // after all RRIP records have been planned.
                plan.type1_fixed_metadata=&directory_reservation;
            }
            for(const auto& change:changes) {
                edit_tick(progress);
                const auto key=edit_path(change.path);
                if(existing_keys.count(key))continue;
                need(!key.empty() && key.back()!='.' && upper(key)!="BOOT.IMAGES" &&
                     (change.directory ||
                      std::filesystem::is_regular_file(std::filesystem::symlink_status(change.source))),
                     "RRIP root addition requires a regular file or empty directory");
                const auto length=change.directory?0ull:std::filesystem::file_size(change.source);
                need(change.directory || (length && length<=0xffffffffull && length<=image.size),
                     "RRIP root addition requires a nonempty single-record payload");
                RootAddition addition;
                addition.parent=parent_path(key);
                const auto leaf=addition.parent.empty()?key:key.substr(addition.parent.size()+1);
                addition.node.logical=leaf;
                addition.node.directory=change.directory;
                addition.node.size=length;
                if(plan_new_sections && !change.directory)
                    plan_fragmented_shared_sections(addition.node);
                if(change.directory) {
                    need(leaf==upper(leaf),"shared RRIP directory needs identical optical names");
                    addition.node.new_size={block,block};
                }
                addition.node.record.resize(34,0);
                addition.node.record[18]=126;
                addition.node.record[19]=1;
                addition.node.record[20]=1;
                const auto reserve=[&](const std::string& name) {
                    const auto folded=upper(name);
                    need(new_optical_path(name),"RRIP addition collides with an original optical name");
                    const auto [at,inserted]=reserved_names.emplace(folded,key);
                    need(inserted || at->second==key,
                         "RRIP root addition has colliding names or optical aliases");
                };
                reserve(key);
                for(unsigned view=0;view<(image.joliet?2u:1u);++view) {
                    addition.ids[view]=identifier(leaf,view!=0,change.directory);
                    const auto decoded=decode(addition.ids[view],view!=0,change.directory);
                    need(!change.directory || decoded==leaf,
                         "shared RRIP directory must retain its literal name in every view");
                    reserve(child_path(addition.parent,decoded));
                }
                need((change.directory?plan.shared_directories:plan.shared_additions).insert(key).second &&
                     additions.emplace(key,std::move(addition)).second,
                     "duplicate RRIP root addition");
            }
            // The record serializer derives PX link counts from these
            // placeholders. Never use them as actual directory records.
            for(auto& [key,addition]:additions) {
                if(!addition.node.directory)continue;
                for(const auto& [child_key,child]:additions) {
                    (void)child_key;
                    if(child.node.directory && child.parent==key) {
                        addition.node.children.push_back(std::make_unique<Node>());
                        addition.node.children.back()->directory=true;
                    }
                }
            }
            const Bytes empty_rr;
            auto make_record=[&](const RootAddition& addition,unsigned view) {
                return record(addition.node,addition.ids[view],view,nullptr,nullptr,false,
                              view?nullptr:&empty_rr);
            };
            const auto append_addition_records=[&](std::vector<Bytes>& records,
                    const RootAddition& addition,unsigned view) {
                const auto& node=addition.node;
                if(!node.regenerate_sections) {
                    records.push_back(make_record(addition,view));
                    return;
                }
                need(!node.directory && !node.sections.empty(),
                     "RRIP Level-3 addition lacks planned sections");
                for(std::size_t i=0;i<node.sections.size();++i)
                    records.push_back(record(node,addition.ids[view],view,nullptr,
                        &node.sections[i],i+1<node.sections.size(),view?nullptr:&empty_rr));
            };
            const auto literal_joliet=image.joliet?
                index_iso_tree(*image.rr_bridge_joliet_root):IsoNodeIndex{};
            // Size and serialize additions with identical bounded sector packing.
            // When only PX counts are changed, keep the original record
            // offsets (including any legal zero padding between sectors).
            const auto existing_directory_data=[&](const RootPatch& patch) {
                std::vector<Bytes> records;
                records.reserve(patch.records.size()+additions.size());
                for(std::size_t i=0;i<patch.records.size();++i) {
                    if(patch.removed_records.count(i) || patch.superseded_records.count(i))continue;
                    const auto replacement=patch.replacement_records.find(i);
                    if(level3_existing && replacement!=patch.replacement_records.end()) {
                        const auto& node=level3_replacements.at(replacement->second);
                        need(!node.sections.empty(),"RRIP Level-3 replacement lacks section plan");
                        for(std::size_t part=0;part<node.sections.size();++part) {
                            auto rec=patch.records[i];
                            both(rec,2,node.sections[part].lba);
                            both(rec,10,node.sections[part].length);
                            rec[25]=static_cast<unsigned char>((rec[25]&0x7fu)|
                                (part+1<node.sections.size()?0x80u:0u));
                            records.push_back(std::move(rec));
                        }
                    } else records.push_back(patch.records[i]);
                }
                for(const auto& [key,addition]:additions) {
                    (void)key;
                    if(addition.parent==patch.parent)
                        append_addition_records(records,addition,patch.view);
                }
                need(patch.record_offsets.size()==patch.records.size(),
                     "RRIP existing directory record offset plan is incomplete");
                if(patch.removed_records.empty() && patch.superseded_records.empty() &&
                   (!level3_existing || patch.replacement_records.empty()) &&
                   records.size()==patch.records.size()) {
                    auto data=patch.original;
                    for(std::size_t i=0;i<records.size();++i) {
                        const auto at=patch.record_offsets[i];
                        need(at<data.size() && records[i].size()==data[at] &&
                             records[i].size()<=data.size()-at,
                             "RRIP existing directory record changed its original length");
                        std::copy(records[i].begin(),records[i].end(),
                                  data.begin()+static_cast<std::ptrdiff_t>(at));
                    }
                    return data;
                }
                // Equal identifiers are legal only inside a generated
                // Level-3 chain. Stable sorting retains logical run order.
                std::stable_sort(records.begin()+2,records.end(),[](const Bytes& a,const Bytes& b) {
                    return iso_identifier_less(directory_identifier(a),directory_identifier(b));
                });
                for(std::size_t i=2;i<records.size();++i) {
                    const auto& current=records[i];
                    const auto more=(current[25]&0x80u)!=0;
                    if(i+1==records.size()) {
                        need(!more,"RRIP Level-3 chain is unterminated");
                        continue;
                    }
                    const auto id=directory_identifier(current);
                    const auto next_id=directory_identifier(records[i+1]);
                    if(more)
                        need((fragmented_payload || level3_existing) && id==next_id &&
                             !(current[25]&2u) && !(records[i+1][25]&2u),
                             "RRIP Level-3 chain has inconsistent identifiers");
                    else
                        need(iso_identifier_less(id,next_id),
                             "RRIP directory batch produced duplicate identifiers");
                }
                Bytes data;
                for(const auto& entry:records) {
                    need(entry.size()>=34 && entry.size()<=255,
                         "RRIP existing directory record length is invalid");
                    if(data.size()%block+entry.size()>block)
                        data.resize((data.size()+block-1)/block*block,0);
                    constexpr std::size_t directory_budget=16u*block;
                    need(data.size()<=directory_budget &&
                         entry.size()<=directory_budget-data.size(),
                         "RRIP additions exceed bounded directory capacity");
                    data.insert(data.end(),entry.begin(),entry.end());
                }
                // The actual run count can be lower than the sizing
                // placeholders. Keep any reserved directory extent fixed.
                data.resize(std::max({patch.original.size(),patch.relocated_size,
                    (data.size()+block-1)/block*block}),0);
                return data;
            };
            auto plan_root=[&](const Node& root,unsigned view,const std::string& parent) {
                need(root.directory && root.size && root.size%block==0 &&
                     root.size<=16u*block,
                     "RRIP addition needs a bounded sector-aligned existing directory");
                RootPatch patch{std::uint64_t(root.lba)*block,view,parent,{},{},{}};
                const auto span=root.size;
                unsigned owners=0;
                const auto count_owner=[&](const Node& node) {
                    if(!node.directory)return;
                    each_extent(node,[&](auto at,auto bytes) {
                        if(intersect(patch.at,span,at,bytes)) {
                            need(at==patch.at && bytes==span,
                                 "RRIP target extent intersects another directory extent");
                            ++owners;
                        }
                    });
                };
                count_owner(*image.root);
                for(const auto& [name,node]:optical) {
                    (void)name;count_owner(*node);
                }
                if(image.joliet) {
                    count_owner(*image.rr_bridge_joliet_root);
                    for(const auto& [name,node]:literal_joliet) {
                        (void)name;count_owner(*node);
                    }
                }
                need(owners==1,"RRIP target directory sector lacks unique ownership");
                for(const auto& old:roots)
                    need(!intersect(patch.at,span,old.at,old.original.size()),
                         "RRIP directory extents have ambiguous ownership");
                for(const auto* ranges:{&image.boot_regions,&image.udf_metadata_regions,
                                        &image.iso_auxiliary_regions,&image.hybrid_protected_regions})
                    for(const auto& [at,bytes]:*ranges)
                        need(!intersect(patch.at,span,at,bytes),
                             "RRIP directory extent intersects protected metadata");
                for(const auto& snapshot:rr_snapshots)
                    for(const auto& item:snapshot.view.items)
                        for(const auto& e:item.extents)
                            if(!e.sparse && e.length)
                                need(!intersect(patch.at,span,e.offset,e.length),
                                     "RRIP directory extent intersects a file payload");
                patch.original=image.read(patch.at,static_cast<std::size_t>(span));
                for(std::size_t sector=0;sector<patch.original.size();sector+=block) {
                    edit_tick(progress);
                    const auto end=sector+block;
                    auto pos=sector;
                    while(pos<end && patch.original[pos]) {
                        const auto bytes=std::size_t(patch.original[pos]);
                        need(bytes>=34 && bytes<=end-pos,
                             "invalid or sector-crossing RRIP directory record");
                        patch.record_offsets.push_back(pos);
                        patch.records.emplace_back(patch.original.begin()+
                            static_cast<std::ptrdiff_t>(pos),patch.original.begin()+
                            static_cast<std::ptrdiff_t>(pos+bytes));
                        pos+=bytes;
                    }
                    need(std::all_of(patch.original.begin()+static_cast<std::ptrdiff_t>(pos),
                                     patch.original.begin()+static_cast<std::ptrdiff_t>(end),
                                     [](auto c){return c==0;}),
                         "RRIP existing directory has nonzero sector padding");
                }
                need(patch.records.size()>=2 &&
                     directory_identifier(patch.records[0])==Bytes{0} &&
                     directory_identifier(patch.records[1])==Bytes{1} &&
                     patch.record_offsets[0]==0 &&
                     patch.record_offsets[1]==patch.records[0].size(),
                     "RRIP directory has unsupported dot records or namespace coverage");
                std::size_t index=2;
                Bytes previous;
                for(const auto& child:root.children) {
                    const auto& node=*child;
                    const auto first=index;
                    const auto count=1+node.continuation_records.size();
                    need(index<=patch.records.size() && count<=patch.records.size()-index &&
                         patch.records[index]==node.record &&
                         (previous.empty() || iso_identifier_less(previous,node.identifier)) &&
                         (node.directory?count==1:node.sections.size()==count) &&
                         (count==1 || level3_existing),
                         "RRIP directory record chain differs from literal tree");
                    previous=node.identifier;
                    for(std::size_t part=0;part<count;++part,++index) {
                        const auto& rec=patch.records[index];
                        need((!part || rec==node.continuation_records[part-1]) &&
                             directory_identifier(rec)==node.identifier &&
                             ((rec[25]&0x80u)!=0)==(part+1<count),
                             "RRIP continuation record differs from original chain");
                        if(!node.directory) {
                            auto expected=rec;
                            both(expected,2,node.sections[part].lba);
                            both(expected,10,node.sections[part].length);
                            need(expected==rec,"RRIP section byte orders disagree");
                        }
                    }
                    if(node.directory) {
                        const auto key=child_path(parent,decode(node.identifier,view!=0,true));
                        if(removed_dirs.count(key)) {
                            auto expected=node.record;
                            both(expected,2,node.lba);
                            both(expected,10,static_cast<std::uint32_t>(node.size));
                            need(expected==node.record && patch.removed_records.insert(first).second,
                                 "mixed RRIP removed directory mapping differs from record");
                            ++patch.removed_logical;
                        }
                        continue;
                    }
                    const auto mapping=std::pair{std::uint64_t(node.lba)*block,node.size};
                    bool remove=removed_extents.count(mapping)!=0;
                    if(level3_existing) {
                        for(const auto& key:removed_keys) {
                            if(parent_path(key)!=parent ||
                               !shared_physical_mapping(*udf_named.at(upper(key)),node))continue;
                            need(!remove,"RRIP Level-3 deletion has ambiguous target mapping");
                            remove=true;
                        }
                    }
                    if(remove) {
                        for(auto pos=first;pos<index;++pos)
                            need(patch.removed_records.insert(pos).second,
                                 "RRIP deletion selected a section twice");
                        ++patch.removed_logical;
                    }
                    if(level3_existing) {
                        for(const auto& [key,planned]:level3_replacements) {
                            (void)planned;
                            if(parent_path(key)!=parent ||
                               !shared_physical_mapping(*udf_named.at(upper(key)),node))continue;
                            need(!remove && patch.replacement_records.emplace(first,key).second,
                                 "RRIP Level-3 replacement has ambiguous target mapping");
                            // Regeneration must not discard unique metadata
                            // from later records. Accept only chains whose
                            // nonmapping bytes are identical in every part.
                            // All other chains remain readable and deletable.
                            for(auto pos=first+1;pos<index;++pos) {
                                auto normalized=patch.records[pos];
                                const auto& original=patch.records[first];
                                both(normalized,2,le(original,2));
                                both(normalized,10,le(original,10));
                                normalized[25]=original[25];
                                need(normalized==original &&
                                     patch.superseded_records.insert(pos).second,
                                     "RRIP Level-3 continuation has distinct metadata");
                            }
                        }
                    } else {
                        const auto replacement=replacement_extents.find(mapping);
                        if(replacement!=replacement_extents.end()) {
                            need(count==1 && !remove &&
                                 patch.replacement_records.emplace(first,replacement->second).second,
                                 "mixed RRIP replacement requires a distinct single record");
                        }
                    }
                }
                need(index==patch.records.size(),"RRIP directory has unaccounted records");
                const auto packed_size=existing_directory_data(patch).size();
                if(packed_size>span)patch.relocated_size=packed_size;
                roots.push_back(std::move(patch));
            };
            std::set<std::string> parents;
            for(const auto& [key,addition]:additions) {
                (void)key;parents.insert(addition.parent);
            }
            for(const auto& key:existing_keys)
                if(!removed_dirs.count(parent_path(key)))parents.insert(parent_path(key));
            const auto removed_direct_records=static_cast<std::size_t>(
                std::count_if(removed_keys.begin(),removed_keys.end(),
                    [&](const std::string& key){return !removed_dirs.count(parent_path(key));}));
            for(const auto& parent:parents) {
                edit_tick(progress);
                if(planned_directories.count(parent))continue;
                const auto primary=parent.empty()?image.root.get():optical.at(upper(parent));
                plan_root(*primary,0,parent);
                if(image.joliet) {
                    const auto supplementary=parent.empty()?image.rr_bridge_joliet_root.get():
                        literal_joliet.at(upper(parent));
                    plan_root(*supplementary,1,parent);
                }
            }
            for(unsigned view=0;view<(image.joliet?2u:1u);++view) {
                std::size_t count=0;
                std::set<std::string> replaced;
                for(const auto& patch:roots) {
                    if(patch.view!=view)continue;
                    count+=patch.removed_logical;
                    for(const auto& [index,key]:patch.replacement_records) {
                        (void)index;
                        need(replaced.insert(key).second,
                             "mixed RRIP replacement has ambiguous record coverage");
                    }
                }
                need(count==removed_direct_records && replaced.size()==replacement_sizes.size(),
                     "mixed RRIP existing edit lacks exact original record coverage");
            }
            // Collect every existing directory that needs a larger extent.
            // Old extents remain protected. Parent and child can both move.
            std::set<std::pair<std::string,unsigned>> grown_directories;
            for(const auto& patch:roots)
                if(patch.relocated_size)
                    need(grown_directories.emplace(patch.parent,patch.view).second,
                         "RRIP duplicate directory growth plan");
            const bool rebuild_tables=root_mkdir || mixed_existing || plan_new_sections ||
                !grown_directories.empty();
            // Existing path tables are independent of regular-file
            // section mappings. Reuse them only if every directory LBA
            // and path is unchanged and mandatory table pairs exist.
            // The full endian/table/tree validation below still runs.
            const bool reuse_existing_tables=level3_existing && !root_mkdir &&
                removed_dirs.empty() && grown_directories.empty() &&
                std::all_of(image.descriptors.begin(),image.descriptors.end(),
                    [](const auto& d) {
                        return (d.second[0]!=1 && d.second[0]!=2) || le(d.second,132)!=0;
                    });
            directory_reservation.reuse_existing_tree=reuse_existing_tables;
            if(!grown_directories.empty()) {
                directory_reservation.limit_lba=image.joliet?
                    std::min(image.primary_volume_blocks,image.supplementary_volume_blocks):
                    image.primary_volume_blocks;
                plan.type1_fixed_metadata=&directory_reservation;
            }
            std::map<const Node*,std::uint32_t> relocated_directory_lbas;
            // Rebuild the path table pairs when topology or LBAs change.
            // A nested leaf's own PX record lives in its parent's sector.
            const auto be32=[](const Bytes& b,std::size_t at) {
                return (std::uint32_t(b[at])<<24)|(std::uint32_t(b[at+1])<<16)|
                       (std::uint32_t(b[at+2])<<8)|b[at+3];
            };
            const auto directory_node=[&](const std::string& key,unsigned view)->const Node* {
                if(key.empty())return view?image.rr_bridge_joliet_root.get():image.root.get();
                const auto created=additions.find(key);
                if(created!=additions.end()) {
                    need(created->second.node.directory,"shared RRIP F7 new parent is not a directory");
                    return &created->second.node;
                }
                const auto& index=view?literal_joliet:optical;
                const auto it=index.find(upper(key));
                need(it!=index.end() && it->second->directory,
                     "shared RRIP F7 missing literal directory");
                return it->second;
            };
            // ISO path tables are contiguous byte streams, unlike
            // directory records; an entry can cross a sector boundary.
            constexpr std::size_t path_table_budget=32u*block;
            std::array<std::uint64_t,2> new_table_blocks{};
            std::array<std::size_t,2> new_table_bytes{};
            const auto directory_table=[&](unsigned view,bool big,bool include_new) {
                struct Entry {
                    const Node* node;
                    Bytes id;
                    std::uint32_t parent;
                    bool created;
                    std::string key;
                };
                const auto* root=directory_node("",view);
                std::vector<Entry> order{{root,Bytes{0},1,false,""}};
                for(std::size_t i=0;i<order.size();++i) {
                    std::vector<Entry> children;
                    const auto* current=order[i].node;
                    if(!order[i].created)
                        for(const auto& child:current->children) {
                            if(!child->directory)continue;
                            const auto key=child_path(order[i].key,
                                decode(child->identifier,view!=0,true));
                            if(include_new && removed_dirs.count(key))continue;
                            children.push_back({child.get(),child->identifier,
                                                static_cast<std::uint32_t>(i+1),false,key});
                        }
                    if(include_new)
                        for(const auto& [key,addition]:additions) {
                            if(addition.node.directory &&
                               current==directory_node(addition.parent,view))
                                children.push_back({&addition.node,addition.ids[view],
                                                    static_cast<std::uint32_t>(i+1),true,key});
                        }
                    std::sort(children.begin(),children.end(),[](const Entry& a,const Entry& b) {
                        return iso_identifier_less(a.id,b.id);
                    });
                    for(std::size_t k=1;k<children.size();++k)
                        need(iso_identifier_less(children[k-1].id,children[k].id),
                             "shared RRIP F7 has ambiguous path table identifiers");
                    for(auto& child:children)order.push_back(std::move(child));
                    need(order.size()<=65535u && order.size()<=path_table_budget/10,
                         "shared RRIP F7 path table exceeds bounded entry budget");
                }
                Bytes table;
                for(const auto& entry:order) {
                    need(!entry.id.empty() && entry.id.size()<=255 &&
                         entry.parent && entry.parent<=65535,
                         "shared RRIP F7 has invalid path table entry");
                    const auto at=table.size();
                    const auto bytes=8+entry.id.size()+(entry.id.size()%2);
                    need(at<=path_table_budget && bytes<=path_table_budget-at,
                         "shared RRIP F7 path table exceeds bounded byte budget");
                    table.resize(at+bytes,0);
                    table[at]=static_cast<unsigned char>(entry.id.size());
                    const auto moved=relocated_directory_lbas.find(entry.node);
                    const auto lba=entry.created?entry.node->new_lba[view]:
                        (include_new && moved!=relocated_directory_lbas.end()?
                            moved->second:entry.node->lba);
                    put(table,at+2,lba,4,big);
                    put(table,at+6,entry.parent,2,big);
                    std::copy(entry.id.begin(),entry.id.end(),
                              table.begin()+static_cast<std::ptrdiff_t>(at+8));
                }
                return table;
            };
            const auto new_child_count=[&](const std::string& parent) {
                return static_cast<std::size_t>(std::count_if(additions.begin(),additions.end(),
                    [&](const auto& item){
                        return item.second.node.directory && item.second.parent==parent;
                    }));
            };
            const auto lost_child_count=[&](const std::string& parent) {
                return static_cast<std::size_t>(std::count_if(removed_dirs.begin(),removed_dirs.end(),
                    [&](const std::string& key){return parent_path(key)==parent;}));
            };
            const auto get_patch=[&](const std::string& parent,unsigned view)->RootPatch& {
                need(!removed_dirs.count(parent),"mixed RRIP cannot rewrite removed directory");
                const auto existing=std::find_if(roots.begin(),roots.end(),
                    [&](const RootPatch& patch) {
                        return patch.parent==parent && patch.view==view;
                    });
                if(existing!=roots.end())return *existing;
                plan_root(*directory_node(parent,view),view,parent);
                return roots.back();
            };
            // Verify both endian copies before authorizing an extent change.
            const auto growth_mapping_matches=[&](const Bytes& entry,const Node& node) {
                return entry.size()>=34 && (entry[25]&2u) &&
                       le(entry,2)==node.lba && be32(entry,6)==node.lba &&
                       le(entry,10)==node.size && be32(entry,14)==node.size;
            };
            // Find an incoming directory record by its original bytes.
            // During mixed F5/F7, PX and extent fields can already have
            // been changed in the staged record; offsets remain stable.
            const auto incoming_record=[&](RootPatch& patch,const Node& node) -> Bytes& {
                Bytes* found=nullptr;
                for(std::size_t i=2;i<patch.records.size();++i) {
                    const auto at=patch.record_offsets[i];
                    if(at<patch.original.size() &&
                       node.record.size()<=patch.original.size()-at &&
                       patch.original[at]==node.record.size() &&
                       std::equal(node.record.begin(),node.record.end(),
                                  patch.original.begin()+static_cast<std::ptrdiff_t>(at))) {
                        need(!found,"RRIP growth has ambiguous incoming directory record");
                        found=&patch.records[i];
                    }
                }
                need(found!=nullptr,"RRIP growth lost incoming directory record");
                return *found;
            };
            for(const auto& [grown_parent,view]:grown_directories) {
                    edit_tick(progress);
                    const auto ancestor=parent_path(grown_parent);
                    const auto* target_node=directory_node(grown_parent,view);
                    const auto& target=get_patch(grown_parent,view);
                    need(target.relocated_size!=0,"RRIP missing directory growth plan");
                    const auto* parent=grown_parent.empty()?target_node:
                        directory_node(ancestor,view);
                    need(growth_mapping_matches(target.records[0],*target_node) &&
                         growth_mapping_matches(target.records[1],*parent),
                         "RRIP growth has inconsistent dot or dot-dot mapping");
                    if(grown_parent.empty()) {
                        const auto vd=std::find_if(image.descriptors.begin(),image.descriptors.end(),
                            [&](const auto& d){return (d.second[0]==2?1u:0u)==view;});
                        need(vd!=image.descriptors.end(),
                             "RRIP root growth lacks a volume descriptor");
                        const auto& v=vd->second;
                        need(v.size()>=190 && v[156]==34 && v[188]==1 && v[189]==0 &&
                             growth_mapping_matches(Bytes(v.begin()+156,v.begin()+190),
                                                    *target_node),
                             "RRIP root growth has inconsistent descriptor root mapping");
                        plan.metadata_writes.emplace_back(std::uint64_t(vd->first)*block+158,16);
                    } else {
                        auto& incoming=get_patch(ancestor,view);
                        need(growth_mapping_matches(incoming_record(incoming,*target_node),*target_node),
                             "RRIP growth has inconsistent incoming record");
                    }
                    // The directory stays at the same logical depth. Only
                    // immediate children's dot-dot mappings refer to the old extent.
                    for(const auto& child:target_node->children) {
                        if(!child->directory)continue;
                        edit_tick(progress);
                        const auto key=child_path(grown_parent,decode(child->identifier,view!=0,true));
                        if(removed_dirs.count(key))continue;
                        need(directory_node(key,view)==child.get(),
                             "RRIP growth has ambiguous child directory");
                        const auto& child_patch=get_patch(key,view);
                        need(growth_mapping_matches(child_patch.records[1],*target_node),
                             "RRIP growth has inconsistent child dot-dot mapping");
                    }
            }
            if(rebuild_tables) {
                const auto increment_px=[&](Bytes& r,std::uint32_t old_links,
                                            std::uint32_t new_links) {
                    const auto id=std::size_t(r[32]);
                    bool px=false;
                    for(auto at=33+id+(id%2==0?1u:0u);at<r.size() && r[at];) {
                        need(r.size()-at>=4,"truncated directory SUSP entry");
                        const auto bytes=std::size_t(r[at+2]);
                        need(bytes>=4 && bytes<=r.size()-at,"invalid directory SUSP entry");
                        need(!(r[at]=='C' && r[at+1]=='E'),
                             "directory PX continuation needs a specialized F7 writer");
                        if(r[at]=='P' && r[at+1]=='X') {
                            need(!px && bytes==36 &&
                                 (le(r,at+4)&0170000u)==0040000u &&
                                 le(r,at+12)==old_links && be32(r,at+16)==old_links,
                                 "shared RRIP F7 has inconsistent parent PX link count");
                            both(r,at+12,new_links);
                            px=true;
                        }
                        if(r[at]=='S' && r[at+1]=='T')break;
                        at+=bytes;
                    }
                };
                const auto views=image.joliet?2u:1u;
                // Each original table is checked once, and each view
                // has one complete new breadth-first path table pair.
                for(unsigned view=0;view<views;++view) {
                    const auto vd=std::find_if(image.descriptors.begin(),image.descriptors.end(),
                        [&](const auto& d){return (d.second[0]==2?1u:0u)==view;});
                    need(vd!=image.descriptors.end(),"shared RRIP F7 lacks volume descriptor");
                    const auto& v=vd->second;
                    const auto bytes=le(v,132);
                    const auto expected=directory_table(view,false,false);
                    need(be32(v,136)==bytes &&
                         (bytes==expected.size() || (!bytes && expected.size()==10)),
                         "shared RRIP F7 original path table size differs from directory tree");
                    for(const auto offset:{140u,144u,148u,152u}) {
                        const bool big=offset>=148;
                        const auto table=big?be32(v,offset):le(v,offset);
                        if(!bytes) {
                            need(!table,"empty ISO path table has a nonzero location");
                            continue;
                        }
                        need(table || offset==144u || offset==152u,
                             "shared RRIP F7 lacks mandatory path table");
                        if(table)
                            need(table<le(v,80) &&
                                 std::uint64_t(bytes)<=std::uint64_t(le(v,80)-table)*block &&
                                 image.read(std::uint64_t(table)*block,bytes)==
                                    directory_table(view,big,false),
                                 "shared RRIP F7 original path table differs from tree or volume bounds");
                    }
                    new_table_bytes[view]=directory_table(view,false,true).size();
                    need(new_table_bytes[view]==directory_table(view,true,true).size(),
                         "shared RRIP F7 path table byte orders differ in length");
                    if(reuse_existing_tables) {
                        need(bytes && bytes==new_table_bytes[view] &&
                             directory_table(view,false,false)==directory_table(view,false,true) &&
                             directory_table(view,true,false)==directory_table(view,true,true),
                             "RRIP reused path tables differ from original topology");
                    } else {
                        new_table_blocks[view]=(new_table_bytes[view]+block-1)/block;
                        plan.metadata_writes.emplace_back(std::uint64_t(vd->first)*block+132,24);
                    }
                }
                for(const auto& parent:parents) {
                    edit_tick(progress);
                    const auto added=new_child_count(parent);
                    const auto lost=lost_child_count(parent);
                    if(added==lost || planned_directories.count(parent))continue;
                    const auto ancestor=parent_path(parent);
                    const auto* primary_target=directory_node(parent,0);
                    const auto old_subdirs=rr_subdirs(*primary_target);
                    need(lost<=old_subdirs && old_subdirs-lost+added<=65533,
                         "shared RRIP directory link count exceeds bounded profile");
                    const auto old_links=static_cast<std::uint32_t>(2+old_subdirs);
                    const auto new_links=static_cast<std::uint32_t>(old_links-lost+added);
                    for(unsigned view=0;view<views;++view) {
                        const auto* target=directory_node(parent,view);
                        const auto* up=parent.empty()?target:directory_node(ancestor,view);
                        need(rr_subdirs(*target)==old_subdirs,
                             "shared RRIP F7 parent directory counts differ across views");
                        auto& patch=get_patch(parent,view);
                        for(unsigned i=0;i<2;++i) {
                            auto& dot=patch.records[i];
                            const auto* node=i?up:target;
                            need(dot.size()>=34 && (dot[25]&2u) &&
                                 le(dot,2)==node->lba && be32(dot,6)==node->lba &&
                                 le(dot,10)==node->size && be32(dot,14)==node->size,
                                 "shared RRIP F7 has inconsistent parent dot records");
                            if(!view && (!i || parent.empty()))
                                increment_px(dot,old_links,new_links);
                        }
                    }
                    if(!parent.empty()) {
                        auto& patch=get_patch(ancestor,0);
                        increment_px(incoming_record(patch,*primary_target),old_links,new_links);
                    }
                    for(const auto& child:primary_target->children) {
                        if(!child->directory)continue;
                        edit_tick(progress);
                        const auto key=child_path(parent,decode(child->identifier,false,true));
                        if(removed_dirs.count(key))continue;
                        auto& up=get_patch(key,0).records[1];
                        need(up.size()>=34 && (up[25]&2u) &&
                             le(up,2)==primary_target->lba && be32(up,6)==primary_target->lba &&
                             le(up,10)==primary_target->size && be32(up,14)==primary_target->size,
                             "shared RRIP F7 existing child dot-dot has inconsistent parent mapping");
                        increment_px(up,old_links,new_links);
                    }
                }
            }
            // A single serializer is used for preflight sizing and
            // the final staged write. Preflight needs record lengths
            // only; stage assigns all directory LBAs before serializing.
            const auto new_directory_data=[&](const std::string& key,
                                               const RootAddition& addition,
                                               unsigned view) {
                const auto* rr=view?nullptr:&empty_rr;
                Node old_parent;
                const Node* parent=nullptr;
                if(planned_directories.count(addition.parent)) {
                    parent=directory_node(addition.parent,view);
                } else {
                    const auto patch=std::find_if(roots.begin(),roots.end(),
                        [&](const RootPatch& p) {
                            return p.parent==addition.parent && p.view==view;
                        });
                    need(patch!=roots.end(),"shared RRIP F7 missing established parent sector");
                    old_parent.directory=true;
                    old_parent.new_lba[view]=patch->relocated_lba?patch->relocated_lba:
                        static_cast<std::uint32_t>(patch->at/block);
                    old_parent.new_size[view]=static_cast<std::uint32_t>(
                        patch->relocated_size?patch->relocated_size:patch->original.size());
                    old_parent.rr_dot=patch->records[0];
                    const auto old_count=rr_subdirs(*directory_node(addition.parent,view));
                    const auto lost=lost_child_count(addition.parent);
                    need(lost<=old_count,"mixed RRIP new directory parent count underflow");
                    const auto count=old_count-lost+new_child_count(addition.parent);
                    for(std::size_t i=0;i<count;++i) {
                        old_parent.children.push_back(std::make_unique<Node>());
                        old_parent.children.back()->directory=true;
                    }
                    parent=&old_parent;
                }
                Bytes data;
                constexpr std::size_t directory_budget=16u*block;
                const auto append=[&](const Bytes& entry) {
                    need(!entry.empty() && entry.size()<=255,
                         "shared RRIP new directory has invalid record length");
                    if(data.size()%block+entry.size()>block)
                        data.resize((data.size()+block-1)/block*block,0);
                    need(data.size()<=directory_budget &&
                         entry.size()<=directory_budget-data.size(),
                         "shared RRIP new directory exceeds bounded allocation budget");
                    data.insert(data.end(),entry.begin(),entry.end());
                };
                append(record(addition.node,Bytes{0},view,nullptr,nullptr,false,rr,true));
                append(record(addition.node,Bytes{1},view,parent,nullptr,false,rr,true));
                std::vector<Bytes> children;
                for(const auto& [child_key,child]:additions) {
                    (void)child_key;
                    if(child.parent==key)append_addition_records(children,child,view);
                }
                // Keep equal identifiers in logical section order.
                // Only consecutive records of the same Level-3 file
                // may have an equal identifier; the final flag must end it.
                std::stable_sort(children.begin(),children.end(),[](const Bytes& a,const Bytes& b) {
                    return iso_identifier_less(directory_identifier(a),directory_identifier(b));
                });
                for(std::size_t i=0;i<children.size();++i) {
                    const auto& current=children[i];
                    const bool more=(current[25]&0x80u)!=0;
                    if(i+1==children.size())
                        need(!more,"RRIP new directory has an unterminated Level-3 chain");
                    else if(more)
                        need(plan_new_sections && !(current[25]&2u) &&
                             !(children[i+1][25]&2u) &&
                             directory_identifier(current)==directory_identifier(children[i+1]),
                             "RRIP new directory has an invalid Level-3 chain");
                    else
                        need(iso_identifier_less(directory_identifier(current),
                                                 directory_identifier(children[i+1])),
                             "shared RRIP subtree has duplicate literal identifiers");
                    append(current);
                }
                // Actual section count may shrink after UDF allocation.
                // Keep the preflight reservation and directory LBA stable.
                data.resize(std::max<std::size_t>(addition.node.new_size[view],
                    (data.size()+block-1)/block*block),0);
                need(!data.empty() && data.size()<=directory_budget,
                     "shared RRIP new directory exceeds sector budget");
                return data;
            };
            std::array<std::uint64_t,2> new_directory_blocks{};
            if(rebuild_tables && !reuse_existing_tables) {
                for(const auto& patch:roots)
                    if(patch.relocated_size)
                        new_directory_blocks[patch.view]+=patch.relocated_size/block;
                // LBA and length fields have fixed record widths. The
                // preflight sizes are therefore independent of the final
                // assigned LBAs and other directories' computed sizes.
                for(auto& [key,addition]:additions) {
                    if(!addition.node.directory)continue;
                    for(unsigned view=0;view<(image.joliet?2u:1u);++view) {
                        edit_tick(progress);
                        const auto size=new_directory_data(key,addition,view).size();
                        addition.node.new_size[view]=static_cast<std::uint32_t>(size);
                        new_directory_blocks[view]+=size/block;
                    }
                }
                plan.iso_metadata_blocks=0;
                for(unsigned view=0;view<(image.joliet?2u:1u);++view)
                    plan.iso_metadata_blocks+=new_directory_blocks[view]+2u*new_table_blocks[view];
                need(plan.iso_metadata_blocks && plan.iso_metadata_blocks<=32768,
                     "shared RRIP new metadata exceeds fixed reservation budget");
            }
            // Keep superseded source directories byte-identical.
            for(const auto& patch:roots) {
                if(!patch.relocated_size)
                    plan.metadata_writes.emplace_back(patch.at,patch.original.size());
                else
                    need(grown_directories.count({patch.parent,patch.view})!=0,
                         "RRIP unplanned directory relocation");
            }
            std::sort(plan.metadata_writes.begin(),plan.metadata_writes.end());
            OpticalEditGuard original_guard(image.size);
            for(const auto& [at,bytes]:immutable)original_guard.protect(at,bytes);
            const EditStageValidator validate=[&](const std::filesystem::path& staged) {
                need(std::filesystem::file_size(staged)==image.size,
                     "RRIP root addition changed physical image size");
                protect_iso_udf_stage(path,staged,image,progress);
                original_guard.verify(path,staged,progress);
                const Disc final_udf(staged);
                need(final_udf.format()=="UDF" && final_udf.udf_has_sparable_partition() &&
                     final_udf.items().size()+removed_keys.size()==udf.items().size()+additions.size(),
                     "RRIP root batch changed the staged UDF namespace unexpectedly");
                for(const auto& item:final_udf.items())
                    need(!removed_keys.count(item.path),
                         "mixed RRIP deletion remains in staged UDF namespace");
                const auto limit=std::uint64_t(image.joliet?
                    std::min(image.primary_volume_blocks,image.supplementary_volume_blocks):
                    image.primary_volume_blocks)*block;
                EditProtectedRanges new_payloads;
                const auto staged_mapping=[&](const std::string& key,std::uint64_t length) {
                    edit_tick(progress);
                    const auto added=std::find_if(final_udf.items().begin(),final_udf.items().end(),
                        [&](const Item& item){return item.path==key;});
                    need(added!=final_udf.items().end() && !added->directory &&
                         added->size==length && added->inline_data.empty() &&
                         added->direct_source.empty() && !added->extents.empty(),
                         "RRIP root addition lacks staged UDF data");
                    const auto start=added->extents.front().offset;
                    const auto rounded=(length+block-1)/block*block;
                    need(start>=257ull*block && start%block==0 &&
                         start<=limit && rounded<=limit-start,
                         "RRIP root addition exceeds optical volume bounds");
                    auto next=start;
                    for(const auto& extent:added->extents) {
                        need(!extent.sparse && extent.offset==next && extent.length &&
                             next-start<=length && extent.length<=length-(next-start),
                             "RRIP root addition needs contiguous physical data");
                        next+=extent.length;
                    }
                    need(next-start==length,"RRIP root addition payload length differs");
                    for(const auto& [at,bytes]:immutable)
                        need(!intersect(start,rounded,at,bytes),
                             "RRIP root addition intersects original optical data");
                    for(const auto& [at,bytes]:new_payloads)
                        need(!intersect(start,rounded,at,bytes),
                             "RRIP root batch payloads overlap");
                    new_payloads.emplace_back(start,rounded);
                    return Extent{start,length,false};
                };
                const auto staged_sections=[&](const std::string& key,Node& node) {
                    edit_tick(progress);
                    const auto added=std::find_if(final_udf.items().begin(),final_udf.items().end(),
                        [&](const Item& item){return item.path==key;});
                    need(added!=final_udf.items().end() && !added->directory,
                         "RRIP Level-3 edit lacks staged UDF data");
                    assign_fragmented_shared_sections(node,*added,limit/block);
                    for(const auto& section:node.sections) {
                        const auto start=std::uint64_t(section.lba)*block;
                        const auto rounded=(std::uint64_t(section.length)+block-1)/block*block;
                        for(const auto& [at,bytes]:immutable)
                            need(!intersect(start,rounded,at,bytes),
                                 "RRIP Level-3 edit intersects original optical data");
                        for(const auto& [at,bytes]:new_payloads)
                            need(!intersect(start,rounded,at,bytes),
                                 "RRIP Level-3 batch payloads overlap");
                        new_payloads.emplace_back(start,rounded);
                    }
                };
                for(auto& [key,addition]:additions) {
                    edit_tick(progress);
                    if(addition.node.directory) {
                        const auto added=std::find_if(final_udf.items().begin(),final_udf.items().end(),
                            [&](const Item& item){return item.path==key;});
                        need(root_mkdir && added!=final_udf.items().end() && added->directory,
                             "shared RRIP F7 lacks staged UDF directory");
                        continue;
                    }
                    if(addition.node.regenerate_sections) {
                        staged_sections(key,addition.node);
                    } else {
                        const auto data=staged_mapping(key,addition.node.size);
                        addition.node.lba=static_cast<std::uint32_t>(data.offset/block);
                    }
                }
                std::map<std::string,Extent> replacement_data;
                for(const auto& [key,length]:replacement_sizes) {
                    if(level3_existing)staged_sections(key,level3_replacements.at(key));
                    else replacement_data.emplace(key,staged_mapping(key,length));
                }
                // Patch the original records, retaining identifiers,
                // timestamps, flags and complete SUSP/PX/NM/CE bytes.
                for(auto& patch:roots) {
                    for(const auto& [index,key]:patch.replacement_records) {
                        if(level3_existing)continue; // serializer emits the full chain
                        const auto& data=replacement_data.at(key);
                        auto& entry=patch.records.at(index);
                        both(entry,2,static_cast<std::uint32_t>(data.offset/block));
                        both(entry,10,static_cast<std::uint32_t>(data.length));
                    }
                }
                std::map<std::uint64_t,Bytes> expected_sectors;
                std::fstream out(staged,std::ios::binary|std::ios::in|std::ios::out);
                need(bool(out),"cannot open staged RRIP root directory");
                auto expected_descriptors=image.descriptors;
                if(reuse_existing_tables)
                    need(!plan.iso_metadata_blocks && !directory_reservation.first_lba &&
                         grown_directories.empty() && removed_dirs.empty() &&
                         !root_mkdir,
                         "RRIP reuse unexpectedly changes optical topology");
                if(rebuild_tables && !reuse_existing_tables) {
                    const auto first=directory_reservation.first_lba;
                    need(first>=257 && first<=directory_reservation.limit_lba &&
                         plan.iso_metadata_blocks<=directory_reservation.limit_lba-first,
                         "shared RRIP F7 reservation exceeds optical volume");
                    for(const auto& [at,bytes]:immutable)
                        need(!intersect(first*block,plan.iso_metadata_blocks*block,at,bytes),
                             "shared RRIP F7 reservation intersects original optical data");
                    for(const auto& [at,bytes]:new_payloads)
                        need(!intersect(first*block,plan.iso_metadata_blocks*block,at,bytes),
                             "shared RRIP subtree metadata overlaps new file payload");
                    auto write_reserved=[&](std::uint64_t lba,Bytes data) {
                        edit_tick(progress);
                        need(lba>=first && lba-first<plan.iso_metadata_blocks &&
                             data.size()<=block,"shared RRIP F7 write outside reservation");
                        data.resize(block,0);
                        Bytes old(block);
                        out.clear();out.seekg(static_cast<std::streamoff>(lba*block));
                        out.read(reinterpret_cast<char*>(old.data()),block);
                        need(bool(out) && std::all_of(old.begin(),old.end(),[](auto c){return c==0;}),
                             "shared RRIP F7 reservation is not empty");
                        out.clear();out.seekp(static_cast<std::streamoff>(lba*block));
                        write(out,data);
                        need(expected_sectors.emplace(lba*block,std::move(data)).second,
                             "shared RRIP F7 repeated reservation write");
                    };
                    auto base=first;
                    for(unsigned view=0;view<(image.joliet?2u:1u);++view) {
                        const auto table_lba=static_cast<std::uint32_t>(base+new_directory_blocks[view]);
                        const auto table_blocks=new_table_blocks[view];
                        need(table_blocks && table_blocks<=path_table_budget/block &&
                             std::uint64_t(table_lba)+2u*table_blocks<=first+plan.iso_metadata_blocks,
                             "shared RRIP path table reservation is out of bounds");
                        const auto big_table_lba=static_cast<std::uint32_t>(
                            std::uint64_t(table_lba)+table_blocks);
                        auto next=base;
                        for(auto& [key,addition]:additions) {
                            (void)key;
                            if(!addition.node.directory)continue;
                            const auto bytes=addition.node.new_size[view];
                            need(bytes && bytes%block==0 && next<=table_lba &&
                                 bytes/block<=table_lba-next,
                                 "shared RRIP F7 invalid planned directory allocation");
                            addition.node.new_lba[view]=static_cast<std::uint32_t>(next);
                            next+=bytes/block;
                        }
                        for(auto& patch:roots) {
                            if(patch.view!=view || !patch.relocated_size)continue;
                            need(next<=table_lba && patch.relocated_size%block==0 &&
                                 patch.relocated_size/block<=table_lba-next,
                                 "RRIP growth exceeds planned directory reservation");
                            patch.relocated_lba=static_cast<std::uint32_t>(next);
                            next+=patch.relocated_size/block;
                            const auto* target_node=directory_node(patch.parent,view);
                            need(relocated_directory_lbas.emplace(target_node,patch.relocated_lba).second,
                                 "RRIP duplicate relocated directory");
                        }
                        need(next==table_lba,"shared RRIP F7 directory reservation mismatch");
                        // All new extents are assigned before changing any
                        // incoming or dot-dot records. Do not serialize until
                        // every backlink in this optical view is updated.
                        for(auto& patch:roots) {
                            if(patch.view!=view || !patch.relocated_size)continue;
                            edit_tick(progress);
                            const auto* target_node=directory_node(patch.parent,view);
                            const auto update_mapping=[&](Bytes& entry) {
                                need(growth_mapping_matches(entry,*target_node),
                                     "RRIP growth mapping differs from preflight");
                                both(entry,2,patch.relocated_lba);
                                both(entry,10,static_cast<std::uint32_t>(patch.relocated_size));
                            };
                            update_mapping(patch.records[0]);
                            if(patch.parent.empty()) {
                                update_mapping(patch.records[1]);
                            } else {
                                const auto ancestor=parent_path(patch.parent);
                                auto incoming=std::find_if(roots.begin(),roots.end(),
                                    [&](const RootPatch& p){
                                        return p.view==view && p.parent==ancestor;
                                    });
                                need(incoming!=roots.end(),"RRIP growth lost incoming parent patch");
                                update_mapping(incoming_record(*incoming,*target_node));
                            }
                            for(const auto& child:target_node->children) {
                                if(!child->directory)continue;
                                const auto key=child_path(patch.parent,
                                    decode(child->identifier,view!=0,true));
                                if(removed_dirs.count(key))continue;
                                auto found=std::find_if(roots.begin(),roots.end(),
                                    [&](const RootPatch& p){return p.view==view && p.parent==key;});
                                need(found!=roots.end(),"RRIP growth lost child dot-dot patch");
                                update_mapping(found->records[1]);
                            }
                        }
                        for(const auto& patch:roots) {
                            if(patch.view!=view || !patch.relocated_size)continue;
                            edit_tick(progress);
                            const auto data=existing_directory_data(patch);
                            need(data.size()==patch.relocated_size,
                                 "RRIP relocated directory differs from preflight size");
                            for(std::size_t offset=0;offset<data.size();offset+=block)
                                write_reserved(std::uint64_t(patch.relocated_lba)+offset/block,
                                    Bytes(data.begin()+static_cast<std::ptrdiff_t>(offset),
                                          data.begin()+static_cast<std::ptrdiff_t>(offset+block)));
                        }
                        for(const auto& [key,addition]:additions) {
                            if(!addition.node.directory)continue;
                            edit_tick(progress);
                            const auto data=new_directory_data(key,addition,view);
                            need(data.size()==addition.node.new_size[view],
                                 "shared RRIP staged directory size differs from preflight");
                            for(std::size_t offset=0;offset<data.size();offset+=block)
                                write_reserved(std::uint64_t(addition.node.new_lba[view])+offset/block,
                                    Bytes(data.begin()+static_cast<std::ptrdiff_t>(offset),
                                          data.begin()+static_cast<std::ptrdiff_t>(offset+block)));
                        }
                        const auto table_size=static_cast<std::uint32_t>(new_table_bytes[view]);
                        for(unsigned big=0;big<2;++big) {
                            auto table=directory_table(view,big!=0,true);
                            need(table.size()==table_size &&
                                 (table.size()+block-1)/block==table_blocks,
                                 "shared RRIP staged path table size differs from preflight");
                            table.resize(static_cast<std::size_t>(table_blocks*block),0);
                            const auto start=big?big_table_lba:table_lba;
                            for(std::size_t offset=0;offset<table.size();offset+=block)
                                write_reserved(std::uint64_t(start)+offset/block,
                                    Bytes(table.begin()+static_cast<std::ptrdiff_t>(offset),
                                          table.begin()+static_cast<std::ptrdiff_t>(offset+block)));
                        }
                        auto vd=std::find_if(expected_descriptors.begin(),expected_descriptors.end(),
                            [&](const auto& d){return (d.second[0]==2?1u:0u)==view;});
                        need(vd!=expected_descriptors.end(),"shared RRIP F7 missing descriptor patch");
                        const auto old=vd->second;
                        both(vd->second,132,table_size);
                        put(vd->second,140,table_lba);put(vd->second,144,0);
                        put(vd->second,148,big_table_lba,4,true);put(vd->second,152,0);
                        const auto at=std::uint64_t(vd->first)*block+132;
                        Bytes original_fields(24);
                        out.clear();out.seekg(static_cast<std::streamoff>(at));
                        out.read(reinterpret_cast<char*>(original_fields.data()),24);
                        need(bool(out) && std::equal(original_fields.begin(),original_fields.end(),
                                                     old.begin()+132),
                             "shared RRIP F7 descriptor changed during UDF staging");
                        out.clear();out.seekp(static_cast<std::streamoff>(at));
                        write(out,Bytes(vd->second.begin()+132,vd->second.begin()+156));
                        const auto moved_root=std::find_if(roots.begin(),roots.end(),
                            [&](const RootPatch& p){
                                return p.view==view && p.parent.empty() && p.relocated_size;
                            });
                        if(moved_root!=roots.end()) {
                            const auto root_at=std::uint64_t(vd->first)*block+158;
                            Bytes root_fields(16);
                            out.clear();out.seekg(static_cast<std::streamoff>(root_at));
                            out.read(reinterpret_cast<char*>(root_fields.data()),16);
                            need(bool(out) && std::equal(root_fields.begin(),root_fields.end(),
                                                         old.begin()+158),
                                 "RRIP root descriptor changed during UDF staging");
                            both(vd->second,158,moved_root->relocated_lba);
                            both(vd->second,166,static_cast<std::uint32_t>(moved_root->relocated_size));
                            out.clear();out.seekp(static_cast<std::streamoff>(root_at));
                            write(out,Bytes(vd->second.begin()+158,vd->second.begin()+174));
                        }
                        base=std::uint64_t(table_lba)+2u*table_blocks;
                    }
                    need(base-first==plan.iso_metadata_blocks,
                         "shared RRIP total metadata reservation mismatch");
                }
                for(const auto& patch:roots) {
                    edit_tick(progress);
                    if(patch.relocated_size) {
                        need(patch.relocated_lba &&
                             expected_sectors.count(std::uint64_t(patch.relocated_lba)*block),
                             "RRIP relocated directory has no staged data");
                        continue;
                    }
                    auto data=existing_directory_data(patch);
                    need(data.size()==patch.original.size(),
                         "RRIP existing directory extent size changed during staging");
                    Bytes old(data.size());
                    out.clear();out.seekg(static_cast<std::streamoff>(patch.at));
                    out.read(reinterpret_cast<char*>(old.data()),
                             static_cast<std::streamsize>(old.size()));
                    need(bool(out) && old==patch.original,
                         "RRIP directory extent changed during UDF staging");
                    out.clear();out.seekp(static_cast<std::streamoff>(patch.at));
                    write(out,data);
                    need(expected_sectors.emplace(patch.at,std::move(data)).second,
                         "RRIP existing directory was written twice");
                }
                out.flush();
                need(bool(out),"cannot flush staged RRIP root sectors");
                out.close();
                Image checked(staged,true,false,true);
                need(checked.udf_bridge && checked.iso_system_use &&
                     checked.rr_bridge_preservable && checked.boot_regions_bounded &&
                     checked.descriptors==expected_descriptors &&
                     checked.boot_regions==image.boot_regions &&
                     checked.boot_entries==image.boot_entries &&
                     checked.boot_lbas==image.boot_lbas &&
                     checked.boot_descriptor_lbas==image.boot_descriptor_lbas,
                     "RRIP root addition changed the optical envelope");
                verify_fixed_partition_envelope(path,staged,image,checked,progress);
                for(const auto& [at,sector]:expected_sectors)
                    need(checked.read(at,sector.size())==sector,
                         "RRIP added root sector differs from plan");
                OpticalEditGuard final_guard(image.size);
                for(const auto& [at,bytes]:immutable) {
                    auto pos=at;
                    const auto end=at+bytes;
                    for(const auto& [field,span]:plan.metadata_writes) {
                        if(field+span<=pos)continue;
                        if(field>=end)break;
                        if(field>pos)final_guard.protect(pos,field-pos);
                        pos=std::max(pos,field+span);
                        if(pos>=end)break;
                    }
                    if(pos<end)final_guard.protect(pos,end-pos);
                }
                final_guard.verify(path,staged,progress);
                for(const auto& snapshot:rr_snapshots) {
                    edit_tick(progress);
                    const auto actual=inspect_iso_namespace(staged,snapshot.primary,
                                                            snapshot.ignore_rr);
                    need(actual.format==snapshot.view.format &&
                         actual.items.size()+removed_keys.size()==snapshot.view.items.size()+additions.size(),
                         "RRIP root addition changed original namespace coverage");
                    std::map<std::string,const Item*> by_name;
                    for(const auto& item:actual.items)
                        need(by_name.emplace(item.path,&item).second,
                             "RRIP root addition created duplicate optical names");
                    for(const auto& old:snapshot.view.items) {
                        const auto found=by_name.find(old.path);
                        if(removed_names.at(snapshot.view.format).count(old.path)) {
                            need(found==by_name.end(),"mixed RRIP deleted optical path remains");
                            continue;
                        }
                        need(found!=by_name.end(),"RRIP root addition lost an original path");
                        const auto& a=*found->second;
                        const auto& replacements=replacement_names.at(snapshot.view.format);
                        const auto replaced=replacements.find(old.path);
                        if(replaced!=replacements.end()) {
                            bool mapping_ok=false;
                            if(level3_existing)
                                mapping_ok=iso_item_matches_sections(a,
                                    level3_replacements.at(replaced->second));
                            else {
                                const auto& data=replacement_data.at(replaced->second);
                                mapping_ok=a.size==data.length && a.extents.size()==1 &&
                                    !a.extents.front().sparse &&
                                    a.extents.front().offset==data.offset &&
                                    a.extents.front().length==data.length;
                            }
                            need(!a.directory && a.attributes==old.attributes &&
                                 a.dos_time==old.dos_time && a.inline_data==old.inline_data &&
                                 mapping_ok,
                                 "mixed RRIP replacement changed name, metadata or mapping");
                            by_name.erase(found);
                            continue;
                        }
                        need(a.directory==old.directory && a.size==old.size &&
                             a.attributes==old.attributes && a.dos_time==old.dos_time &&
                             a.inline_data==old.inline_data &&
                             a.extents.size()==old.extents.size() &&
                             std::equal(a.extents.begin(),a.extents.end(),old.extents.begin(),
                                 [](const Extent& x,const Extent& y) {
                                     return x.offset==y.offset && x.length==y.length &&
                                            x.sparse==y.sparse;
                                 }),"RRIP root addition altered an original optical item");
                        by_name.erase(found);
                    }
                    for(const auto& [key,addition]:additions) {
                        const auto name=snapshot.view.format=="Rock Ridge"?key:
                            child_path(addition.parent,
                                decode(addition.ids[snapshot.primary?0:1],!snapshot.primary,
                                       addition.node.directory));
                        const auto found=by_name.find(name);
                        if(addition.node.directory) {
                            need(found!=by_name.end() && found->second->directory,
                                 "shared RRIP F7 lacks new optical directory");
                            by_name.erase(found);
                            continue;
                        }
                        const auto length=addition.node.size;
                        const auto start=std::uint64_t(addition.node.lba)*block;
                        need(found!=by_name.end() &&
                             !found->second->directory && found->second->size==length &&
                             (addition.node.regenerate_sections?
                                iso_item_matches_sections(*found->second,addition.node):
                                (found->second->extents.size()==1 &&
                                 !found->second->extents.front().sparse &&
                                 found->second->extents.front().offset==start &&
                                 found->second->extents.front().length==length)),
                             "RRIP root addition has incorrect new optical mapping");
                        by_name.erase(found);
                    }
                    need(by_name.empty(),"RRIP root batch produced an unexpected optical path");
                }
            };
            image.file.close();
            try {
                edit_udf(path,changes,progress,true,validate,immutable,&plan,partitioned);
            } catch(const EditSharedFragmentationRequired&) {
                // This signal is emitted before any staging file exists.
                // Retry once with a bounded Level-3 reservation; never
                // retry cancellation or verification failures.
                need(!fragmented_payload && !mixed_existing && !root_mkdir,
                     "RRIP fragmented retry requires new regular files in a fixed bridge");
                edit_tick(progress);
                Image retry(path,true);
                const Disc retry_udf(path);
                need(retry_udf.format()=="UDF" && retry_udf.udf_has_sparable_partition() &&
                     retry.size==image.size &&
                     retry.hybrid_system_area==partitioned &&
                     retry.gpt_hybrid==image.gpt_hybrid &&
                     retry.gpt_first_usable==image.gpt_first_usable &&
                     retry.gpt_last_usable==image.gpt_last_usable &&
                     retry.hybrid_protected_regions==image.hybrid_protected_regions &&
                     retry.descriptors==image.descriptors &&
                     retry.boot_regions==image.boot_regions &&
                     retry.boot_entries==image.boot_entries,
                     "RRIP bridge changed before fragmented retry");
                edit_iso_sparable_bridge(path,retry,retry_udf,changes,progress,true);
            }
            return;
        }
        need(!fragmented_payload && !level3_existing,
             "RRIP Level-3 edit lacks an independently mirrored namespace plan");
        const bool shared_payload=std::any_of(changes.begin(),changes.end(),
            [&](const ArchiveChange& c){return conflicts(upper(edit_path(c.path)));});
        EditProtectedRanges writable_payloads;
        std::map<std::string,Extent> rr_in_place_targets;
        CoordinatedIsoUpdate rr_plan;
        SharedIsoDeleteSectors rr_delete_sectors;
        IsoNodeIndex rr_targets;
        IsoNodeIndex rr_joliet_targets;
        const auto joliet_index=image.rr_bridge_joliet_root?
            index_iso_tree(*image.rr_bridge_joliet_root):IsoNodeIndex{};
        // Resizing requires fresh shared allocation and an exact record
        // patch in each literal optical tree. Match by physical mapping,
        // not by a guessed pairing of RRIP, ISO aliases and Joliet names.
        const bool resize_shared=shared_payload &&
            std::any_of(changes.begin(),changes.end(),[&](const ArchiveChange& c) {
                if(c.remove || c.directory ||
                   !std::filesystem::is_regular_file(std::filesystem::symlink_status(c.source)))
                    return false;
                const auto key=edit_path(c.path);
                if(!conflicts(upper(key)))return false;
                const auto item=std::find_if(udf.items().begin(),udf.items().end(),
                    [&](const Item& v){return v.path==key && !v.directory;});
                return item!=udf.items().end() &&
                       std::filesystem::file_size(c.source)!=item->size;
            });
        const bool delete_shared=shared_payload &&
            std::any_of(changes.begin(),changes.end(),[&](const ArchiveChange& c) {
                return c.remove && conflicts(upper(edit_path(c.path)));
            });
        need(!delete_shared ||
             (!image.rr_bridge_has_hardlinks &&
              std::all_of(changes.begin(),changes.end(),[](const ArchiveChange& c) {
                  return c.remove && !c.directory;
              })),
             "shared RRIP deletion requires regular-file-only targets without hardlinks");
        const bool coordinated_shared=resize_shared || delete_shared;
        need(!coordinated_shared || !image.joliet || image.rr_bridge_joliet_root,
             "shared RRIP edit lacks a validated supplementary tree");
        if(coordinated_shared) {
            rr_plan.type1_fixed_shared_existing=true;
            rr_plan.type1_fixed_partitioned=partitioned;
        }
        if(shared_payload) {
            // Every view must independently resolve the original
            // extent to one file. Exact-length edits preserve all
            // optical records. Resize edits keep all original payload
            // bytes and patch only the two both-endian record fields.
            // Independent replacements, regular-file and empty-directory
            // deletions, and additions beneath established private
            // directories can use the ordinary Sparable allocator while
            // shared files stay in place. No private target acquires an
            // optical write exemption.
            for(const auto& change:changes) {
                edit_tick(progress);
                const auto key=edit_path(change.path);
                const auto found=std::find_if(udf.items().begin(),udf.items().end(),
                    [&](const Item& item){return item.path==key;});
                if(!conflicts(upper(key))) {
                    need(!coordinated_shared,
                         "mixed RRIP relocation or optical deletion needs separate coordination");
                    if(found==udf.items().end()) {
                        // A new root path or a newly created parent may
                        // represent an intended mirrored addition.
                        // Only an established UDF-private parent proves
                        // that this addition is independent of ISO/RRIP.
                        const auto slash=key.rfind('/');
                        need(!change.remove && slash!=std::string::npos &&
                             (change.directory ||
                              (std::filesystem::is_regular_file(
                                  std::filesystem::symlink_status(change.source)) &&
                               std::filesystem::file_size(change.source)<=image.size)),
                             "mixed RRIP addition needs an existing private parent");
                        const auto parent=key.substr(0,slash);
                        need(!conflicts(upper(parent)) &&
                             std::any_of(udf.items().begin(),udf.items().end(),
                                 [&](const Item& item) {
                                     return item.directory && item.path==parent &&
                                            item.direct_source.empty();
                                 }),"mixed RRIP addition has no independent UDF parent");
                        continue;
                    }
                    need(found->direct_source.empty(),
                         "mixed RRIP private target uses an unsupported source");
                    if(found->directory) {
                        // Authorize only an already empty independent
                        // directory. Do not implicitly expand a subtree
                        // or create children below a pending deletion.
                        const auto prefix=upper(key)+"/";
                        need(change.remove &&
                             std::none_of(udf.items().begin(),udf.items().end(),
                                 [&](const Item& item) {
                                     return upper(item.path).starts_with(prefix);
                                 }) &&
                             std::none_of(changes.begin(),changes.end(),
                                 [&](const ArchiveChange& other) {
                                     return upper(edit_path(other.path)).starts_with(prefix);
                                 }),"mixed RRIP private directory must be empty and have no pending child edits");
                    } else {
                        need(!change.directory &&
                             (change.remove ||
                              (std::filesystem::is_regular_file(
                                  std::filesystem::symlink_status(change.source)) &&
                               std::filesystem::file_size(change.source)<=image.size)),
                             "mixed RRIP edit requires bounded private regular files");
                    }
                    // Validate against the FULL original optical protection,
                    // before any selected shared payload is made writable.
                    for(const auto& extent:found->extents)
                        if(!extent.sparse && extent.length)
                            for(const auto& [at,length]:immutable)
                                need(!intersect(extent.offset,extent.length,at,length),
                                     "private RRIP edit aliases optical data");
                    continue;
                }
                need(!change.directory && found!=udf.items().end() &&
                     !found->directory && found->size && found->inline_data.empty() &&
                     found->direct_source.empty() && found->extents.size()==1 &&
                     !found->extents.front().sparse &&
                     found->extents.front().length==found->size &&
                     (change.remove ||
                      std::filesystem::is_regular_file(std::filesystem::symlink_status(change.source))),
                     "shared RRIP edit requires an existing external UDF file");
                if(!change.remove) {
                    const auto new_size=std::filesystem::file_size(change.source);
                    need(new_size>0 && new_size<=0xffffffffull &&
                         (resize_shared || new_size==found->size),
                         "shared RRIP replacement exceeds permitted single-record size");
                }
                const auto at=found->extents.front().offset;
                const auto bytes=found->size;
                need(at%block==0 && at>=257ull*block && at<=image.size &&
                     bytes<=image.size-at,
                     "shared RRIP payload outside bounded optical sectors");
                const auto rounded=(bytes+block-1)/block*block;
                need(rounded<=image.size-at,"shared RRIP sector range exceeds image");
                const auto exclusive=[&](std::uint64_t start,std::uint64_t length) {
                    need(!intersect(at,rounded,start,length),
                         "shared RRIP payload intersects protected metadata or another file");
                };
                for(const auto* ranges:{&image.boot_regions,&image.udf_metadata_regions,
                                        &image.iso_auxiliary_regions,&image.hybrid_protected_regions,
                                        &image.joliet_directory_regions})
                    for(const auto& [start,length]:*ranges)exclusive(start,length);
                each_extent(*image.root,exclusive);
                unsigned raw_matches=0;
                const Node* raw_target=nullptr;
                for(const auto& [name,node]:optical) {
                    (void)name;
                    if(!node->directory && node->sections.size()==1 &&
                       std::uint64_t(node->sections.front().lba)*block==at &&
                       node->sections.front().length==bytes && node->size==bytes) {
                        ++raw_matches;
                        raw_target=node;
                    } else each_extent(*node,exclusive);
                }
                need(raw_matches==1 && raw_target,
                     "shared RRIP payload has ambiguous primary allocation");
                if(coordinated_shared) {
                    // The independent sector-rounded checks above and
                    // below cover both raw trees, including directories.
                    // Do not use paired Joliet fields on an unpaired hybrid.
                    const auto add_record=[&](const Node& target) {
                        need(target.record_at && target.record.size()>=34 &&
                             target.record_at<=image.size &&
                             target.record.size()<=image.size-target.record_at &&
                             target.record_at%block+target.record.size()<=block,
                             "shared RRIP record has no bounded physical location");
                        auto expected=target.record;
                        both(expected,2,target.lba);
                        both(expected,10,static_cast<std::uint32_t>(target.size));
                        need(expected==target.record,
                             "shared RRIP record byte orders disagree");
                        if(delete_shared)
                            plan_shared_iso_delete(image,target,false,rr_delete_sectors);
                        else rr_plan.metadata_writes.emplace_back(target.record_at+2,16);
                    };
                    need(rr_targets.emplace(key,raw_target).second &&
                         (delete_shared?rr_plan.shared_deletions:rr_plan.shared_replacements)
                             .insert(key).second,
                         "duplicate shared RRIP edit target");
                    add_record(*raw_target);
                    if(image.joliet) {
                        const Node* supplementary_target=nullptr;
                        each_extent(*image.rr_bridge_joliet_root,exclusive);
                        for(const auto& [name,node]:joliet_index) {
                            (void)name;
                            if(!node->directory && node->sections.size()==1 &&
                               std::uint64_t(node->sections.front().lba)*block==at &&
                               node->sections.front().length==bytes && node->size==bytes) {
                                need(!supplementary_target,
                                     "shared RRIP resize has ambiguous Joliet allocation");
                                supplementary_target=node;
                            } else each_extent(*node,exclusive);
                        }
                        need(supplementary_target &&
                             rr_joliet_targets.emplace(key,supplementary_target).second,
                             "shared RRIP resize has no unique Joliet record");
                        add_record(*supplementary_target);
                    }
                }
                for(const auto& snapshot:rr_snapshots) {
                    unsigned matches=0;
                    for(const auto& item:snapshot.view.items) {
                        if(item.directory)continue;
                        const bool same=item.size==bytes && item.inline_data.empty() &&
                            item.extents.size()==1 && !item.extents.front().sparse &&
                            item.extents.front().offset==at &&
                            item.extents.front().length==bytes;
                        if(same) {
                            ++matches;
                            if(snapshot.view.format=="Rock Ridge")
                                need(item.path==key,"shared RRIP path differs from UDF name");
                        } else {
                            need(upper(item.path)!=upper(key),
                                 "shared RRIP name points at different optical data");
                            for(const auto& extent:item.extents)
                                if(!extent.sparse)exclusive(extent.offset,extent.length);
                        }
                    }
                    need(matches==1,"shared RRIP extent is absent or aliased in an optical view");
                }
                for(const auto& [start,length]:writable_payloads)
                    exclusive(start,length);
                writable_payloads.emplace_back(at,bytes);
                if(!coordinated_shared)
                    need(rr_in_place_targets.emplace(key,Extent{at,bytes,false}).second,
                         "duplicate in-place shared RRIP target");
            }
            // Remove only the exact, already proven file ranges. If an
            // unrelated protected interval overlaps any remaining part
            // of a sector, strict UDF allocation validation still fails.
            if(!coordinated_shared)
                immutable.erase(std::remove_if(immutable.begin(),immutable.end(),
                    [&](const auto& range) {
                        return std::find(writable_payloads.begin(),writable_payloads.end(),range)
                            !=writable_payloads.end();
                    }),immutable.end());
            else {
                // Compaction is confined to the original sector. A
                // sector shared by multiple raw directories cannot be
                // assigned to one namespace, even if both are readable.
                for(const auto& [at,patch]:rr_delete_sectors) {
                    unsigned owners=0;
                    const auto count_directory=[&](const Node& node) {
                        if(node.directory)each_extent(node,[&](auto start,auto bytes) {
                            if(intersect(at,patch.original.size(),start,bytes)) {
                                need(start<=at && at-start<=bytes &&
                                     patch.original.size()<=bytes-(at-start),
                                     "RRIP deletion sector straddles a directory");
                                ++owners;
                            }
                        });
                    };
                    count_directory(*image.root);
                    for(const auto& [name,node]:optical) {
                        (void)name;
                        count_directory(*node);
                    }
                    if(image.rr_bridge_joliet_root) {
                        count_directory(*image.rr_bridge_joliet_root);
                        for(const auto& [name,node]:joliet_index) {
                            (void)name;
                            count_directory(*node);
                        }
                    }
                    need(owners==1,"RRIP deletion sector has ambiguous directory ownership");
                    rr_plan.metadata_writes.emplace_back(at,patch.original.size());
                }
                std::sort(rr_plan.metadata_writes.begin(),rr_plan.metadata_writes.end());
                std::uint64_t end=0;
                for(const auto& [at,length]:rr_plan.metadata_writes) {
                    need(at>=end && at<=image.size && length<=image.size-at,
                         "shared RRIP record fields overlap");
                    end=at+length;
                    for(const auto* ranges:{&image.boot_regions,&image.udf_metadata_regions,
                                            &image.iso_auxiliary_regions,
                                            &image.hybrid_protected_regions})
                        for(const auto& [start,bytes]:*ranges)
                            need(!intersect(at,length,start,bytes),
                                 "shared RRIP record field aliases protected metadata");
                    const auto check_payloads=[&](const IsoNodeIndex& nodes) {
                        for(const auto& [name,node]:nodes) {
                            (void)name;
                            if(!node->directory)each_extent(*node,[&](auto start,auto bytes) {
                                need(!intersect(at,length,start,bytes),
                                     "shared RRIP record field aliases file payload");
                            });
                        }
                    };
                    check_payloads(optical);
                    check_payloads(joliet_index);
                    // The strict UDF preflight additionally refuses
                    // any optical write into a sparing resource.
                }
            }
        } else {
            need(std::any_of(udf.items().begin(),udf.items().end(),[&](const Item& item) {
                     return !item.directory && item.size && !conflicts(upper(item.path));
                 }),"RRIP Sparable Bridge requires a demonstrably independent UDF namespace");
            for(const auto& change:changes)
                need(!conflicts(upper(edit_path(change.path))),
                     "RRIP Sparable Bridge cannot modify an optical name or subtree");
        }
        OpticalEditGuard guard(image.size);
        for(const auto& [at,length]:immutable)guard.protect(at,length);
        const EditStageValidator validate=[&](const std::filesystem::path& staged) {
            need(std::filesystem::file_size(staged)==image.size,
                 "RRIP Sparable Bridge cannot resize the image");
            protect_iso_udf_stage(path,staged,image,progress,nullptr,nullptr,
                                  shared_payload && !coordinated_shared?&writable_payloads:nullptr);
            guard.verify(path,staged,progress);
            // Private allocation can invoke the UDF batch path even when
            // the optical records are unchanged. Independently prove the
            // shared files still use their exact original external extent.
            if(!rr_in_place_targets.empty()) {
                const Disc checked_udf(staged);
                need(checked_udf.format()=="UDF" &&
                     checked_udf.udf_has_sparable_partition(),
                     "mixed RRIP stage lost its Sparable namespace");
                for(const auto& [key,expected]:rr_in_place_targets) {
                    edit_tick(progress);
                    const auto found=std::find_if(checked_udf.items().begin(),
                        checked_udf.items().end(),[&](const Item& item) {
                            return item.path==key;
                        });
                    need(found!=checked_udf.items().end() && !found->directory &&
                         found->size==expected.length && found->inline_data.empty() &&
                         found->direct_source.empty() && found->extents.size()==1 &&
                         !found->extents.front().sparse &&
                         found->extents.front().offset==expected.offset &&
                         found->extents.front().length==expected.length,
                         "in-place shared RRIP mapping changed during UDF staging");
                }
            }
            // Map original physical extent to the newly recorded
            // contiguous extent. The UDF coordinator validates the
            // source payload and allocation before this callback.
            std::map<std::pair<std::uint64_t,std::uint64_t>,Extent> relocated;
            if(coordinated_shared) {
                const Disc final_udf(staged);
                need(final_udf.format()=="UDF" && final_udf.udf_has_sparable_partition(),
                     "resized RRIP stage lost its Sparable namespace");
                const auto payload_limit=std::uint64_t(image.joliet?
                    std::min(image.primary_volume_blocks,image.supplementary_volume_blocks):
                    image.primary_volume_blocks)*block;
                std::fstream out(staged,std::ios::binary|std::ios::in|std::ios::out);
                need(bool(out),"cannot open staged RRIP record fields");
                const auto patch_record=[&](const Node& node,const Extent& data) {
                    edit_tick(progress);
                    need(std::find(rr_plan.metadata_writes.begin(),rr_plan.metadata_writes.end(),
                                  std::pair<std::uint64_t,std::uint64_t>{node.record_at+2,16})!=
                             rr_plan.metadata_writes.end(),
                         "unplanned RRIP directory record write");
                    Bytes actual(node.record.size());
                    out.clear();
                    out.seekg(static_cast<std::streamoff>(node.record_at));
                    out.read(reinterpret_cast<char*>(actual.data()),
                             static_cast<std::streamsize>(actual.size()));
                    need(bool(out) && actual==node.record,
                         "RRIP directory record changed during UDF staging");
                    auto replacement=node.record;
                    both(replacement,2,static_cast<std::uint32_t>(data.offset/block));
                    both(replacement,10,static_cast<std::uint32_t>(data.length));
                    out.clear();
                    out.seekp(static_cast<std::streamoff>(node.record_at+2));
                    write(out,Bytes(replacement.begin()+2,replacement.begin()+18));
                };
                for(const auto& [key,node]:rr_targets) {
                    const auto found=std::find_if(final_udf.items().begin(),final_udf.items().end(),
                        [&](const Item& item){return item.path==key && !item.directory;});
                    if(delete_shared) {
                        need(found==final_udf.items().end(),
                             "deleted shared RRIP file remains in UDF");
                        continue;
                    }
                    need(found!=final_udf.items().end() && found->size &&
                         found->size<=0xffffffffull && found->inline_data.empty() &&
                         !found->extents.empty(),"resized shared RRIP file is absent");
                    const auto start=found->extents.front().offset;
                    need(start>=257ull*block && start%block==0 &&
                         start<=payload_limit && found->size<=payload_limit-start,
                         "resized RRIP payload exceeds a declared optical volume");
                    auto next=start;
                    for(const auto& run:found->extents) {
                        need(!run.sparse && run.offset==next &&
                             next-start<=found->size &&
                             run.length<=found->size-(next-start),
                             "resized RRIP payload is not contiguous");
                        next+=run.length;
                    }
                    need(next-start==found->size,
                         "resized RRIP recorded length differs");
                    const Extent data{start,found->size,false};
                    need(relocated.emplace(std::pair{std::uint64_t(node->lba)*block,node->size},
                                             data).second,
                         "duplicate RRIP relocation mapping");
                    patch_record(*node,data);
                    if(image.joliet)patch_record(*rr_joliet_targets.at(key),data);
                }
                std::map<std::uint64_t,Bytes> expected_sectors;
                for(const auto& [sector,patch]:rr_delete_sectors) {
                    edit_tick(progress);
                    auto data=patch.original;
                    auto removed=patch.removed;
                    std::sort(removed.rbegin(),removed.rend());
                    for(const auto& [at,bytes]:removed) {
                        need(at<=data.size() && bytes<=data.size()-at,
                             "RRIP deletion compaction exceeds sector");
                        data.erase(data.begin()+static_cast<std::ptrdiff_t>(at),
                                   data.begin()+static_cast<std::ptrdiff_t>(at+bytes));
                    }
                    data.resize(patch.original.size(),0);
                    Bytes old(patch.original.size());
                    out.clear();out.seekg(static_cast<std::streamoff>(sector));
                    out.read(reinterpret_cast<char*>(old.data()),
                             static_cast<std::streamsize>(old.size()));
                    need(bool(out) && old==patch.original,
                         "RRIP directory sector changed before compaction");
                    out.clear();out.seekp(static_cast<std::streamoff>(sector));
                    write(out,data);
                    expected_sectors.emplace(sector,std::move(data));
                }
                out.flush();
                need(bool(out),"cannot flush staged RRIP record fields");
                out.close();
                Image checked(staged,true);
                for(const auto& [at,bytes]:expected_sectors)
                    need(checked.read(at,bytes.size())==bytes,
                         "RRIP compacted sector differs from deletion plan");
                need(checked.udf_bridge && checked.descriptors==image.descriptors &&
                     checked.iso_system_use && checked.rr_bridge_preservable &&
                     checked.boot_regions==image.boot_regions &&
                     checked.boot_entries==image.boot_entries &&
                     checked.boot_lbas==image.boot_lbas &&
                     checked.boot_descriptor_lbas==image.boot_descriptor_lbas,
                     "resized RRIP stage changed optical envelope");
                verify_fixed_partition_envelope(path,staged,image,checked,progress);
                // Verify every protected byte after the callback,
                // excluding precisely the planned record fields or
                // independently verified compacted sectors. Old shared
                // payload and all CE continuations remain immutable.
                OpticalEditGuard post_guard(image.size);
                for(const auto& [at,length]:immutable) {
                    auto pos=at;
                    const auto limit=at+length;
                    for(const auto& [field,bytes]:rr_plan.metadata_writes) {
                        if(field+bytes<=pos)continue;
                        if(field>=limit)break;
                        if(field>pos)post_guard.protect(pos,field-pos);
                        pos=std::max(pos,field+bytes);
                        if(pos>=limit)break;
                    }
                    if(pos<limit)post_guard.protect(pos,limit-pos);
                }
                post_guard.verify(path,staged,progress);
            }
            for(const auto& snapshot:rr_snapshots) {
                edit_tick(progress);
                const auto actual=inspect_iso_namespace(staged,snapshot.primary,
                                                        snapshot.ignore_rr);
                auto expected_items=snapshot.view.items;
                if(delete_shared) {
                    expected_items.erase(std::remove_if(expected_items.begin(),expected_items.end(),
                        [&](const Item& item) {
                            return !item.directory && item.extents.size()==1 &&
                                std::find(writable_payloads.begin(),writable_payloads.end(),
                                    std::pair{item.extents.front().offset,item.size})!=
                                        writable_payloads.end();
                        }),expected_items.end());
                    need(snapshot.view.items.size()-expected_items.size()==rr_targets.size(),
                         "RRIP deletion snapshot has ambiguous target coverage");
                }
                need(actual.format==snapshot.view.format &&
                     actual.items.size()==expected_items.size() &&
                     std::equal(actual.items.begin(),actual.items.end(),
                        expected_items.begin(),[&](const Item& a,const Item& b) {
                        if(a.path!=b.path || a.directory!=b.directory ||
                           a.attributes!=b.attributes || a.dos_time!=b.dos_time ||
                           a.inline_data!=b.inline_data)return false;
                        if(!b.directory && b.extents.size()==1) {
                            const auto& old=b.extents.front();
                            const auto moved=relocated.find({old.offset,old.length});
                            if(moved!=relocated.end()) {
                                const auto& expected=moved->second;
                                return a.size==expected.length && a.extents.size()==1 &&
                                    a.extents.front().offset==expected.offset &&
                                    a.extents.front().length==expected.length &&
                                    !a.extents.front().sparse;
                            }
                        }
                        return a.size==b.size && a.extents.size()==b.extents.size() &&
                            std::equal(a.extents.begin(),a.extents.end(),
                                b.extents.begin(),[](const Extent& x,const Extent& y) {
                                    return x.offset==y.offset && x.length==y.length &&
                                           x.sparse==y.sparse;
                                });
                    }),"staged RRIP/ISO/Joliet namespace differs from edit plan");
            }
        };
        image.file.close();
        edit_udf(path,changes,progress,true,validate,immutable,
                 coordinated_shared?&rr_plan:nullptr,partitioned);
        return;
    }
    const bool shared=std::any_of(changes.begin(),changes.end(),[&](const ArchiveChange& change) {
        return optical_paths.count(upper(edit_path(change.path)))!=0;
    });
    // A fully mirrored namespace must never silently downgrade a new
    // file to a UDF-private entry when the optical planner refuses it.
    // Check the namespace shape independently of mapping validity;
    // actual extent equality is required below by the mirrored planner.
    std::set<std::string> udf_paths;
    std::map<std::string,const Item*> udf_by_folded;
    bool mirrored=udf.items().size()==optical.size();
    for(const auto& item:udf.items()) {
        const auto key=upper(item.path);
        const auto found=optical.find(key);
        udf_by_folded.emplace(key,&item);
        if(!udf_paths.insert(key).second || found==optical.end() ||
           found->second->directory!=item.directory)mirrored=false;
    }
    const bool directory_removal=std::any_of(changes.begin(),changes.end(),
        [&](const ArchiveChange& change) {
            const auto found=optical.find(upper(edit_path(change.path)));
            return change.remove && found!=optical.end() && found->second->directory;
        });
    if(directory_removal) {
        need(mirrored,"shared Sparable directory deletion requires a mirrored namespace");
        std::set<std::string> explicit_paths;
        std::map<std::string,ArchiveChange> expanded;
        auto select=[&](const std::string& folded,const std::string& exact) {
            const auto found=optical.find(folded);
            const auto item=udf_by_folded.find(folded);
            need(found!=optical.end() && item!=udf_by_folded.end() &&
                 item->second->path==exact &&
                 item->second->directory==found->second->directory,
                 "Sparable recursive deletion path or type mismatch");
            expanded.emplace(folded,ArchiveChange{exact,{},true,item->second->directory});
            need(expanded.size()<=200000,
                 "Sparable recursive deletion exceeds namespace limit");
        };
        for(const auto& change:changes) {
            edit_tick(progress);
            const auto key=edit_path(change.path);
            const auto folded=upper(key);
            const auto found=optical.find(folded);
            need(change.remove && found!=optical.end() &&
                 (!change.directory || found->second->directory) &&
                 explicit_paths.insert(folded).second,
                 "Sparable directory deletion requires distinct existing delete targets");
            select(folded,key);
            if(!found->second->directory)continue;
            const auto prefix=folded+"/";
            for(auto it=optical.lower_bound(prefix);
                it!=optical.end() && it->first.starts_with(prefix);++it) {
                const auto item=udf_by_folded.find(it->first);
                need(item!=udf_by_folded.end() &&
                     item->second->path.starts_with(key+"/"),
                     "Sparable recursive deletion has an unmatched UDF descendant");
                select(it->first,item->second->path);
            }
        }
        changes.clear();
        changes.reserve(expanded.size());
        for(auto& [key,change]:expanded) {
            (void)key;
            changes.push_back(std::move(change));
        }
        fragmented_payload=true; // reserve a fresh optical tree/path tables
    }
    const bool mixed_shared=shared && mirrored && !directory_removal &&
        std::any_of(changes.begin(),changes.end(),[&](const ArchiveChange& c) {
            return !c.remove && !optical.count(upper(edit_path(c.path)));
        });
    if(mixed_shared)fragmented_payload=true; // reserve complete optical tree once
    need(!fragmented_payload || mirrored,
         "fragmented Sparable Bridge needs a fully mirrored namespace");
    OpticalEditGuard guard(image.size);
    for(const auto& [at,length]:immutable)guard.protect(at,length);
    if(shared || mirrored) {
        // Both coordinated routes require identical optical namespaces,
        // not a union of potentially hidden primary aliases.
        for(bool primary:{true,false}) {
            const auto view=inspect_iso_namespace(path,primary);
            std::set<std::string> seen;
            for(const auto& item:view.items) {
                const auto key=upper(item.path);
                if(!image.boot_descriptor_lbas.empty() &&
                   !optical.count("BOOT.IMAGES") &&
                   (key=="BOOT.IMAGES" || key.starts_with("BOOT.IMAGES/")))continue;
                const auto found=optical.find(key);
                need(found!=optical.end() && seen.insert(key).second &&
                     item.directory==found->second->directory &&
                     (item.directory || iso_item_matches_sections(item,*found->second)),
                     "UDF Sparable Bridge optical views disagree");
            }
            need(seen.size()==optical.size(),
                 "UDF Sparable Bridge optical view omits a path");
        }
        for(const auto& change:changes) {
            const auto key=edit_path(change.path);
            const auto found=optical.find(upper(key));
            if(shared && !(mixed_shared && found==optical.end())) {
                need(found!=optical.end() &&
                     (directory_removal?
                         (change.remove && found->second->directory==change.directory):
                         (!found->second->directory && !change.directory)) &&
                     std::any_of(udf.items().begin(),udf.items().end(),[&](const Item& item) {
                         return item.path==key &&
                             (change.directory?item.directory:
                              (!item.directory &&
                               shared_physical_mapping(item,*found->second,!mirrored)));
                     }),"UDF Sparable Bridge requires validated existing shared paths");
            } else {
                need(!change.remove && found==optical.end() &&
                     !udf_paths.count(upper(key)),
                     "UDF Sparable Bridge mirrored creation requires new paths");
            }
        }
        auto edit=prepare_bridge_metadata_edit(path,image,changes,false,
                                                false,nullptr,fragmented_payload);
        need(edit && !edit->mbr_append && !edit->gpt_append &&
             edit->plan.type1_fixed_partitioned==partitioned,
             "UDF Sparable Bridge requires a fixed shared namespace plan");
        const auto& plan=edit->plan;
        const bool existing_tree=shared && mirrored && edit->adding_shared &&
            plan.type1_fixed_shared_existing && plan.type1_fixed_shared_add &&
            plan.type1_fixed_metadata && plan.iso_metadata_blocks &&
            (mixed_shared?
                (!plan.shared_additions.empty() || !plan.shared_directories.empty()):
                (plan.shared_additions.empty() && plan.shared_directories.empty())) &&
            plan.shared_replacements.size()+plan.shared_deletions.size()+
                plan.shared_additions.size()+plan.shared_directories.size()==changes.size();
        need((shared?((!edit->adding_shared &&
                       plan.type1_fixed_shared_existing &&
                       edit->shared.size()==changes.size()) || existing_tree):
                      (edit->adding_shared && plan.type1_fixed_shared_add &&
                       !plan.type1_fixed_shared_existing &&
                       plan.shared_additions.size()+
                           plan.shared_directories.size()==changes.size())) &&
             (!fragmented_payload || (edit->adding_shared &&
                 plan.type1_fragmented_payload && plan.type1_fixed_metadata)),
             "UDF Sparable Bridge requires a fixed shared namespace plan");
        const EditStageValidator validate=[&](const std::filesystem::path& staged) {
            need(std::filesystem::file_size(staged)==image.size,
                 "UDF Sparable Bridge cannot resize the physical image");
            // The UDF transaction must preserve the whole old optical
            // envelope until the explicitly authorized record patch.
            guard.verify(path,staged,progress);
            validate_bridge_metadata_stage(path,staged,image,*edit,progress);
        };
        image.file.close();
        try {
            edit_udf(path,changes,progress,true,validate,immutable,&edit->plan,
                     partitioned);
        } catch(const EditSharedFragmentationRequired&) {
            // The allocator emits this only before the stage exists.
            // Reparse the original once and reserve bounded Level-3
            // records. Never retry failed validation, cancellation,
            // ordinary capacity errors or a split namespace.
            need(mirrored && !fragmented_payload,
                 "fragmented Sparable Bridge needs a mirrored fixed-size tree");
            edit_tick(progress);
            Image retry(path,true);
            const Disc retry_udf(path);
            need(retry_udf.format()=="UDF" &&
                 retry_udf.udf_has_sparable_partition() &&
                 retry.size==image.size &&
                 retry.hybrid_system_area==partitioned &&
                 retry.gpt_hybrid==image.gpt_hybrid &&
                 retry.hybrid_protected_regions==image.hybrid_protected_regions &&
                 retry.gpt_first_usable==image.gpt_first_usable &&
                 retry.gpt_last_usable==image.gpt_last_usable,
                 "Sparable Bridge changed before fragmented retry");
            edit_iso_sparable_bridge(path,retry,retry_udf,changes,progress,true);
        }
        return;
    }
    need(std::any_of(udf.items().begin(),udf.items().end(),[&](const Item& item) {
        return !item.directory && !optical_paths.count(upper(item.path));
    }),"UDF Sparable Bridge requires a demonstrably independent UDF namespace");
    for(const auto& change:changes) {
        const auto key=upper(edit_path(change.path));
        if(change.remove) {
            const auto it=optical_paths.lower_bound(key+"/");
            need(it==optical_paths.end() || !it->starts_with(key+"/"),
                 "UDF Sparable Bridge removal would affect an ISO subtree");
        }
    }
    const EditStageValidator validate=[&](const std::filesystem::path& staged) {
        need(std::filesystem::file_size(staged)==image.size,
             "UDF Sparable Bridge cannot resize the physical image");
        protect_iso_udf_stage(path,staged,image,progress);
        guard.verify(path,staged,progress);
    };
    image.file.close();
    edit_udf(path,changes,progress,true,validate,immutable,nullptr,partitioned);
}

void edit_iso_udf_bridge_metadata(const std::filesystem::path& path,
                                  Image& image,
                                  const std::vector<ArchiveChange>& changes,
                                  const EditProgress& progress) {
    auto edit=prepare_bridge_metadata_edit(path,image,changes);
    try {
        execute_bridge_metadata_edit(path,image,changes,progress,*edit);
    } catch(const EditSharedFragmentationRequired&) {
        // Only emitted during in-memory allocation, before EditTransaction
        // or any staged file is created. Reparse the source and rebuild
        // an explicit bounded optical tree once; do not retry cancellation,
        // ordinary unsupported layouts, I/O errors or failed readback.
        need(edit->plan.type1_fixed_shared_add ||
             edit->plan.type1_fixed_shared_existing,
             "unexpected shared fragmentation signal");
        edit_tick(progress);
        Image retry(path,true);
        auto fragmented=prepare_bridge_metadata_edit(path,retry,changes,false,
                                                       false,nullptr,true);
        execute_bridge_metadata_edit(path,retry,changes,progress,*fragmented);
    }
}
}
// Keep the write and independent readback phases in separate stack frames.
// In particular, do not carry a capturing capacity closure through the
// full ISO authoring function. MSVC x64 ASan reported use-after-poison
// at its invocation in ordinary multi-file F5 batches. No sanitizer
// instrumentation or validation is disabled.
static void check_iso_capacity(std::uint64_t next,std::uint64_t blocks,
                               const std::optional<HybridTailPlan>& hybrid_tail) {
    need(next<0xffffffffu && blocks<0xffffffffull-next,"ISO size limit");
    if(hybrid_tail)
        need(next<=hybrid_tail->limit && blocks<=hybrid_tail->limit-next,
             "hybrid ISO has insufficient verified padding; partition resize required");
}
static std::uint64_t write_iso_rebuild(
        Image& image,std::fstream& out,const std::vector<Node*>& all,
        const std::vector<Node*>& dirs,
        const std::optional<HybridTailPlan>& hybrid_tail,
        const std::optional<GptGrowthPlan>& gpt_growth,
        const std::optional<MbrGrowthPlan>& mbr_growth,
        const EditProgress& progress) {
    std::uint64_t next=hybrid_tail?hybrid_tail->first:image.size/block;
    if(hybrid_tail) {
        out.seekp(static_cast<std::streamoff>(next*block));
        need(bool(out),"cannot seek verified hybrid ISO tail");
    }
    for(auto* n:all)if(!n->source.empty()) {
        check_iso_capacity(next,(n->size+block-1)/block,hybrid_tail);
        n->lba=static_cast<std::uint32_t>(next);
        std::ifstream source(n->source,std::ios::binary);
        need(bool(source),"cannot open ISO replacement source");
        // ECMA-119 Level 3 permits multiple records per file. Every
        // nonfinal section is aligned and fits the 32-bit data length.
        n->sections.clear(); // discard preflight-only section addresses
        auto left=n->size;
        do {
            const auto bytes=static_cast<std::uint32_t>(
                std::min(left,iso_max_section));
            n->sections.push_back({static_cast<std::uint32_t>(next),bytes});
            copy_bytes(source,out,bytes,progress);
            write(out,Bytes((block-bytes%block)%block));
            next+=(std::uint64_t(bytes)+block-1)/block;
            left-=bytes;
        } while(left);
        need(source.peek()==std::char_traits<char>::eof(),
             "ISO replacement source grew during write");
    }
    if(hybrid_tail && image.joliet)
        for(auto* d:dirs) {
            const auto bytes=std::max(directory_data(*d,0).size(),
                                      directory_data(*d,1).size());
            need(bytes<=0xffffffffu,"hybrid ISO directory too large");
            d->new_size[0]=d->new_size[1]=static_cast<std::uint32_t>(bytes);
        }
    for(unsigned view=0;view<(image.joliet?2u:1u);++view){
        for(auto* d:dirs){
            if(!hybrid_tail || !image.joliet)
                d->new_size[view]=static_cast<std::uint32_t>(directory_data(*d,view).size());
            check_iso_capacity(next,d->new_size[view]/block,hybrid_tail);
            d->new_lba[view]=static_cast<std::uint32_t>(next);
            next+=d->new_size[view]/block;
        }
        for(auto* d:dirs){
            edit_tick(progress);
            auto bytes=directory_data(*d,view);
            need(bytes.size()<=d->new_size[view],"ISO directory allocation changed");
            bytes.resize(d->new_size[view],0);
            write(out,bytes);
        }
        // ISO 9660 path-table numbering must be breadth-first and sorted
        // by the directory identifier within each parent. Primary and
        // Joliet namespaces can have different identifier orders.
        std::vector<Node*> path_dirs{image.root.get()};
        for(std::size_t parent=0;parent<path_dirs.size();++parent){
            std::vector<Node*> child_dirs;
            for(const auto& child:path_dirs[parent]->children)
                if(child->directory)child_dirs.push_back(child.get());
            std::sort(child_dirs.begin(),child_dirs.end(),[&](const Node* a,const Node* b){
                const Bytes& lhs=view?a->joliet_identifier:a->identifier;
                const Bytes& rhs=view?b->joliet_identifier:b->identifier;
                const auto count=std::min(lhs.size(),rhs.size());
                for(std::size_t i=0;i<count;++i)if(lhs[i]!=rhs[i])return lhs[i]<rhs[i];
                return lhs.size()<rhs.size();
            });
            // Adding individually also avoids GCC 14's erroneous optimized
            // vector range-insert -Wstringop-overflow under -Werror.
            for(auto* child:child_dirs)path_dirs.push_back(child);
        }
        need(path_dirs.size()==dirs.size(),"inconsistent ISO path table directory count");
        std::map<Node*,unsigned> numbers;
        for(std::size_t i=0;i<path_dirs.size();++i)
            numbers[path_dirs[i]]=static_cast<unsigned>(i+1);
        std::array<std::uint32_t,2> table_lba{};std::uint32_t table_size=0;
        for(unsigned big=0;big<2;++big){Bytes table;for(auto* d:path_dirs){Bytes id=d==image.root.get()?Bytes{0}:(view?d->joliet_identifier:d->identifier);const auto at=table.size();table.resize(at+8+id.size()+(id.size()%2));table[at]=static_cast<unsigned char>(id.size());put(table,at+2,d->new_lba[view],4,big!=0);put(table,at+6,numbers[d->parent?d->parent:d],2,big!=0);std::copy(id.begin(),id.end(),table.begin()+static_cast<std::ptrdiff_t>(at+8));}
            table_size=static_cast<std::uint32_t>(table.size());table_lba[big]=static_cast<std::uint32_t>(next);table.resize((table.size()+block-1)/block*block);check_iso_capacity(next,table.size()/block,hybrid_tail);next+=table.size()/block;write(out,table);}
        for(auto& [lba,vd]:image.descriptors)if((vd[0]==2)==(view==1)){both(vd,132,table_size);put(vd,140,table_lba[0]);put(vd,144,0);put(vd,148,table_lba[1],4,true);put(vd,152,0);auto r=record(*image.root,Bytes{0},view);std::copy(r.begin(),r.end(),vd.begin()+156);(void)lba;}
    }
    for(auto& [lba,vd]:image.descriptors){both(vd,80,static_cast<std::uint32_t>(next));out.seekp(std::uint64_t(lba)*block);write(out,vd);}
    if(gpt_growth)write_gpt_growth(out,*gpt_growth,image.size,next,progress);
    if(mbr_growth)write_mbr_growth(out,*mbr_growth,next,progress);
    return next;
}
static void verify_iso_rebuild(
        const std::filesystem::path& staged,const Image& image,
        const std::vector<ArchiveChange>& changes,std::uint64_t next,
        const std::optional<HybridTailPlan>& hybrid_tail,
        const std::optional<GptGrowthPlan>& gpt_growth,
        const std::optional<MbrGrowthPlan>& mbr_growth,
        const EditProgress& progress) {
    // Reparse the staged namespaces and reject changed El Torito references
    // even if the ISO directory metadata itself remains parseable.
    {
        Image verified(staged,false,image.hybrid_rr_strict);
        need(verified.size==(gpt_growth?gpt_growth->physical_size:
                                 mbr_growth?mbr_growth->physical_size:
                                 hybrid_tail?image.size:next*block) &&
             verified.declared_volume_blocks==next,
             "staged ISO physical or logical size mismatch");
        if(hybrid_tail) {
            auto expected_regions=image.hybrid_protected_regions;
            if(gpt_growth) {
                const auto& g=*gpt_growth;
                for(auto& [at,length]:expected_regions) {
                    if(at==image.size-512 && length==512)at=g.new_header;
                    else if(at==g.old_backup && length==g.entries.size())at=g.new_table;
                }
                need(verified.gpt_first_usable==image.gpt_first_usable &&
                     verified.gpt_last_usable==g.new_table/512-1 &&
                     verified.read(0,512)==g.mbr &&
                     verified.read(512,512)==g.primary &&
                     verified.read(g.new_table,g.entries.size())==g.entries &&
                     verified.read(g.new_header,512)==g.backup,
                     "relocated GPT metadata differs from growth plan");
                const auto old=verified.read(g.old_backup,
                    static_cast<std::size_t>(image.size-g.old_backup));
                need(std::all_of(old.begin(),old.end(),[](auto c){return c==0;}),
                     "obsolete GPT backup was not cleared");
            }
            if(mbr_growth) {
                need(verified.read(0,512)==mbr_growth->mbr,
                     "grown MBR header differs from plan");
                const auto bytes=verified.read(next*block,
                    static_cast<std::size_t>(verified.size-next*block));
                need(std::all_of(bytes.begin(),bytes.end(),[](auto c){return c==0;}),
                     "grown MBR alignment padding is not zero");
            }
            need(verified.hybrid_system_area && verified.gpt_hybrid==image.gpt_hybrid &&
                 verified.hybrid_protected_regions==expected_regions &&
                 verified.descriptors==image.descriptors,
                 "hybrid partition geometry or ISO descriptor readback changed");
            const auto wanted=index_iso_tree(*image.root);
            const auto actual=index_iso_tree(*verified.root);
            need(wanted.size()==actual.size(),"hybrid ISO namespace entry count differs");
            for(const auto& [key,node]:wanted) {
                const auto found=actual.find(key);
                need(found!=actual.end() && found->second->directory==node->directory &&
                     found->second->identifier==node->identifier &&
                     found->second->joliet_identifier==node->joliet_identifier &&
                     (node->directory?
                        (found->second->lba==node->new_lba[0] &&
                         found->second->size==node->new_size[0]):
                        (found->second->size==node->size &&
                         found->second->sections==node->sections)),
                     "hybrid ISO namespace differs from rebuild plan");
                if(image.hybrid_rr_strict)
                    need(found->second->record==
                         record(*node,node->identifier,0,nullptr,nullptr,false,
                                &node->rr_record),
                         "hybrid Rock Ridge record differs from remaster plan");
            }
            if(image.hybrid_rr_strict) {
                auto verify_dots=[](const Node& want,const Node& got) {
                    if(!want.directory)return;
                    need(got.rr_dot==record(want,Bytes{0},0,&want,nullptr,
                                           false,&want.rr_dot,true) &&
                         got.rr_parent==record(want,Bytes{1},0,
                              want.parent?want.parent:&want,nullptr,false,
                              &want.rr_parent,true),
                         "hybrid Rock Ridge dot metadata differs from remaster plan");
                };
                verify_dots(*image.root,*verified.root);
                for(const auto& [key,node]:wanted)
                    verify_dots(*node,*actual.at(key));
            }
        }
        need(verified.rr_rebuild==image.rr_rebuild,
             "Rock Ridge extension lost in staged ISO");
        need(verified.boot_descriptor_lbas==image.boot_descriptor_lbas &&
             verified.boot_entries==image.boot_entries &&
             verified.boot_lbas==image.boot_lbas &&
             verified.boot_regions==image.boot_regions &&
             verified.boot_regions_bounded==image.boot_regions_bounded,
             "El Torito boot references changed in staged ISO");
        // Parsing both ISO9660 and Joliet metadata is not enough to prove F5
        // wrote the user's bytes. Independently locate every requested path
        // in the rebuilt ISO tree, then compare the complete staged file
        // extent with the original source in bounded chunks.
        for(const auto& change:changes) {
            edit_tick(progress);
            Node* entry=verified.root.get();
            std::istringstream parts(edit_path(change.path));
            std::string component;
            while(entry && std::getline(parts,component,'/')) {
                const auto it=std::find_if(
                    entry->children.begin(),entry->children.end(),
                    [&](const auto& child){
                        return upper(child->logical)==upper(component);
                    });
                entry=it==entry->children.end()?nullptr:it->get();
            }
            if(change.remove) {
                need(!entry,"deleted ISO entry remains visible after rebuild");
                continue;
            }
            need(entry && entry->directory==change.directory,
                 "added ISO path is missing or has the wrong type");
            if(change.directory)continue;
            const auto expected=std::filesystem::file_size(change.source);
            need(expected==entry->size,
                 "staged ISO file length differs from F5 source");
            need(!entry->sections.empty(),
                 "staged ISO file has no section records");
            std::ifstream input(change.source,std::ios::binary);
            std::ifstream output(staged,std::ios::binary);
            need(bool(input) && bool(output),
                 "cannot open ISO file for independent F5 verification");
            const auto verify_buffer=static_cast<std::size_t>(
                std::max<std::uint64_t>(1,std::min<std::uint64_t>(expected,4u*1024u*1024u)));
            std::vector<char> source_chunk(verify_buffer),stage_chunk(verify_buffer);
            std::uint64_t checked=0;
            for(const auto& section:entry->sections) {
                const auto at=std::uint64_t(section.lba)*block;
                need(at<=verified.size && section.length<=verified.size-at &&
                     section.length<=expected-checked,
                     "staged ISO section outside image or file bounds");
                output.clear();
                output.seekg(static_cast<std::streamoff>(at));
                need(bool(output),"cannot locate ISO file during verification");
                for(std::uint64_t left=section.length;left;) {
                edit_tick(progress);
                const auto n=static_cast<std::streamsize>(
                    std::min<std::uint64_t>(left,source_chunk.size()));
                input.read(source_chunk.data(),n);
                output.read(stage_chunk.data(),n);
                need(input.gcount()==n && output.gcount()==n &&
                     std::memcmp(source_chunk.data(),stage_chunk.data(),
                                 static_cast<std::size_t>(n))==0,
                     "staged ISO F5 data differs from original source");
                    left-=static_cast<std::uint64_t>(n);
                }
                checked+=section.length;
            }
            need(checked==expected,"staged ISO section lengths differ from source");
            need(input.peek()==std::char_traits<char>::eof(),
                 "ISO F5 source grew during staging");
        }
    }
}
// Reuse the existing exact-source editor for both ordinary and
// pre-expanded images. An ESP shortage is an internal planning signal,
// never an authorization to edit the source directly.
void edit_partition_offset_dispatch(const std::filesystem::path& path,Image& image,
        const std::vector<ArchiveChange>& changes,const EditProgress& progress) {
    // The partition-offset profile must never reach the ordinary
    // single-descriptor remaster. Its bounded writer can relocate
    // regular files only within a verified common zero tail.
    if(image.joliet && image.iso_system_use && !changes.empty() &&
       (std::all_of(changes.begin(),changes.end(),[](const auto& c){
            return !c.directory;
        }) || (changes.size()==1 && changes.front().directory))) {
        const Disc original(path);
        if(original.format()=="Rock Ridge" &&
           std::all_of(changes.begin(),changes.end(),[&](const auto& c){
               const auto key=upper(edit_path(c.path));
               const auto found=std::find_if(original.items().begin(),original.items().end(),
                   [&](const Item& item){return upper(item.path)==key;});
               return c.remove ?
                   found!=original.items().end() &&
                       (!found->directory || changes.size()==1) :
                   found==original.items().end();
           })) {
            edit_partition_offset_files(path,image,original,changes,progress);
            return;
        }
    }
    (void)edit_iso_equal_length(path,image,changes,progress);
    return;

}

void edit_partition_offset_with_esp_growth(const std::filesystem::path& path,Image& image,
        const std::vector<ArchiveChange>& changes,const EditProgress& progress) {
    std::uint64_t requested=0;
    try {
        edit_partition_offset_dispatch(path,image,changes,progress);
        return;
    } catch(const PartitionOffsetEspSpaceRequired& shortage) {
        requested=shortage.end;
    }
    // An outer transaction keeps the original image intact throughout
    // growth, retry, independent readback and the final ordinary edit.
    // Reserve modest metadata room, then grow geometrically if another
    // planning pass needs space. Every retry advances the physical ISO
    // boundary, is independently verified and remains within the MBR
    // address space. No fixed byte quota or retry count blocks large F5.
    EditTransaction tx(path);
    std::uint64_t grown=0;
    const auto reserve=[&](const Image& source,std::uint64_t end) {
        need(end>source.offset_partition_end && source.size<partition_offset_max_disk,
             "appended ESP expansion cannot advance its ISO boundary");
        const auto available=partition_offset_max_disk-source.size;
        const auto required=end-source.offset_partition_end;
        need(required<=available,
             "appended ESP expansion exceeds MBR address space");
        return std::min(available,
                        std::max({required,std::uint64_t(1024u*1024u),grown}));
    };
    auto shift=reserve(image,requested);
    stage_partition_offset_esp_growth(tx,path,image,shift,progress);
    grown+=shift;
    for(;;) {
        edit_tick(progress);
        Image staged(tx.output,true,false,true);
        try {
            edit_partition_offset_dispatch(tx.output,staged,changes,progress);
            break;
        } catch(const PartitionOffsetEspSpaceRequired& shortage) {
            shift=reserve(staged,shortage.end);
            EditTransaction extra(tx.output);
            stage_partition_offset_esp_growth(extra,tx.output,staged,shift,progress);
            extra.commit(progress);
            grown+=shift;
        }
    }
    tx.commit(progress);
}

void edit_iso(const std::filesystem::path& path,const std::vector<ArchiveChange>& changes,const EditProgress& progress) {
    edit_tick(progress);Image image(path,true,false,true);
    // Duplicate WCX entries can otherwise shadow each other in the rebuilt
    // ISO tree. Detect them before selecting either the ISO or UDF writer.
    // No source or staging bytes have been touched at this point.
    std::set<std::string> targets;
    for(const auto& change:changes) {
        const auto key=upper(edit_path(change.path));
        need(targets.insert(key).second,
             "ISO edit batch contains duplicate or case-colliding paths");
    }
    for(const auto& change:changes) {
        if(!change.remove)continue;
        const auto folder=upper(edit_path(change.path))+"/";
        for(const auto& other:changes)
            if(!other.remove)
                need(!upper(edit_path(other.path)).starts_with(folder),
                     "ISO edit batch adds into a deleted directory");
    }
    std::optional<HybridTailPlan> hybrid_tail;
    if(image.hybrid_system_area && !image.udf_bridge) {
        if(image.offset_partition_blocks) {
            edit_partition_offset_with_esp_growth(path,image,changes,progress);
            return;
        }
        bool same_size=false;
        if(image.iso_system_use) {
            // The ordinary parsed tree has ISO aliases, not RRIP NM
            // names. Keep the byte-only path for equal-length edits.
            const Disc disc(path);
            same_size=disc.format()=="Rock Ridge" && !changes.empty() &&
                std::all_of(changes.begin(),changes.end(),[&](const ArchiveChange& c) {
                    if(c.remove || c.directory || !std::filesystem::is_regular_file(
                           std::filesystem::symlink_status(c.source)))return false;
                    const auto key=edit_path(c.path);
                    const auto item=std::find_if(disc.items().begin(),disc.items().end(),
                        [&](const Item& entry){return entry.path==key && !entry.directory;});
                    return item!=disc.items().end() &&
                           item->size==std::filesystem::file_size(c.source);
                });
        } else {
            const auto index=index_iso_tree(*image.root);
            same_size=!changes.empty() &&
                std::all_of(changes.begin(),changes.end(),[&](const ArchiveChange& c) {
                    if(c.remove || c.directory || !std::filesystem::is_regular_file(
                           std::filesystem::symlink_status(c.source)))return false;
                    const auto found=index.find(upper(edit_path(c.path)));
                    return found!=index.end() && !found->second->directory &&
                           found->second->sections.size()==1 &&
                           found->second->size==std::filesystem::file_size(c.source);
                });
        }
        if(same_size) {
            (void)edit_iso_equal_length(path,image,changes,progress);
            return;
        }
        if(image.iso_system_use) {
            // Unknown SUSP, unmatched views and unsupported geometry
            // fail before staging. Never downgrade to plain ISO rebuild.
            image.file.close();
            image=Image(path,true,true);
        }
        const auto index=index_iso_tree(*image.root);
        hybrid_tail=plan_hybrid_tail(image,progress);
        // Check the original targets before changing the in-memory tree.
        for(const auto& c:changes) {
            const auto found=index.find(upper(edit_path(c.path)));
            if(found!=index.end())protect_hybrid_target(*found->second,image);
        }
    }
    if(image.udf_bridge) {
        // Prefer the non-metadata equal-length replacement for a pre-existing
        // single-extent file (including UDF-only paths).
        const Disc udf(path);
        need(udf.format()=="UDF","ISO/UDF filesystem is unreadable");
        // VAT must never take the legacy in-place equal-length shortcut,
        // even when the current file has one ordinary physical extent.
        // The parsed map family, not a guessed revision string or the
        // Type-1 write preflight, determines this routing.
        if(udf.udf_has_virtual_partition()) {
            edit_iso_vat_bridge(path,image,udf,changes,progress);
            return;
        }
        if(udf.udf_has_sparable_partition()) {
            edit_iso_sparable_bridge(path,image,udf,changes,progress);
            return;
        }
        bool same_size_replace=!changes.empty();
        for(const auto& change:changes) {
            if(change.remove || change.directory ||
               !std::filesystem::is_regular_file(
                   std::filesystem::symlink_status(change.source))) {
                same_size_replace=false;
                break;
            }
            const auto key=edit_path(change.path);
            const auto it=std::find_if(udf.items().begin(),udf.items().end(),
                [&](const Item& entry){return !entry.directory && entry.path==key;});
            if(it==udf.items().end() ||
               std::filesystem::file_size(change.source)!=it->size ||
               it->size==0 || it->extents.size()!=1 || it->extents[0].sparse ||
               !it->inline_data.empty()) {
                same_size_replace=false;
                break;
            }
        }
        if(same_size_replace)
            edit_iso_udf_bridge_equal_length(path,image,changes,progress);
        else
            edit_iso_udf_bridge_metadata(path,image,changes,progress);
        return;
    }
    // Preserve the complete ISO9660/Joliet metadata for ordinary, same-size
    // replacements whenever the physical ownership proof permits a patch.
    // Cases with an unbounded boot image, RRIP metadata, shared extents or
    // a changed file size retain the established rebuild path.
    if(!image.hybrid_system_area && !image.iso_system_use &&
       image.boot_regions_bounded && !changes.empty() &&
       !image_stage_clone_disabled("ISO_WCX_ISO_FORCE_REBUILD")) {
        const auto index=index_iso_tree(*image.root);
        const bool eligible=std::all_of(changes.begin(),changes.end(),
            [&](const ArchiveChange& c) {
                if(c.remove || c.directory || !std::filesystem::is_regular_file(
                       std::filesystem::symlink_status(c.source)))return false;
                const auto found=index.find(upper(edit_path(c.path)));
                return found!=index.end() && !found->second->directory &&
                       found->second->size>0 && found->second->sections.size()==1 &&
                       std::filesystem::file_size(c.source)>0 &&
                       found->second->size>=std::filesystem::file_size(c.source);
            });
        if(eligible && edit_iso_equal_length(path,image,changes,progress))return;
    }
    // Non-emulated catalog entries may refer to a short BIOS load whose
    // full image is not ISO-visible. An append-only ISO rebuild preserves
    // that original sector verbatim. Emulated disk entries are different:
    // their entire floppy/HDD extent MUST be mapped and validated.
    for(const auto& entry:image.boot_entries)
        if(entry.media)
            need(!image.unbounded_boot_lbas.contains(entry.lba),
                 "emulated El Torito full disk extent is not ISO-visible");
    for(const auto& change:changes){auto p=edit_path(change.path);std::istringstream split(p);std::string name;Node* parent=image.root.get();
        std::vector<std::string> parts;while(std::getline(split,name,'/'))parts.push_back(name);
        for(std::size_t i=0;i<parts.size();++i){const bool last=i+1==parts.size();const auto key=upper(parts[i]);auto it=std::find_if(parent->children.begin(),parent->children.end(),[&](const auto& n){return upper(n->logical)==key;});
            if(last&&change.remove){if(it!=parent->children.end()){
                if(image.rr_rebuild) {
                    std::vector<const Node*> removed{it->get()};
                    for(std::size_t j=0;j<removed.size();++j) {
                        need(!removed[j]->rr_uneditable,
                             "Rock Ridge hard-linked or special entry cannot be deleted");
                        for(const auto& child:removed[j]->children)removed.push_back(child.get());
                    }
                }
                protect_boot(**it,image.boot_lbas);parent->children.erase(it);}break;}
            if(it==parent->children.end()){
                if(change.remove)break;
                auto n=std::make_unique<Node>();n->parent=parent;n->logical=parts[i];n->name=upper(parts[i]);n->directory=!last||change.directory;n->rr=image.rr_rebuild;n->record.resize(34,0);n->record[18]=126;n->record[19]=1;n->record[20]=1;
                // For new Joliet names, generate a deterministic short ISO alias when necessary.
                try {
                    n->identifier=identifier(parts[i],false,n->directory);
                    if(n->rr && 33+n->identifier.size()+1+36+5+parts[i].size()>255)
                        throw EditUnsupported("Rock Ridge needs a shorter primary alias");
                } catch(const EditUnsupported&) {
                    need(image.joliet || image.rr_rebuild,"name cannot be represented in ISO9660");
                    bool unique=false;
                    for(unsigned salt=0;salt<128 && !unique;++salt) {
                        n->name=iso_alias(parts[i],n->directory,salt);
                        n->identifier=identifier(n->name,false,n->directory);
                        unique=std::none_of(parent->children.begin(),parent->children.end(),
                            [&](const auto& child){return child->identifier==n->identifier;});
                    }
                    need(unique,"too many generated ISO alias collisions");
                }
                for(const auto& c:parent->children)
                    need(c->identifier!=n->identifier,"ISO alias collision");
                if(image.joliet)n->joliet_identifier=identifier(parts[i],true,n->directory);
                parent->children.push_back(std::move(n));it=std::prev(parent->children.end());
            }
            auto& n=**it;
            if(!last){need(n.directory,"parent is not a directory");parent=&n;continue;}
            need(n.directory==change.directory,"file/directory replacement is not supported");
            if(!n.directory){
                need(!n.rr_uneditable,"Rock Ridge hard-linked or special entry cannot be replaced");
                protect_boot(n,image.boot_lbas);need(std::filesystem::is_regular_file(std::filesystem::symlink_status(change.source)),"edit source must be a regular file");auto size=std::filesystem::file_size(change.source);need(size<0xffffffffull*block,"ISO file exceeds volume address space");need(!image.rr_rebuild || size<=0xfffff800ull,
                     "Rock Ridge multi-extent writing is not yet supported");
                n.size=size;n.sections.clear();n.source=change.source;}
        }
    }
    std::vector<Node*> all{image.root.get()},dirs{image.root.get()};
    for(std::size_t i=0;i<all.size();++i){for(auto& c:all[i]->children){all.push_back(c.get());if(c->directory)dirs.push_back(c.get());}need(all.size()<=200000&&dirs.size()<=65535,"ISO edit tree too large");}
    std::optional<GptGrowthPlan> gpt_growth;
    std::optional<MbrGrowthPlan> mbr_growth;
    if(hybrid_tail) {
        std::uint64_t required=0;
        for(auto* n:all)if(!n->source.empty()) {
            // Directory preflight must serialize exactly as many records
            // as the eventual Level-3 payload. Dummy LBAs are used only
            // for sizing; the original extent snapshot is already sealed.
            auto left=n->size;
            n->sections.clear();
            do {
                const auto bytes=static_cast<std::uint32_t>(
                    std::min(left,iso_max_section));
                n->sections.push_back({0,bytes});
                left-=bytes;
            } while(left);
            required+=(n->size+block-1)/block;
        }
        const unsigned views=image.joliet?2u:1u;
        std::array<std::uint64_t,2> table_bytes{};
        for(auto* d:dirs) {
            std::size_t max_directory=0;
            for(unsigned view=0;view<views;++view) {
                max_directory=std::max(max_directory,directory_data(*d,view).size());
                const auto id=d==image.root.get()?1u:view_id(*d,view).size();
                table_bytes[view]+=8+id+(id%2);
            }
            required+=views*(max_directory/block);
        }
        for(unsigned view=0;view<views;++view)
            required+=2*((table_bytes[view]+block-1)/block);
        if(required>hybrid_tail->limit-hybrid_tail->first) {
            if(image.gpt_hybrid) {
                gpt_growth=plan_gpt_growth(image,*hybrid_tail,required);
                hybrid_tail->limit=gpt_growth->logical_blocks;
            } else {
                mbr_growth=plan_mbr_growth(image,*hybrid_tail,required);
                hybrid_tail->limit=mbr_growth->logical_blocks;
            }
            hybrid_tail->first=image.size/block;
        }
    }
    EditTransaction tx(path);
    auto out=prepare_iso_stage(tx,path,image.file,image.size,progress);
    const auto next=write_iso_rebuild(image,out,all,dirs,hybrid_tail,
                                      gpt_growth,mbr_growth,progress);
    out.flush();need(bool(out),"ISO flush failed");out.close();image.file.close();
    verify_iso_rebuild(tx.output,image,changes,next,hybrid_tail,
                       gpt_growth,mbr_growth,progress);
    // The ordinary ISO writer appends data and regenerates PVD/Joliet trees.
    // It must never alter *any* original system-area, boot descriptor,
    // boot catalog or full boot-image byte, including emulated floppy/HDD
    // payloads. Only protected ranges in the original prefix are compared.
    OpticalEditGuard guard(image.size);
    if(!gpt_growth && !mbr_growth)guard.protect(0,16ull*block);
    for(const auto lba:image.boot_descriptor_lbas)
        guard.protect(std::uint64_t(lba)*block,block);
    for(const auto& [offset,length]:image.boot_regions)
        guard.protect(offset,length);
    for(const auto& [offset,length]:image.iso_auxiliary_regions)
        guard.protect(offset,length);
    if(hybrid_tail) {
        // Byte-exact check of EVERYTHING except the specifically planned
        // PVD/SVD fields and used zero tail. Old metadata, payloads,
        // MBR, GPT (including its backup), ESP and unused pad are immutable.
        auto writes=hybrid_tail->descriptor_fields;
        if(gpt_growth) {
            writes.emplace_back(gpt_growth->mbr_length_at,4);
            writes.emplace_back(512,512);
            writes.emplace_back(gpt_growth->old_backup,image.size-gpt_growth->old_backup);
        } else if(mbr_growth) {
            writes.emplace_back(mbr_growth->end_chs_at,3);
            writes.emplace_back(mbr_growth->length_at,4);
        } else writes.emplace_back(hybrid_tail->first*block,
                                   (next-hybrid_tail->first)*block);
        std::sort(writes.begin(),writes.end());
        std::uint64_t cursor=0;
        for(const auto& [at,bytes]:writes) {
            need(at>=cursor && at<=image.size && bytes<=image.size-at,
                 "overlapping hybrid write ranges");
            guard.protect(cursor,at-cursor);
            cursor=at+bytes;
        }
        guard.protect(cursor,image.size-cursor);
        if(gpt_growth || mbr_growth) {
            // All original bytes outside the explicitly authorized
            // metadata fields are protected, including every partition.
            guard.verify_appended(path,tx.output,progress);
        } else {
            for(const auto& [at,bytes]:image.hybrid_protected_regions)
                guard.protect(at,bytes);
            guard.verify(path,tx.output,progress);
        }
    } else guard.verify_appended(path,tx.output,progress);
    tx.commit(progress);
}
}
