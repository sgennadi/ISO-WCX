// Cross-platform read-only report regression, exercising the exact library
// that ConfigurePacker uses on Windows. No Total Commander or helper EXE.
#include "iso_wcx/image_report.hpp"
#include "iso_wcx/disc.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace fs=std::filesystem;

void need(bool ok,const char* reason) {
    if(!ok)throw std::runtime_error(reason);
}
void le32(std::vector<std::uint8_t>& b,std::size_t at,std::uint32_t n) {
    for(unsigned i=0;i<4;++i)b[at+i]=static_cast<std::uint8_t>(n>>(i*8));
}
std::vector<std::uint8_t> rec(std::uint32_t lba,std::uint32_t size,
                              std::uint8_t flags,const std::string& name) {
    const auto length=33+name.size()+(name.size()%2==0?1:0);
    std::vector<std::uint8_t> out(length,0);
    out[0]=static_cast<std::uint8_t>(length);
    le32(out,2,lba);le32(out,10,size);
    for(unsigned i=0;i<4;++i) {
        out[6+i]=static_cast<std::uint8_t>(lba>>(8*(3-i)));
        out[14+i]=static_cast<std::uint8_t>(size>>(8*(3-i)));
    }
    out[18]=126;out[19]=10;out[20]=23;
    out[21]=12;out[22]=34;out[23]=58;
    out[25]=flags;
    out[28]=1;out[31]=1;
    out[32]=static_cast<std::uint8_t>(name.size());
    std::memcpy(out.data()+33,name.data(),name.size());
    return out;
}
int main() {
    fs::path directory;
    try {
        constexpr std::size_t sector=2048;
        std::vector<std::uint8_t> bytes(32*sector,0);
        bytes[0]=0xeb; // Nonzero boot/system area (no actual payload export).
        const auto pvd=16*sector;
        bytes[pvd]=1;std::memcpy(bytes.data()+pvd+1,"CD001",5);
        bytes[pvd+6]=1;
        std::memcpy(bytes.data()+pvd+40,"SAFE_ISO9660",12);
        le32(bytes,pvd+80,32);
        bytes[pvd+128]=0;bytes[pvd+129]=8;
        const auto root=rec(20,sector,2,std::string(1,'\0'));
        std::copy(root.begin(),root.end(),bytes.begin()+static_cast<std::ptrdiff_t>(pvd+156));
        auto boot=17*sector;
        bytes[boot]=0;std::memcpy(bytes.data()+boot+1,"CD001",5);
        std::memcpy(bytes.data()+boot+7,"EL TORITO SPECIFICATION",23);
        bytes[boot+6]=1;le32(bytes,boot+71,25);
        const auto svd=18*sector;
        bytes[svd]=2;std::memcpy(bytes.data()+svd+1,"CD001",5);
        bytes[svd+6]=1;
        le32(bytes,svd+80,32);
        bytes[svd+128]=0;bytes[svd+129]=8;
        bytes[svd+88]='%';bytes[svd+89]='/';bytes[svd+90]='E';
        const auto joliet_root=rec(22,sector,2,std::string(1,'\0'));
        std::copy(joliet_root.begin(),joliet_root.end(),
                  bytes.begin()+static_cast<std::ptrdiff_t>(svd+156));
        const auto end=19*sector;
        bytes[end]=255;std::memcpy(bytes.data()+end+1,"CD001",5);
        bytes[end+6]=1;
        const auto catalog=25*sector;
        bytes[catalog]=1;bytes[catalog+30]=0x55;bytes[catalog+31]=0xaa;
        auto dotdot=rec(20,sector,2,std::string(1,'\1'));
        auto file=rec(21,5,0,"HELLO.TXT;1");
        std::size_t pos=20*sector;
        for(const auto& record:{root,dotdot,file}) {
            std::copy(record.begin(),record.end(),
                      bytes.begin()+static_cast<std::ptrdiff_t>(pos));
            pos+=record.size();
        }
        // A second, UTF-16BE Joliet tree matches real bootable images
        // with independent PVD and Joliet directory records.
        const auto unicode_name=[](std::u16string_view value) {
            std::string encoded;
            for(const auto codepoint:value) {
                encoded.push_back(static_cast<char>(codepoint>>8));
                encoded.push_back(static_cast<char>(codepoint&0xff));
            }
            return encoded;
        };
        const auto joliet_parent=rec(22,sector,2,std::string(1,'\1'));
        const auto joliet_hello=rec(21,5,0,unicode_name(u"HELLO.TXT;1"));
        const auto joliet_hebrew=rec(21,5,0,unicode_name(u"\u05E9\u05DC\u05D5\u05DD.TXT;1"));
        pos=22*sector;
        for(const auto& record:{joliet_root,joliet_parent,joliet_hello,joliet_hebrew}) {
            std::copy(record.begin(),record.end(),
                      bytes.begin()+static_cast<std::ptrdiff_t>(pos));
            pos+=record.size();
        }
        std::memcpy(bytes.data()+21*sector,"world",5);
        const auto stamp=std::chrono::steady_clock::now().time_since_epoch().count();
        directory=fs::temp_directory_path()/("iso-wcx-report-"+std::to_string(stamp));
        fs::create_directories(directory);
        const auto image=directory/fs::path(std::u8string(u8"test-\u05e9\u05dc\u05d5\u05dd.iso"));
        {
            std::ofstream out(image,std::ios::binary);
            need(bool(out),"Cannot create test image");
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        const auto boot_baseline=bytes;
        const auto report=iso_wcx::build_image_structure_report(image);
        need(report.find("IMAGE STRUCTURE REPORT")!=std::string::npos,"Report header missing");
        const auto utf8=u8"test-\u05e9\u05dc\u05d5\u05dd.iso";
        const std::u8string utf8_name(utf8);
        need(report.find(std::string(utf8_name.begin(),utf8_name.end()))!=std::string::npos,
             "Unicode filename lost");
        need(report.find("Detected filesystem / container:")!=std::string::npos,
             "Detected format missing");
        need(report.find("PVD Volume ID: SAFE_ISO9660")!=std::string::npos,
             "PVD label missing");
        need(report.find("System area (first 32 KiB) nonzero: yes")!=std::string::npos,
             "System area not detected");
        need(report.find("El Torito boot descriptor: yes")!=std::string::npos,
             "El Torito not detected");
        need(report.find("Joliet present: yes")!=std::string::npos,
             "Bootable ISO Joliet descriptor not detected");
        // Selected Joliet has the Hebrew name, while the PVD only carries
        // HELLO.TXT. Export both to expose cross-namespace divergence.
        need(report.find("SECONDARY ISO9660 PRIMARY NAMESPACE")!=std::string::npos,
             "Primary ISO namespace omitted from Joliet report");
        need(report.find("ISO9660 primary parser format: ISO 9660")!=std::string::npos,
             "Primary ISO namespace was not independently parsed");
        const auto selected=report.find("DIRECTORY TREE (selected by Total Commander");
        const auto secondary=report.find("SECONDARY ISO9660 PRIMARY NAMESPACE");
        need(selected!=std::string::npos && secondary>selected,
             "Selected and secondary tree sections not ordered");
        need(report.find("HELLO.TXT",secondary)!=std::string::npos,
             "Primary ISO namespace lost its file");
        const std::u8string hebrew_name=u8"\u05E9\u05DC\u05D5\u05DD.TXT";
        const std::string hebrew(hebrew_name.begin(),hebrew_name.end());
        need(report.substr(secondary).find(hebrew)==std::string::npos,
             "ISO primary tree incorrectly reused the Joliet namespace");

        const std::u8string expected_hebrew=u8"\u05E9\u05DC\u05D5\u05DD.TXT";
        need(report.find(std::string(expected_hebrew.begin(),expected_hebrew.end()))!=
                 std::string::npos,"Joliet Unicode file path missing");
        need(report.find("UDF VRS NSR02: not detected")!=std::string::npos,
             "Invalid UDF reporting");
        need(report.find("FILE\t5\t")!=std::string::npos &&
             report.find("\tHELLO.TXT\n")!=std::string::npos,
             "Complete file tree missing");
        need(report.find("Image modified: no")!=std::string::npos,
             "Read-only disclaimer missing");
        need(report.size()<100000,"Unexpected oversized report");
        {
            std::ifstream in(image,std::ios::binary);
            const std::vector<std::uint8_t> unchanged(
                (std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>{});
            need(unchanged==bytes,"Image changed during metadata report");
        }
        need(report.find("ISO trailer: none; PVD matches physical size")!=std::string::npos,
             "Matching PVD/physical size was not diagnosed");
        need(report.find("Protected HYBRID system area")!=std::string::npos,
             "Hybrid ISO writer refusal was not explained");
        // The diagnostic must distinguish a safe-looking zero pad from
        // unknown nonzero data, without altering a byte.
        bytes.resize(41*sector,0);
        {
            std::ofstream out(image,std::ios::binary|std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        const auto padded_report=iso_wcx::build_image_structure_report(image);
        need(padded_report.find("ISO trailer content: all zero")!=std::string::npos,
             "Zero-padded ISO layout was not diagnosed");
        bytes[32*sector]=0x5a;
        {
            std::ofstream out(image,std::ios::binary|std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        const auto nonzero_report=iso_wcx::build_image_structure_report(image);
        need(nonzero_report.find("ISO trailer content: NONZERO")!=std::string::npos,
             "Nonzero trailing partition/boot data was not diagnosed");
        // The field-report pattern has a second descriptor set after the
        // first terminator. Export it without overwriting the first PVD
        // size or presenting the extra set as a validated namespace.
        bytes[32*sector]=0;
        bytes[510]=0x55;bytes[511]=0xaa;bytes[450]=0x17;
        le32(bytes,454,64);le32(bytes,458,100);
        std::copy_n(bytes.begin()+16*sector,sector,bytes.begin()+32*sector);
        std::copy_n(bytes.begin()+18*sector,sector,bytes.begin()+33*sector);
        std::copy_n(bytes.begin()+19*sector,sector,bytes.begin()+34*sector);
        le32(bytes,32*sector+80,16);
        le32(bytes,33*sector+80,15);
        {
            std::ofstream out(image,std::ios::binary|std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        const auto additional=iso_wcx::build_image_structure_report(image);
        need(additional.find("MBR entry 1: type=0x17 start_512=64 count_512=100")!=std::string::npos,
             "Partition offset missing from report");
        need(additional.find("First ISO descriptor terminator LBA: 19")!=std::string::npos,
             "First descriptor terminator missing");
        need(additional.find("Additional ISO volume descriptors after first terminator: 2")!=std::string::npos,
             "Additional descriptor set not identified");
        need(additional.find("LBA 32 Type=1 Additional Primary Volume Descriptor")!=std::string::npos,
             "Second PVD omitted");
        need(additional.find("Possible descriptor-set base LBA (unverified): 16")!=std::string::npos,
             "Possible partition-relative base omitted");
        need(additional.find("PVD volume sectors: 32")!=std::string::npos,
             "Original PVD size overwritten");
        {
            std::ifstream in(image,std::ios::binary);
            const std::vector<std::uint8_t> unchanged(
                (std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>{});
            need(unchanged==bytes,"Additional descriptor report changed source");
        }
        need(additional.find("Offset-16 LBA 32: type=1 CD001=yes version=1")!=std::string::npos,
             "Secondary PVD raw signature omitted");
        need(additional.find("Offset-16 profile: descriptor/partition signature candidate only")!=std::string::npos,
             "Offset-16 candidate was not identified");
        need(additional.find("Offset-16 LBA 32 corresponding first-set volume end byte (exclusive)=65536 ends_match_as_recorded=yes")!=std::string::npos,
             "Equal primary volume ends not diagnosed");
        need(additional.find("Offset-16 LBA 33 corresponding first-set volume end byte (exclusive)=65536 ends_match_as_recorded=no")!=std::string::npos,
             "Different Joliet volume ends not diagnosed");
        // Recognize the Dell MBR type as a geometry candidate only.
        bytes[450]=0xcd;
        {
            std::ofstream out(image,std::ios::binary|std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        const auto dell=iso_wcx::build_image_structure_report(image);
        need(dell.find("MBR offset-16 ISO partition candidates: 1")!=std::string::npos,
             "0xCD offset partition was not recognized");
        need(dell.find("signature candidate only; full ownership proof not run")!=std::string::npos,
             "0xCD geometry must not claim write authorization");
        {
            std::ifstream in(image,std::ios::binary);
            const std::vector<std::uint8_t> unchanged(
                (std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>{});
            need(unchanged==bytes,"0xCD report changed source");
        }
        bytes[450]=0x17;
        // Model the case where a supplementary descriptor remains at
        // 33 and sector 32 is actually zero. The old field report alone
        // cannot prove that the real Dell ISO lacks its secondary PVD.
        // A missing secondary primary must not be silently accepted.
        std::fill_n(bytes.begin()+32*sector,sector,0);
        le32(bytes,33*sector+80,16);
        {
            std::ofstream out(image,std::ios::binary|std::ios::trunc);
            out.write(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<std::streamsize>(bytes.size()));
        }
        const auto incomplete=iso_wcx::build_image_structure_report(image);
        need(incomplete.find("Offset-16 LBA 32: type=0 CD001=no version=0 all_zero=yes")!=std::string::npos,
             "Missing secondary PVD not diagnosed");
        need(incomplete.find("Offset-16 profile: incomplete; valid secondary PVD at LBA 32 missing")!=std::string::npos,
             "Incomplete offset profile not explained");
        need(incomplete.find("native offset-16 edit route not established")!=std::string::npos,
             "Incomplete offset profile misleadingly advertised");
        need(incomplete.find("Offset-16 LBA 33 corresponding first-set volume end byte (exclusive)=65536 ends_match_as_recorded=yes")!=std::string::npos,
             "Matching Joliet ends must remain visible despite missing PVD");
        {
            std::ifstream in(image,std::ios::binary);
            const std::vector<std::uint8_t> unchanged(
                (std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>{});
            need(unchanged==bytes,"Incomplete descriptor report changed source");
        }
        // Independently listed 4096-byte boot file with a valid BIT
        // and matching separate GRUB2 address convention. The boot
        // bytes are inert; this tests diagnostics, not loader identity.
        auto boot_bytes=boot_baseline;
        const auto boot_at=26*sector;
        const auto add_boot_file=[&](std::size_t directory_at,const std::string& name) {
            auto at=directory_at;
            while(boot_bytes[at])at+=boot_bytes[at];
            const auto record=rec(26,2*sector,0,name);
            std::copy(record.begin(),record.end(),boot_bytes.begin()+static_cast<std::ptrdiff_t>(at));
        };
        add_boot_file(20*sector,"ISOLINUX.BIN;1");
        add_boot_file(22*sector,unicode_name(u"ISOLINUX.BIN;1"));
        boot_bytes[catalog+32]=0x88;
        boot_bytes[catalog+38]=4;
        le32(boot_bytes,catalog+40,26);
        boot_bytes[catalog+64]=0x91;
        boot_bytes[catalog+65]=0xef;
        boot_bytes[catalog+66]=1;
        boot_bytes[catalog+96]=0x88;
        boot_bytes[catalog+102]=4;
        le32(boot_bytes,catalog+104,30);
        std::uint32_t validation_sum=0;
        for(std::size_t i=0;i<32;i+=2)
            validation_sum+=std::uint32_t(boot_bytes[catalog+i]) |
                             (std::uint32_t(boot_bytes[catalog+i+1])<<8);
        const auto validation_checksum=static_cast<std::uint16_t>(0u-validation_sum);
        boot_bytes[catalog+28]=static_cast<std::uint8_t>(validation_checksum);
        boot_bytes[catalog+29]=static_cast<std::uint8_t>(validation_checksum>>8);
        boot_bytes[0]=0;boot_bytes[510]=0x55;boot_bytes[511]=0xaa;
        boot_bytes[450]=0xcd;le32(boot_bytes,454,64);le32(boot_bytes,458,56);
        boot_bytes[466]=0xef;le32(boot_bytes,470,120);le32(boot_bytes,474,8);
        le32(boot_bytes,boot_at+8,16);
        le32(boot_bytes,boot_at+12,26);
        le32(boot_bytes,boot_at+16,2*sector);
        le32(boot_bytes,boot_at+64,0xabcdef01u);
        le32(boot_bytes,boot_at+2548,26*4+5);
        le32(boot_bytes,boot_at+20,0xabcdef01u+26*4u+5u);
        const auto boot_report_path=directory/"boot-profile.iso";
        const auto inspect_boot=[&](const std::vector<std::uint8_t>& raw) {
            {
                std::ofstream out(boot_report_path,std::ios::binary|std::ios::trunc);
                out.write(reinterpret_cast<const char*>(raw.data()),
                          static_cast<std::streamsize>(raw.size()));
                need(bool(out),"Cannot write boot-profile fixture");
            }
            const auto diagnostic=iso_wcx::build_image_structure_report(boot_report_path);
            std::ifstream in(boot_report_path,std::ios::binary);
            const std::vector<std::uint8_t> unchanged(
                (std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>{});
            need(unchanged==raw,"Boot diagnostic changed source image");
            return diagnostic;
        };
        const auto valid_boot=inspect_boot(boot_bytes);
        const iso_wcx::Disc displayed(boot_report_path);
        const auto physical=iso_wcx::inspect_iso_namespace(boot_report_path,false,false,false);
        const auto matching_boot=[&](const auto& items) {
            return std::count_if(items.begin(),items.end(),[&](const auto& item) {
                return !item.directory && item.extents.size()==1 &&
                       item.extents[0].offset==boot_at;
            });
        };
        need(matching_boot(displayed.items())>=2 && matching_boot(physical.items)==1,
             "Virtual boot aliases must not masquerade as physical file records");
        need(valid_boot.find("MBR bootstrap bytes 0..439: all zero")!=std::string::npos,
             "Zero bootstrap not diagnosed");
        need(valid_boot.find("El Torito entry: platform=0x00 (BIOS)")!=std::string::npos &&
             valid_boot.find("El Torito entry: platform=0xEF (UEFI)")!=std::string::npos,
             "BIOS/UEFI entries not distinguished");
        need(valid_boot.find("Bootloader filename hint: ISOLINUX")!=std::string::npos,
             "ISOLINUX filename hint missing");
        need(valid_boot.find("Boot Info Table validation: matching addresses, length and checksum")!=std::string::npos,
             "Valid BIT not diagnosed");
        need(valid_boot.find("GRUB2 boot address field: matches boot-image LBA convention (hint)")!=std::string::npos,
             "GRUB2 address convention missing");
        need(valid_boot.find("EFI partition reference: matching MBR start (geometry only)")!=std::string::npos,
             "Hidden EFI partition reference missing");
        auto damaged=boot_bytes;damaged[boot_at+64]^=1;
        need(inspect_boot(damaged).find("Boot Info Table validation: checksum mismatch")!=std::string::npos,
             "BIT checksum corruption not diagnosed");
        // A second actual file at the same boot extent is ambiguous
        // even though the virtual boot aliases are filtered.
        damaged=boot_bytes;
        auto alias_pos=22*sector;
        while(damaged[alias_pos])alias_pos+=damaged[alias_pos];
        const auto alias=rec(26,2*sector,0,unicode_name(u"BOOT-ALIAS.BIN;1"));
        std::copy(alias.begin(),alias.end(),damaged.begin()+static_cast<std::ptrdiff_t>(alias_pos));
        const auto ambiguous=inspect_boot(damaged);
        need(ambiguous.find("Boot image ISO file: ambiguous ownership")!=std::string::npos &&
             ambiguous.find("Boot Info Table candidate:")==std::string::npos,
             "Real shared boot ownership must remain unverified");
        damaged=boot_bytes;le32(damaged,boot_at+12,27);
        need(inspect_boot(damaged).find("Boot Info Table validation: address mismatch")!=std::string::npos,
             "BIT address corruption not diagnosed");
        damaged=boot_bytes;damaged[catalog+66]=0xff;
        need(inspect_boot(damaged).find("El Torito entry traversal: section exceeds catalog sector")!=std::string::npos,
             "Oversized catalog section not diagnosed");
        damaged=boot_bytes;damaged[catalog+28]^=1;
        const auto bad_catalog=inspect_boot(damaged);
        need(bad_catalog.find("El Torito catalog validation: invalid or non-standard")!=std::string::npos &&
             bad_catalog.find("EL TORITO BOOT ENTRIES (READ ONLY)")==std::string::npos,
             "Invalid validation entry must not authorize catalog traversal");
        fs::remove_all(directory);
        std::cout<<"PASS: read-only UTF-8 ISO image structure, boot and tree metadata\n";
        return 0;
    }catch(const std::exception& e) {
        std::cerr<<"Image structure export regression: "<<e.what()<<'\n';
        if(!directory.empty()) {
            std::error_code ignored;
            fs::remove_all(directory,ignored);
        }
        return 1;
    }
}
