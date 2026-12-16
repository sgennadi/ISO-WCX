// Read-only Image Structure report embedded in the WCX DLL.
// The archive parser is the single authority for filesystem entries.
// Optical metadata is probed only in byte-aligned 2048-sector ISO/UDF files;
// other image formats are described without guessing their raw layout.
#include "iso_wcx/image_report.hpp"
#include "iso_wcx/boot_profile_sha256.hpp"
#include "iso_wcx/disc.hpp"
#include "iso_wcx/udf_edit_inspection.hpp"
#ifdef _WIN32
#include "iso_wcx/wim_index_report.hpp"
#include "iso_wcx/wim_resource_audit.hpp"
#include "iso_wcx/wim_parts.hpp"
#include <sstream>
#endif

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace iso_wcx {
namespace {
constexpr std::uint64_t sector_size=2048u;
constexpr std::size_t maximum_report_bytes=64u*1024u*1024u;
constexpr std::uint64_t first_descriptors=16, last_descriptors=64;
using Sector=std::array<std::uint8_t,2048>;

std::string safe_text(std::string_view raw) {
    std::string result;
    result.reserve(raw.size());
    constexpr char hex[]="0123456789ABCDEF";
    for(const unsigned char c:raw) {
        if(c=='\n')result+="\\n";
        else if(c=='\r')result+="\\r";
        else if(c=='\t')result+="\\t";
        else if(c<32 || c==127) {
            result+="\\x";
            result+=hex[c>>4];
            result+=hex[c&15];
        }else result+=static_cast<char>(c);
    }
    return result;
}
std::string filename_utf8(const std::filesystem::path& image) {
    const auto name=image.filename().u8string();
    return std::string(name.begin(),name.end());
}
std::uint16_t le16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>(
        data[0] | (std::uint16_t(data[1])<<8));
}
std::uint32_t le32(const std::uint8_t* data) {
    return std::uint32_t(data[0]) |
           (std::uint32_t(data[1])<<8) |
           (std::uint32_t(data[2])<<16) |
           (std::uint32_t(data[3])<<24);
}
std::uint32_t be32(const std::uint8_t* data) {
    return (std::uint32_t(data[0])<<24) |
           (std::uint32_t(data[1])<<16) |
           (std::uint32_t(data[2])<<8) | std::uint32_t(data[3]);
}
class Report {
public:
    void append(std::string_view line) {
        if(truncated_)return;
        if(line.size()>=maximum_report_bytes ||
           text_.size()>maximum_report_bytes-line.size()-1) {
            truncated_=true;return;
        }
        text_.append(line);
        text_.push_back('\n');
    }
    void append_kv(std::string_view name,std::string_view value) {
        std::string line(name);
        line.append(": ").append(value);
        append(line);
    }
    std::string finish() {
        if(truncated_)text_+="[TRUNCATED: 64 MiB report size limit]\n";
        return std::move(text_);
    }
    bool truncated() const noexcept {return truncated_;}
private:
    std::string text_;
    bool truncated_=false;
};
template<std::size_t N>
bool read_at(std::ifstream& input,std::uint64_t file_bytes,
             std::uint64_t offset,std::array<std::uint8_t,N>& sector) {
    if(offset>file_bytes || file_bytes-offset<sector.size() ||
       offset>std::uint64_t(std::numeric_limits<std::streamoff>::max()))
        return false;
    input.clear();
    input.seekg(static_cast<std::streamoff>(offset),std::ios::beg);
    if(!input)return false;
    input.read(reinterpret_cast<char*>(sector.data()),
               static_cast<std::streamsize>(sector.size()));
    return bool(input);
}
bool has_disc_signature(const Sector& data) {
    return data[6]==1 &&
           std::equal(data.begin()+1,data.begin()+6,
                      std::string_view("CD001").begin());
}
bool boot_catalog_valid(const Sector& data) {
    if(data[0]!=1 || data[30]!=0x55 || data[31]!=0xaa)return false;
    std::uint32_t sum=0;
    for(std::size_t i=0;i<32;i+=2)
        sum+=le16(data.data()+i);
    return (sum&0xffffu)==0;
}
// The catalog's platform and load count alone do not prove the full
// boot resource. Associate it with an independently listed physical
// file or MBR ESP; never infer a complete file from initial load size.
struct BootPartitionProbe {
    unsigned type{};
    std::uint64_t at{},bytes{};
};
std::string hex_byte(unsigned value) {
    constexpr char digits[]="0123456789ABCDEF";
    std::string result="0x";
    result+=digits[(value>>4)&15];result+=digits[value&15];
    return result;
}
std::string platform_label(unsigned value) {
    if(value==0)return "BIOS";
    if(value==0xef)return "UEFI";
    if(value==1)return "PowerPC";
    if(value==2)return "Mac";
    return "unknown";
}
// Published boot information conventions, not borrowed implementation.
// genisoimage(1): El Torito Boot Information Table;
// xorriso(1): boot_info_table / grub2_boot_info.
// Only a matching, independently bounded file can validate a BIT.
// All reads are diagnostic; a match does NOT authorize remastering.
void probe_boot_image(Report& report,std::ifstream& input,std::uint64_t size,
        const std::vector<Item>& files,const std::vector<BootPartitionProbe>& partitions,
        std::uint32_t lba,unsigned platform,unsigned media,std::uint16_t load_count,
        std::uint32_t pvd_lba) {
    const auto at=std::uint64_t(lba)*sector_size;
    const auto initial_bytes=std::uint64_t(load_count)*512u;
    const bool valid=lba && at<size && initial_bytes<=size-at;
    report.append("El Torito entry: platform="+hex_byte(platform)+" ("+
        platform_label(platform)+") media="+std::to_string(media)+
        " load_512="+std::to_string(load_count)+" image_lba="+std::to_string(lba)+
        " initial_extent_in_image="+(valid?"yes":"no"));
    if(!valid)return;
    const Item* file=nullptr;
    unsigned matches=0;
    for(const auto& item:files) {
        if(item.directory || !item.size || item.extents.size()!=1 ||
           item.extents[0].sparse || item.extents[0].offset!=at ||
           item.extents[0].length!=item.size || !item.inline_data.empty() ||
           !item.direct_source.empty() || item.size>size-at)continue;
        ++matches;file=&item;
    }
    if(matches==1) {
        report.append_kv("Boot image ISO file",safe_text(file->path));
        report.append_kv("Boot image file bytes",std::to_string(file->size));
        std::string name=file->path;
        std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){
            return static_cast<char>(c>='A' && c<='Z'?c+32:c);
        });
        if(name=="isolinux.bin" || name.ends_with("/isolinux.bin"))
            report.append_kv("Bootloader filename hint","ISOLINUX (not executable identity)");
        else if(name=="eltorito.img" || name.ends_with("/eltorito.img") ||
                name.find("/grub/")!=std::string::npos ||
                name.find("/grub2/")!=std::string::npos)
            report.append_kv("Bootloader filename hint","GRUB family (not executable identity)");
    } else report.append_kv("Boot image ISO file",
        matches?"ambiguous ownership":"not independently listed");
    unsigned esp_matches=0;
    for(const auto& partition:partitions) {
        if(partition.type!=0xef || partition.at!=at)continue;
        ++esp_matches;
        report.append("Boot image MBR ESP: start_byte="+std::to_string(partition.at)+
                      " bytes="+std::to_string(partition.bytes)+
                      " initial_load_within_partition="+
                      (initial_bytes<=partition.bytes?"yes":"no"));
    }
    if(esp_matches==1 && platform==0xef && !media)
        report.append_kv("EFI partition reference","matching MBR start (geometry only)");
    if(platform!=0 || media || matches!=1 || file->size<64 ||
       file->size>std::numeric_limits<std::uint32_t>::max())return;
    std::array<std::uint8_t,64> header{};
    if(!read_at(input,size,at,header))return;
    const auto recorded_pvd=le32(header.data()+8);
    const auto recorded_lba=le32(header.data()+12);
    const auto recorded_size=le32(header.data()+16);
    const auto recorded_sum=le32(header.data()+20);
    const bool reserved_zero=std::all_of(header.begin()+24,header.begin()+64,
                                        [](auto b){return b==0;});
    // Do not interpret arbitrary machine code as a BIT merely because
    // it has nonzero data in the header. Require plausible exact fields.
    const bool candidate=reserved_zero && recorded_size==file->size &&
        (recorded_pvd==pvd_lba || recorded_lba==lba);
    if(candidate) {
        report.append("Boot Info Table candidate: pvd_lba="+std::to_string(recorded_pvd)+
            " image_lba="+std::to_string(recorded_lba)+
            " file_bytes="+std::to_string(recorded_size)+
            " checksum="+std::to_string(recorded_sum));
        if(recorded_pvd!=pvd_lba || recorded_lba!=lba)
            report.append_kv("Boot Info Table validation","address mismatch");
        else if(file->size>64ull*1024*1024)
            report.append_kv("Boot Info Table validation","checksum not scanned (diagnostic 64 MiB limit)");
        else {
            // Sum unsigned little-endian words starting at byte 64.
            // A final partial word is zero-padded, without reading into
            // the next filesystem extent. Buffer size is independent of file size.
            std::vector<std::uint8_t> buffer(64u*1024u);
            std::uint64_t left=file->size-64;
            std::uint32_t checksum=0;
            input.clear();input.seekg(static_cast<std::streamoff>(at+64));
            bool ok=bool(input);
            while(ok && left) {
                const auto amount=static_cast<std::size_t>(std::min<std::uint64_t>(left,buffer.size()));
                const auto padded=(amount+3u)/4u*4u;
                std::fill(buffer.begin(),buffer.begin()+static_cast<std::ptrdiff_t>(padded),0);
                input.read(reinterpret_cast<char*>(buffer.data()),static_cast<std::streamsize>(amount));
                ok=bool(input);
                if(!ok)break;
                for(std::size_t i=0;i<padded;i+=4)checksum+=le32(buffer.data()+i);
                left-=amount;
            }
            report.append_kv("Boot Info Table validation",
                !ok?"unreadable":checksum==recorded_sum?"matching addresses, length and checksum":
                                                       "checksum mismatch");
        }
    } else report.append_kv("Boot Info Table validation","not established");
    // GRUB2's separate absolute boot-image address convention uses
    // a 64-bit field in the second optical sector. A matching number
    // is a layout hint, not proof of trusted executable identity.
    std::array<std::uint8_t,8> grub_address{};
    if(file->size>=2556 && read_at(input,size,at+2548,grub_address)) {
        const auto field=std::uint64_t(le32(grub_address.data())) |
                         (std::uint64_t(le32(grub_address.data()+4))<<32);
        report.append_kv("GRUB2 boot address field",
            field==std::uint64_t(lba)*4u+5u?"matches boot-image LBA convention (hint)":
                                             "not established");
    }
}

void probe_boot_entries(Report& report,std::ifstream& input,std::uint64_t size,
        const Sector& catalog,const std::vector<Item>& files,
        const std::vector<BootPartitionProbe>& partitions,std::uint32_t pvd_lba) {
    report.append("EL TORITO BOOT ENTRIES (READ ONLY)");
    const auto inspect_entry=[&](std::size_t pos,unsigned platform) {
        if(catalog[pos]==0)return true; // inactive
        if(catalog[pos]!=0x88 || catalog[pos+1]>4)return false;
        probe_boot_image(report,input,size,files,partitions,
            le32(catalog.data()+pos+8),platform,catalog[pos+1],
            le16(catalog.data()+pos+6),pvd_lba);
        return true;
    };
    if(!inspect_entry(32,catalog[1])) {
        report.append_kv("El Torito entry traversal","unsupported initial entry");
        return;
    }
    std::size_t pos=64;
    while(pos<catalog.size() && catalog[pos]) {
        const auto kind=catalog[pos],platform=catalog[pos+1];
        if(kind!=0x90 && kind!=0x91) {
            report.append_kv("El Torito entry traversal","unsupported section or extension");
            return;
        }
        const auto count=le16(catalog.data()+pos+2);
        pos+=32;
        if(count>(catalog.size()-pos)/32u) {
            report.append_kv("El Torito entry traversal","section exceeds catalog sector");
            return;
        }
        for(unsigned i=0;i<count;++i,pos+=32) {
            if(!inspect_entry(pos,platform)) {
                report.append_kv("El Torito entry traversal","unsupported section entry");
                return;
            }
        }
        if(kind==0x91)break;
    }
    report.append_kv("El Torito entry traversal","complete within first catalog sector");
}
std::string pvd_volume_id(const Sector& data) {
    const std::string raw(reinterpret_cast<const char*>(data.data()+40),32);
    const auto last=raw.find_last_not_of(' ');
    return safe_text(last==std::string::npos?
                     std::string_view{}:
                     std::string_view(raw).substr(0,last+1));
}
struct OpticalProbeInfo {
    bool iso_primary=false;
    bool joliet=false;
    bool udf_signature=false;
    bool boot_descriptor=false;
    bool hybrid_system_area=false;
    bool additional_descriptor_set=false;
    bool offset16_descriptor_candidate=false;
};
OpticalProbeInfo probe_optical(Report& report,
        const std::filesystem::path& image,std::uint64_t size) {
    const auto extension=image.extension().wstring();
    std::wstring ext(extension);
    std::transform(ext.begin(),ext.end(),ext.begin(),[](wchar_t c){
        return (c>=L'A'&&c<=L'Z')?wchar_t(c+32):c;
    });
    if(ext!=L".iso" && ext!=L".udf"){
        report.append("Raw ISO9660/UDF sector probe: not applicable to this container");
        return {};
    }
    std::ifstream input(image,std::ios::binary);
    if(!input)throw std::runtime_error("cannot open image for read-only metadata probe");
    Sector block{};
    bool nonzero=false,nonzero_after_mbr=false;
    std::uint64_t checked=0;
    for(std::uint64_t offset=0;offset<32768u && offset<size;
        offset+=sector_size) {
        if(!read_at(input,size,offset,block))break;
        checked+=sector_size;
        if(std::any_of(block.begin(),block.end(),
                       [](std::uint8_t c){return c!=0;}))
            nonzero=true;
        const auto start=offset==0?512u:0u;
        if(std::any_of(block.begin()+start,block.end(),[](auto b){return b!=0;}))
            nonzero_after_mbr=true;
    }
    report.append_kv("System area (first 32 KiB) nonzero",
                     checked==32768u?(nonzero?"yes":"no"):"unknown");
    report.append_kv("2048-byte alignment",
                     size%sector_size==0?"yes":"no");
    unsigned offset16_mbr_candidates=0;
    bool gpt_signature=false;
    std::uint64_t offset16_mbr_end=0;
    std::vector<BootPartitionProbe> partitions;
    bool mbr_bootstrap_nonzero=false,recognized_grub2=false;
    if(nonzero && read_at(input,size,0,block)) {
        report.append("HYBRID SYSTEM AREA (read-only signature/geometry probe)");
        const bool mbr=block[510]==0x55 && block[511]==0xaa;
        report.append_kv("MBR signature",mbr?"present":"not detected");
        mbr_bootstrap_nonzero=std::any_of(block.begin(),block.begin()+440,
                                         [](auto b){return b!=0;});
        report.append_kv("MBR bootstrap bytes 0..439",
                         mbr_bootstrap_nonzero?"nonzero (identity not established)":"all zero");
        if(mbr_bootstrap_nonzero) {
            const auto digest=boot_profile::sha256(
                std::span<const std::uint8_t>(block.data(),boot_profile::grub2_mbr_code_bytes));
            report.append_kv("MBR bootstrap prefix 0..431 SHA256",boot_profile::hex(digest));
            recognized_grub2=digest==boot_profile::grub2_ubuntu_212;
            report.append_kv("GRUB2 MBR code profile",
                recognized_grub2?
                    "recognized template (not write authorization)":"unrecognized");
            report.append_kv("MBR GRUB2 candidate sector pointer",
                std::to_string(std::uint64_t(le32(block.data()+432)) |
                    (std::uint64_t(le32(block.data()+436))<<32)));
        }
        report.append_kv("System area beyond MBR sector",
                         checked!=32768u?"incomplete":nonzero_after_mbr?"nonzero":"all zero");
        gpt_signature=std::string_view(
            reinterpret_cast<const char*>(block.data()+512),8)=="EFI PART";
        report.append_kv("GPT header signature at byte 512",
            gpt_signature?"present (not CRC-validated)":"not detected");
        if(mbr) {
            constexpr char hex[]="0123456789ABCDEF";
            for(unsigned i=0;i<4;++i) {
                const auto at=446u+i*16u;
                const auto type=block[at+4];
                const auto start=std::uint64_t(le32(block.data()+at+8));
                const auto count=std::uint64_t(le32(block.data()+at+12));
                if(!type && !start && !count)continue;
                if((type==0x17 || type==0x83 || type==0xcd) && start==64 &&
                   count && start<size/512u && count<=size/512u-start) {
                    ++offset16_mbr_candidates;
                    offset16_mbr_end=(start+count)*512u;
                }
                if(type && count && start<size/512u && count<=size/512u-start)
                    partitions.push_back({type,start*512u,count*512u});
                std::string type_hex="0x";
                type_hex+=hex[type>>4];type_hex+=hex[type&15];
                report.append("MBR entry "+std::to_string(i+1)+
                    ": type="+type_hex+" start_512="+std::to_string(start)+
                    " count_512="+std::to_string(count)+
                    " start_byte="+std::to_string(start*512u)+
                    " end_byte_exclusive="+std::to_string((start+count)*512u)+
                    " in_image="+((count && start<size/512u && count<=size/512u-start)?
                                  "yes":"no"));
                const auto triplet=[&](std::size_t p) {
                    return hex_byte(block[p])+":"+hex_byte(block[p+1])+":"+hex_byte(block[p+2]);
                };
                report.append("MBR entry "+std::to_string(i+1)+" CHS: status="+
                    hex_byte(block[at])+" start="+triplet(at+1)+" end="+triplet(at+5));
            }
        }
    }
    report.append("VOLUME DESCRIPTORS (2048-byte sectors 16..63)");
    bool pvd=false,joliet=false,el_torito=false,nsr02=false,nsr03=false;
    std::uint32_t boot_catalog=0,declared_sectors=0,pvd_lba=0;
    std::uint32_t first_joliet_sectors=0;
    std::uint64_t first_terminator=0;
    unsigned additional_descriptors=0;
    for(std::uint64_t lba=first_descriptors;lba<last_descriptors;++lba){
        if(!read_at(input,size,lba*sector_size,block))break;
        const auto udf_id=std::string_view(
            reinterpret_cast<const char*>(block.data()+1),5);
        if(udf_id=="NSR02")nsr02=true;
        if(udf_id=="NSR03")nsr03=true;
        if(!has_disc_signature(block))continue;
        const auto type=block[0];
        if(first_terminator && (type==1 || type==2)) {
            ++additional_descriptors;
            report.append("Additional volume descriptor after first terminator: LBA "+
                          std::to_string(lba));
        }
        if(type==1 && !pvd) {
            pvd=true;
            pvd_lba=static_cast<std::uint32_t>(lba);
            report.append("LBA "+std::to_string(lba)+" Type=1 Primary Volume Descriptor");
            report.append_kv("PVD Volume ID",pvd_volume_id(block));
            declared_sectors=le32(block.data()+80);
            report.append_kv("PVD volume sectors",std::to_string(declared_sectors));
            report.append_kv("PVD logical block bytes",std::to_string(le16(block.data()+128)));
            report.append_kv("PVD sectors match physical ISO",
                             le32(block.data()+80)==size/sector_size?"yes":"no");
        }else if(type==1) {
            report.append("LBA "+std::to_string(lba)+" Type=1 Additional Primary Volume Descriptor");
            report.append_kv("Additional PVD volume sectors",std::to_string(le32(block.data()+80)));
            report.append_kv("Additional PVD root LBA (as recorded)",std::to_string(le32(block.data()+158)));
            if(lba>=32)report.append_kv("Possible descriptor-set base LBA (unverified)",std::to_string(lba-16));
        }else if(type==2 && block[88]=='%' && block[89]=='/' &&
                 (block[90]=='@'||block[90]=='C'||block[90]=='E')) {
            if(!first_terminator && !joliet)
                first_joliet_sectors=le32(block.data()+80);
            joliet=true;
            report.append("LBA "+std::to_string(lba)+" Type=2 Joliet (UCS-2)");
            report.append_kv("Joliet volume sectors",std::to_string(le32(block.data()+80)));
            report.append_kv("Joliet root LBA (as recorded)",std::to_string(le32(block.data()+158)));
        }else if(type==0 && !el_torito &&
                 std::string_view(reinterpret_cast<const char*>(block.data()+7),23)==
                     "EL TORITO SPECIFICATION") {
            el_torito=true;
            boot_catalog=le32(block.data()+71);
            report.append("LBA "+std::to_string(lba)+" Type=0 El Torito boot descriptor");
            report.append_kv("El Torito boot catalog LBA",std::to_string(boot_catalog));
        }else if(type==255){
            if(!first_terminator)first_terminator=lba;
            report.append("LBA "+std::to_string(lba)+" Type=255 Terminator");
        }
    }
    if(first_terminator)
        report.append_kv("First ISO descriptor terminator LBA",std::to_string(first_terminator));
    report.append_kv("Additional ISO volume descriptors after first terminator",
                     std::to_string(additional_descriptors));
    bool offset16_descriptor_candidate=false;
    if(additional_descriptors && nonzero) {
        report.append("PARTITION-OFFSET DESCRIPTOR GEOMETRY (READ ONLY)");
        report.append_kv("MBR offset-16 ISO partition candidates",
                         std::to_string(offset16_mbr_candidates));
        if(offset16_mbr_candidates==1)
            report.append_kv("Candidate MBR partition end byte (exclusive)",
                             std::to_string(offset16_mbr_end));
        bool second_pvd=false,second_joliet=false,second_end=false;
        for(std::uint64_t lba=32;lba<=34;++lba) {
            const auto label="Offset-16 LBA "+std::to_string(lba);
            if(!read_at(input,size,lba*sector_size,block)) {
                report.append_kv(label,"outside image or unreadable");
                continue;
            }
            const bool signature=std::equal(block.begin()+1,block.begin()+6,
                                             std::string_view("CD001").begin());
            const bool valid=has_disc_signature(block);
            report.append(label+": type="+std::to_string(block[0])+
                " CD001="+(signature?"yes":"no")+
                " version="+std::to_string(block[6])+
                " all_zero="+(std::all_of(block.begin(),block.end(),
                    [](auto b){return b==0;})?"yes":"no"));
            if(lba==32)second_pvd=valid && block[0]==1;
            if(lba==33)second_joliet=valid && block[0]==2 &&
                block[88]=='%' && block[89]=='/' &&
                (block[90]=='@'||block[90]=='C'||block[90]=='E');
            if(lba==(joliet?34u:33u))second_end=valid && block[0]==255;
            if(valid && (block[0]==1 || block[0]==2)) {
                const auto sectors=std::uint64_t(le32(block.data()+80));
                const auto root=std::uint64_t(le32(block.data()+158));
                const auto end=(16u+sectors)*sector_size;
                const auto root_at=(16u+root)*sector_size;
                const auto absolute_sectors=block[0]==1?declared_sectors:first_joliet_sectors;
                // Equal numerical ends are evidence of a relative-address
                // convention, not proof of directory or partition ownership.
                if(absolute_sectors)
                    report.append(label+" corresponding first-set volume end byte (exclusive)="+
                        std::to_string(std::uint64_t(absolute_sectors)*sector_size)+
                        " ends_match_as_recorded="+
                        (16u+sectors==absolute_sectors?"yes":"no"));
                report.append(label+" relative volume sectors="+std::to_string(sectors)+
                    " absolute end byte (exclusive)="+std::to_string(end)+
                    " absolute root byte="+std::to_string(root_at)+
                    " mirrored volume size="+
                    (sectors==be32(block.data()+84)?"yes":"no")+
                    " mirrored root LBA="+
                    (root==be32(block.data()+162)?"yes":"no")+
                    " within candidate partition="+
                    (offset16_mbr_candidates==1 && end<=offset16_mbr_end?"yes":"no"));
            }
        }
        offset16_descriptor_candidate=!gpt_signature &&
            offset16_mbr_candidates==1 && second_pvd &&
            (!joliet || second_joliet) && second_end &&
            additional_descriptors==(joliet?2u:1u);
        if(!second_pvd)
            report.append("Offset-16 profile: incomplete; valid secondary PVD at LBA 32 missing");
        else if(!offset16_descriptor_candidate)
            report.append("Offset-16 profile: descriptor/partition signatures do not match the native writer profile");
        else
            report.append("Offset-16 profile: descriptor/partition signature candidate only; full ownership proof not run");
        if(offset16_descriptor_candidate)
            report.append("- Additional hybrid descriptor set: use the native four-view partition-offset editor; "
                          "relocation and namespace edits are conditional on complete ownership and boot validation.");
        else
            report.append("- Additional hybrid descriptor set: native offset-16 edit route not established; preserve image.");
    }
    report.append_kv("ISO9660 PVD present",pvd?"yes":"no");
    report.append_kv("Joliet present",joliet?"yes":"no");
    report.append_kv("El Torito boot descriptor",el_torito?"yes":"no");
    report.append_kv("UDF VRS NSR02",nsr02?"detected":"not detected");
    report.append_kv("UDF VRS NSR03",nsr03?"detected":"not detected");
    // This is a read-only preflight hint, not permission to rewrite the ISO.
    // A common editing failure is a PVD smaller than the physical ISO.
    const auto physical_sectors=size/sector_size;
    if(pvd && declared_sectors>=18 && declared_sectors<physical_sectors &&
       size%sector_size==0) {
        const auto tail=(physical_sectors-declared_sectors)*sector_size;
        report.append_kv("Extra sectors beyond declared ISO volume",
                         std::to_string(physical_sectors-declared_sectors));
        constexpr std::uint64_t inspect_limit=256ull*1024*1024;
        if(tail>inspect_limit)
            report.append("ISO trailer: too large for the bounded writer (over 256 MiB)");
        else {
            input.clear();
            input.seekg(static_cast<std::streamoff>(
                std::uint64_t(declared_sectors)*sector_size));
            std::array<char,64*1024> chunk{};
            std::uint64_t left=tail;
            bool zero=true,read_ok=true;
            while(left) {
                const auto n=static_cast<std::streamsize>(
                    std::min<std::uint64_t>(left,chunk.size()));
                input.read(chunk.data(),n);
                if(!input) {read_ok=false;break;}
                if(std::any_of(chunk.data(),chunk.data()+n,
                               [](char ch){return ch!=0;})) {
                    zero=false;break;
                }
                left-=static_cast<std::uint64_t>(n);
            }
            report.append_kv("ISO trailer content",
                             !read_ok?"read error":zero?"all zero (candidate for native rebuild)":
                                                  "NONZERO (preserve; no plain ISO rebuild)");
        }
    }else if(pvd && declared_sectors==physical_sectors &&
             size%sector_size==0)
        report.append("ISO trailer: none; PVD matches physical size");
    else if(pvd)
        report.append("ISO trailer: unsupported declared/physical size layout");
    bool candidate_anchor=false;
    const std::uint64_t sectors=size/sector_size;
    if(sectors>256) {
        std::vector<std::uint64_t> positions{256,sectors-1,sectors-256};
        if(declared_sectors>256 && declared_sectors<=sectors) {
            positions.push_back(declared_sectors-1);
            positions.push_back(declared_sectors-256);
        }
        std::sort(positions.begin(),positions.end());
        positions.erase(std::unique(positions.begin(),positions.end()),positions.end());
        for(const auto lba:positions) {
            if(!read_at(input,size,lba*sector_size,block))continue;
            if(le16(block.data())==2 && le32(block.data()+12)==lba) {
                candidate_anchor=true;
                report.append("UDF candidate AVDP anchor at LBA "+std::to_string(lba));
            }
        }
    }
    report.append_kv("UDF anchor candidates",candidate_anchor?"detected":"not detected");
    if(el_torito && boot_catalog!=0 &&
       read_at(input,size,std::uint64_t(boot_catalog)*sector_size,block)) {
        const bool valid=boot_catalog_valid(block);
        report.append_kv("El Torito catalog validation",
                         valid?"checksum and signature OK":"invalid or non-standard");
        if(valid) {
            // The TC panel synthesizes boot.images entries. Those aliases
            // are not directory records and must not create false claims
            // of shared file ownership. Parse the actual ISO namespace.
            IsoNamespaceView actual;
            try {
                actual=inspect_iso_namespace(image,false,false,false);
            }catch(const std::exception&) {
                report.append_kv("Boot file namespace","unavailable; file ownership not established");
            }
            probe_boot_entries(report,input,size,block,actual.items,partitions,pvd_lba);
        }
    }
    if(offset16_descriptor_candidate && partitions.size()==2) {
        for(const auto& partition:partitions) {
            if(partition.type!=0xef || partition.at!=offset16_mbr_end)continue;
            const auto esp_end=partition.at+partition.bytes;
            const bool geometry=std::uint64_t(declared_sectors)*sector_size==esp_end &&
                std::uint64_t(first_joliet_sectors)*sector_size==partition.at &&
                partition.at%sector_size==0 && partition.bytes%sector_size==0;
            report.append_kv("Adjacent appended EFI partition",
                geometry?"Dell-style absolute PVD/Joliet ends (candidate only)":
                         "present; different volume geometry");
            report.append_kv("Appended EFI relocation system-area preflight",
                checked!=32768u || nonzero_after_mbr || (mbr_bootstrap_nonzero && !recognized_grub2)?
                    "unknown or incomplete system-area content requires additional proof":
                    recognized_grub2?"recognized GRUB2 template and zero reserved area; boot references still require validation":
                    "zero bootstrap and reserved area (not write authorization)");
        }
    }
    report.append("ISO-WCX EDIT ROUTE (preflight hint, not a write authorization)");
    if(!pvd && (nsr02||nsr03||candidate_anchor))
        report.append("- UDF-only: limited Type-1 native writer may be available after strict validation");
    else if(!pvd)
        report.append("- Unsupported optical layout or insufficient ISO9660 metadata for editing");
    else if(nonzero)
        report.append("- Protected HYBRID system area: ordinary ISO rebuild refused; use specialized boot-preserving writer");
    else if(nsr02||nsr03||candidate_anchor)
        report.append(el_torito?
            "- Bootable ISO/UDF Bridge: universal guarded UDF Type-1 writer may allow UDF-only F5/F7/Delete/resize if a UDF bitmap/table, FID, FE and complete boot ranges validate":
            "- ISO/UDF Bridge: guarded UDF Type-1 edits and exact-length payload replacement may work after validation");
    else
        report.append(el_torito?
            "- Plain ISO/Joliet + El Torito: rebuild may work if catalog/boot extents, names and trees validate":
            "- Plain ISO/Joliet: add/delete/replace via PackFilesW/DeleteFilesW may work after strict validation");
    report.append("- Final capability is decided by native writer; Rock Ridge/multi-extent or mismatched descriptors may still be refused");
    report.append("WRITE SAFETY (diagnostic only)");
    if(nonzero)report.append("- Nonzero system area: ISO directory rebuilding may be blocked");
    if(el_torito)report.append("- El Torito: boot catalog and boot image locations must be preserved");
    if(nsr02||nsr03||candidate_anchor)
        report.append("- UDF detected: modifying ISO9660 alone may damage UDF metadata");
    if(pvd && (nsr02||nsr03||candidate_anchor)) {
        report.append("- ISO/UDF Bridge: ISO-visible files and paths cannot be "
                      "added/deleted/resized without synchronized ISO/UDF metadata");
        report.append("- UDF-only paths: a native Type-1 writer may change UDF "
                      "metadata if the source free-space bitmap/table and allocation schema validate");
        if(el_torito)
            report.append("- Bootable ISO/UDF Bridge: all El Torito BIOS/UEFI "
                          "byte ranges and ISO namespace remain immutable; "
                          "unknown/unbounded ranges reject writes");
    }
    report.append("- This is NOT a write-permission check. Readability does not imply safe deletion");
    return {pvd,joliet,nsr02||nsr03||candidate_anchor,el_torito,nonzero,additional_descriptors!=0,offset16_descriptor_candidate};
}
// The extent positions exposed by the common Disc API refer to the decoder's
// backing stream. In a compressed image they are NOT necessarily byte offsets
// in the physical image on disk. Keep paths as the last column for easy grep.
void append_tree(Report& report,const std::vector<Item>& items) {
    report.append("TYPE\tSIZE_BYTES\tATTR_HEX\tEXTENTS\tSOURCE_OFFSET_BYTES\tPATH");
    constexpr char hex[]="0123456789ABCDEF";
    std::size_t listed=0;
    for(const auto& item:items) {
        if(report.truncated())break;
        std::string row=item.directory?"DIR":"FILE";
        row+='\t';
        row+=std::to_string(item.size);
        row+="\t0x";
        for(int shift=28;shift>=0;shift-=4)
            row+=hex[(item.attributes>>shift)&15];
        row+='\t';
        row+=std::to_string(item.extents.size());
        row+='\t';
        if(item.extents.size()==1 && !item.extents.front().sparse)
            row+=std::to_string(item.extents.front().offset);
        else if(!item.inline_data.empty())row+="INLINE";
        else if(item.chd_audio_track)row+="SYNTHESIZED";
        else row+="-";
        row+='\t';
        row+=safe_text(item.path);
        report.append(row);
        ++listed;
    }
    report.append("Directory entries emitted: "+std::to_string(listed));
    report.append("Offsets above refer to the image parser's logical backing "
                  "stream; compressed containers may not use physical offsets");
    report.append("EXTENT DETAILS (for multi-extent files; logical backing stream)");
    report.append("PATH\tEXTENT_INDEX\tOFFSET_BYTES\tLENGTH_BYTES\tSPARSE");
    for(const auto& item:items) {
        if(report.truncated())break;
        if(item.extents.size()<=1)continue;
        const auto path=safe_text(item.path);
        for(std::size_t i=0;i<item.extents.size();++i) {
            const auto& extent=item.extents[i];
            report.append(path+"\t"+std::to_string(i)+"\t"+
                          std::to_string(extent.offset)+"\t"+
                          std::to_string(extent.length)+"\t"+
                          (extent.sparse?"yes":"no"));
            if(report.truncated())break;
        }
    }
}

} // namespace

std::string build_image_structure_report(const std::filesystem::path& image){
    const auto bytes=std::filesystem::file_size(image);
    Disc disc(image); // Same parser and Unicode paths as Total Commander.
    Report report;
    report.append("ISO-WCX IMAGE STRUCTURE REPORT 1.0 (READ ONLY)");
    report.append_kv("Image filename",safe_text(filename_utf8(image)));
    report.append_kv("Image size bytes",std::to_string(bytes));
    report.append_kv("Detected filesystem / container",safe_text(disc.format()));
    report.append_kv("Files and directories listed",std::to_string(disc.items().size()));
    report.append("Image payloads copied: no");
    report.append("Image modified: no");
    report.append("");
#ifdef _WIN32
    // DISM /Get-WimInfo style summary for an explicitly exported report.
    // This is intentionally not called on normal TC directory open:
    // loading every WIM index merely to render metadata can be expensive.
    wim_detail::Header wim{};
    if(wim_detail::read_header(image,wim)) {
        report.append("WIM IMAGE INDEXES (native Windows Imaging API)");
        try {
            const auto summary=build_wim_index_summary(image);
            std::istringstream lines(summary);
            std::string line;
            while(std::getline(lines,line))report.append(line);
        }catch(const std::exception& ex) {
            report.append("WIM index summary unavailable: "+
                          safe_text(ex.what()));
        }
        report.append("");
        // Only explicit user-requested Export Image Structure invokes this
        // bounded research audit, never normal OpenArchive or F5. Most
        // production install.wim metadata is compressed and will correctly
        // report incomplete rather than imply that fast writes are safe.
        report.append("WIM RESOURCE SHA-1 AUDIT (READ ONLY)");
        const auto audit=wim_detail::audit_wim_resource_links(image);
        report.append_kv("Metadata SHA-1",
                         audit.metadata_verified?"verified":"not verified");
        report.append_kv("Normal file and ADS resource links",
                         audit.references_resolved?"resolved":"not verified");
        report.append_kv("File/ADS references",std::to_string(audit.referenced_hashes));
        report.append_kv("Plain resource digests checked",
                         std::to_string(audit.uncompressed_payloads_verified));
        report.append_kv("XPRESS metadata SHA-1 verified",
                         std::to_string(audit.compressed_metadata_verified));
        report.append_kv("XPRESS file/ADS SHA-1 verified",
                         std::to_string(audit.compressed_payloads_verified));
        report.append_kv("WIM compression chunk tables validated",
                         std::to_string(audit.chunk_tables_verified));
        report.append_kv("Unverified referenced resources",
                         std::to_string(audit.unverified_payloads));
        report.append_kv("Requires decompression",
                         audit.requires_decompression?"yes":"no");
        report.append_kv("Bounded audit result",
                         audit.limited_audit_complete?"passed":"incomplete/rejected");
        report.append_kv("Audit detail",safe_text(audit.reason));
        report.append("Fast WIM metadata writer: DISABLED");
        report.append("Full ACL, hardlink, XML and integrity validation: NOT IMPLEMENTED");
        report.append("");
    }
#endif
    const auto optical=probe_optical(report,image,bytes);
    if(disc.format()=="Rock Ridge") {
        report.append("");
        report.append("ROCK RIDGE EDIT PREFLIGHT (READ ONLY)");
        report.append_kv("RRIP/SUSP namespace","detected");
        if(optical.hybrid_system_area && optical.additional_descriptor_set &&
           !optical.offset16_descriptor_candidate) {
            report.append("- Additional descriptor geometry does not establish the supported offset-16 profile; F5/F7/Delete require further native writer support.");
        } else if(optical.hybrid_system_area && optical.additional_descriptor_set) {
            report.append("- Equal-size F5 / shrink / last-sector zero-padding growth: conditional "
                          "for the MBR partition-offset 16 profile; all namespaces, size-field ownership, "
                          "SUSP, path tables and boot ranges must agree");
            report.append("- F5 add/relocation, F7 and Delete: conditional four-view editor; "
                          "geometry alone never establishes write authorization");
        } else if(optical.hybrid_system_area && !optical.udf_signature) {
            report.append("- Existing regular files: exact-size F5 payload "
                          "replacement may be available after independent "
                          "extent and El Torito/MBR validation");
            report.append("- Add new files/F7/Delete/resize: conditional native RRIP hybrid "
                          "remastering may be available after strict paired-tree, "
                          "SUSP, partition, allocation and boot-range validation");
        } else if(!optical.udf_signature) {
            report.append("- Add new files/F7/Delete/resize: conditional RRIP "
                          "remastering after native metadata validation");
        } else {
            report.append("- ISO/UDF Bridge: use its separately validated synchronized "
                          "writer; readability is not write authorization");
        }
        report.append("- Never convert Rock Ridge names, PX/CE or POSIX "
                      "metadata to plain ISO9660 for a successful F5");
        report.append("- A successful edit still requires a separate boot test "
                      "on BIOS/UEFI or virtual firmware");
    }
    // ISO/UDF Bridge discs may be selected by the ISO namespace even
    // though the UDF Type-1 writer is the F5 metadata route. Include
    // the read-only UDF allocation report for both extensions/layouts.
    if(disc.format().rfind("UDF",0)==0 || optical.udf_signature) {
        report.append("");
        report.append("UDF NATIVE EDIT PREFLIGHT (READ ONLY)");
        const auto capability=inspect_udf_edit(image,optical.iso_primary);
        report.append_kv("Strict UDF Type-1 writer parser",
                         capability.parser_compatible?"compatible":"unsupported");
        if(capability.parser_compatible) {
            report.append_kv("Validated UDF free-space bitmap",
                             capability.allocation_bitmap?"present":"absent");
            report.append_kv("Validated UDF Unallocated Space Table",
                             capability.allocation_table?"present":"absent");
            const auto access=capability.partition_access_type;
            const auto description=access==1?" (read-only)":
                                   access==2?" (write-once)":
                                   access==3?" (rewritable)":
                                   access==4?" (overwritable)":
                                   access==0?" (pseudo-overwritable)":
                                             " (unknown)";
            report.append_kv("UDF partition access type",
                std::to_string(access)+description);
            report.append(capability.allocation_bitmap||
                          capability.allocation_table?
                "- New file/F7: allocator available, subject to free space, "
                "per-path checks and boot/ISO overlap verification":
                "- New file/F7: unavailable without a validated unallocated "
                "bitmap or Unallocated Space Table");
            if(!capability.reason.empty())
                report.append_kv("UDF allocation restriction",
                                 safe_text(capability.reason));
            report.append("- Delete/replace: may be available after per-file "
                          "and ISO/El Torito protected-range validation");
        } else {
            report.append_kv("UDF Type-1 restriction",
                             safe_text(capability.reason));
            report.append("- Native metadata edits remain disabled; "
                          "payload-only same-size replacement may still be eligible");
        }
        if(optical.iso_primary)
            report.append("- ISO/UDF Bridge: the ISO9660 namespace and "
                          "El Torito boot regions must pass an independent "
                          "byte-for-byte staged-image verification");
        report.append("- This is a diagnostic, NOT permission to modify the image");
    }
    report.append("");
    report.append("DIRECTORY TREE (selected by Total Commander; metadata only; UTF-8)");
    append_tree(report,disc.items());

    // UDF takes priority over ISO when both are present. Exporting only the
    // selected UDF tree would hide ISO-only entries (or the inverse) and
    // conceal precisely why safe deletion of a bootable bridge is blocked.
    // Joliet takes priority over the ISO9660 PVD in non-UDF optical images.
    const bool udf_selected=disc.format().rfind("UDF",0)==0;
    if(optical.iso_primary && (optical.joliet||udf_selected) &&
       disc.format()!="Rock Ridge" && !report.truncated()) {
        report.append("");
        report.append("SECONDARY ISO9660 PRIMARY NAMESPACE (independent parser)");
        try {
            const auto primary=inspect_iso_namespace(image,true);
            report.append_kv("ISO9660 primary parser format",safe_text(primary.format));
            report.append_kv("ISO9660 primary entries listed",
                             std::to_string(primary.items.size()));
            append_tree(report,primary.items);
        }catch(const std::exception& ex){
            report.append("ISO9660 primary namespace could not be read: "+
                          safe_text(ex.what()));
        }
    }
    if(optical.joliet && disc.format()=="Rock Ridge" && !report.truncated()) {
        report.append("");
        report.append("SECONDARY JOLIET NAMESPACE (independent parser, first descriptor set)");
        try {
            const auto alternative=inspect_iso_namespace(image,false,true);
            if(alternative.format!="Joliet")
                throw std::runtime_error("requested Joliet view was not selected");
            report.append_kv("Joliet parser format",safe_text(alternative.format));
            report.append_kv("Joliet entries listed",std::to_string(alternative.items.size()));
            append_tree(report,alternative.items);
        }catch(const std::exception& ex){
            report.append("Joliet namespace could not be read: "+safe_text(ex.what()));
        }
    }
    if(optical.joliet && udf_selected && !report.truncated()) {
        report.append("");
        report.append("SECONDARY JOLIET / ROCK RIDGE NAMESPACE "
                      "(independent ISO parser)");
        try {
            const auto alternative=inspect_iso_namespace(image,false);
            report.append_kv("ISO alternate parser format",safe_text(alternative.format));
            report.append_kv("ISO alternate entries listed",
                             std::to_string(alternative.items.size()));
            append_tree(report,alternative.items);
        }catch(const std::exception& ex){
            report.append("ISO alternate namespace could not be read: "+
                          safe_text(ex.what()));
        }
    }
    return report.finish();
}
} // namespace iso_wcx
