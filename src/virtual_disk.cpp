#include "iso_wcx/virtual_disk.hpp"
#include <utility>
#include "iso_wcx/vhdx_reader.hpp"
#include "iso_wcx/dynamic_vhd_reader.hpp"
#include "iso_wcx/imz_reader.hpp"

#include <algorithm>
#include <array>
#include <cwctype>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>


namespace iso_wcx {
namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
std::uint16_t le16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>(p[0] | (std::uint16_t(p[1])<<8));
}
std::uint32_t le32(const std::uint8_t* p) noexcept {
    return std::uint32_t(p[0]) | (std::uint32_t(p[1])<<8) |
           (std::uint32_t(p[2])<<16) | (std::uint32_t(p[3])<<24);
}
std::uint32_t be32(const std::uint8_t* p) noexcept {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
           (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}
std::uint64_t be64(const std::uint8_t* p) noexcept {
    return (std::uint64_t(be32(p)) << 32) | be32(p+4);
}
std::wstring lowercase(std::wstring value) {
    for (auto& c : value) c = static_cast<wchar_t>(std::towlower(c));
    return value;
}
struct VhdFooter {
    std::uint32_t disk_type{};
    std::uint64_t logical_size{};
};
struct HeaderedDisk {
    std::uint64_t offset{},bytes{};
    std::uint32_t sector_size{};
};
HeaderedDisk validate_headered_disk(
        std::uint64_t physical_length,std::uint64_t header_bytes,
        std::uint64_t advertised_data,std::uint64_t sector,
        std::uint64_t sectors_per_track,std::uint64_t heads,
        std::uint64_t cylinders) {
    require(header_bytes>=32 && header_bytes<=1024u*1024u &&
            header_bytes<=physical_length,
            "legacy disk has invalid header length");
    require(sector==512 || sector==1024 || sector==2048 || sector==4096,
            "legacy disk sector size is not supported by FAT reader");
    require(sectors_per_track>=1 && sectors_per_track<=255 &&
            heads>=1 && heads<=255 && cylinders>=1 &&
            cylinders<=65535,
            "legacy disk has invalid CHS geometry");
    std::uint64_t computed=sector;
    for(const auto n:{sectors_per_track,heads,cylinders}) {
        require(computed<=UINT64_MAX/n,"legacy disk geometry overflows");
        computed*=n;
    }
    require(computed==advertised_data &&
            computed==physical_length-header_bytes &&
            computed<=static_cast<std::uint64_t>(
                std::numeric_limits<std::streamoff>::max()),
            "legacy disk geometry or data length disagrees with image");
    return {header_bytes,computed,static_cast<std::uint32_t>(sector)};
}

// VHD v1: footer is 512 bytes at EOF. Checksum is one's complement of the
// sum of every footer byte except its stored four-byte checksum field.
VhdFooter parse_vhd_footer(const std::array<std::uint8_t,512>& footer,
                           std::uint64_t physical_length) {
    const auto* bytes=footer.data();
    require(std::string_view(reinterpret_cast<const char*>(bytes),8)=="conectix",
            "invalid VHD footer signature");
    std::uint32_t sum=0;
    for(std::size_t i=0;i<footer.size();++i)
        if(i<64 || i>=68)sum+=footer[i];
    require(~sum==be32(bytes+64),"VHD footer checksum mismatch");
    const auto features=be32(bytes+8);
    require((features&2u)!=0 && (features&~3u)==0,
            "unsupported VHD footer features");
    require(be32(bytes+12)==0x00010000u,"unsupported VHD footer version");
    require(bytes[84]==0,"saved-state VHD is not supported");
    const auto original=be64(bytes+40);
    const auto current=be64(bytes+48);
    require(original>=512 && original%512==0 &&
            current>=512 && current%512==0 &&
            current<=static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()),
            "invalid VHD logical capacity");
    const auto disk_type=be32(bytes+60);
    const auto metadata=be64(bytes+16);
    if(disk_type==2u) {
        require(metadata==UINT64_MAX,"invalid fixed VHD data-offset marker");
        require(physical_length>=512 && current==physical_length-512,
                "fixed VHD capacity differs from the data section");
    }else if(disk_type==3u || disk_type==4u) {
        require(physical_length>=2048 && metadata>=512 &&
                metadata%512==0 && metadata<=physical_length-512-1024,
                "dynamic VHD metadata outside the image");
    }else {
        throw std::runtime_error("unsupported VHD disk type");
    }
    return {disk_type,current};
}

} // namespace

VirtualDiskReader::VirtualDiskReader(std::unique_ptr<VhdxReader> vhdx)
    : vhdx_(std::move(vhdx)) {
    require(bool(vhdx_),"missing VHDX reader");
    capacity_=vhdx_->size();
    sector_size_=vhdx_->logical_sector_size();
    format_=VirtualDiskFormat::vhdx;
}

VirtualDiskReader::VirtualDiskReader(const std::filesystem::path& image) {
    require(std::filesystem::is_regular_file(image) &&
            !std::filesystem::is_symlink(image),
            "virtual disk must be a regular non-symlink file");
    input_.open(image,std::ios::binary | std::ios::ate);
    require(input_.is_open(),"cannot open virtual disk");
    const auto physical_position=input_.tellg();
    require(physical_position>=0,"cannot size virtual disk");
    const auto physical_length=static_cast<std::uint64_t>(physical_position);
    require(physical_length>=512,"virtual disk image is too small");
    capacity_=physical_length;
    // Do not mistake a VHDX renamed to .img for a raw disk.
    std::array<char,8> identifier{};
    input_.seekg(0);
    input_.read(identifier.data(),static_cast<std::streamsize>(identifier.size()));
    require(bool(input_),"cannot read virtual disk signature");
    const bool is_vhdx=std::string_view(identifier.data(),identifier.size())=="vhdxfile";
    const auto suffix=lowercase(image.extension().wstring());
    if(suffix==L".imz") {
        imz_bytes_=decode_imz(input_,physical_length);
        capacity_=imz_bytes_.size();
        format_=VirtualDiskFormat::compressed_floppy;
        input_.close();
        return;
    }
    if(suffix==L".fdi" || suffix==L".hdi") {
        // Anex86 FDI/HDI: 32-byte little-endian metadata followed by a
        // variable-size header and contiguous CHS-ordered sector data.
        // FDI has no unique magic: require reserved zero, bounded header,
        // complete CHS geometry and exact physical payload size.
        require(physical_length>=32,"Anex86 FDI/HDI header is truncated");
        std::array<std::uint8_t,32> header{};
        input_.seekg(0);
        input_.read(reinterpret_cast<char*>(header.data()),32);
        require(bool(input_),"cannot read Anex86 FDI/HDI header");
        require(le32(header.data())==0,"invalid Anex86 reserved header");
        const auto heads=le32(header.data()+24);
        const auto geometry=validate_headered_disk(
            physical_length,le32(header.data()+8),le32(header.data()+12),
            le32(header.data()+16),le32(header.data()+20),heads,
            le32(header.data()+28));
        if(suffix==L".fdi")
            require(heads<=2,"Anex86 FDI claims HDD geometry");
        data_offset_=geometry.offset;
        capacity_=geometry.bytes;
        sector_size_=geometry.sector_size;
        format_=VirtualDiskFormat::anex86_fdi_hdi;
        return;
    }
    if(suffix==L".nhd") {
        // T98-Next NHD v0: 512-byte header with an ASCIIz signature and
        // CHS geometry. No PC-98-specific partition scheme is guessed.
        require(physical_length>=512,"T98-Next NHD header is truncated");
        std::array<std::uint8_t,512> header{};
        input_.seekg(0);
        input_.read(reinterpret_cast<char*>(header.data()),512);
        require(bool(input_),"cannot read T98-Next NHD header");
        require(std::string_view(
                    reinterpret_cast<const char*>(header.data()),15)==
                    std::string_view("T98HDDIMAGE.R0",15) &&
                header[15]==0,
                "invalid T98-Next NHD signature");
        const auto header_size=le32(header.data()+272);
        // NHD stores its CHS/sector metadata inside the mandatory first
        // 512 bytes. A shorter advertised header must never let those
        // descriptor bytes become visible as logical disk-sector data.
        require(header_size>=header.size(),
                "T98-Next NHD data overlaps the 512-byte metadata header");
        const auto geometry=validate_headered_disk(
            physical_length,header_size,physical_length>=header_size?
            physical_length-header_size:0u,
            le16(header.data()+284),le16(header.data()+282),
            le16(header.data()+280),le32(header.data()+276));
        data_offset_=geometry.offset;
        capacity_=geometry.bytes;
        sector_size_=geometry.sector_size;
        format_=VirtualDiskFormat::t98_next_nhd;
        return;
    }
    if(suffix==L".vhdx") {
        require(is_vhdx,".vhdx extension has invalid VHDX file identifier");
        vhdx_=std::make_unique<VhdxReader>(image);
        capacity_=vhdx_->size();
        format_=VirtualDiskFormat::vhdx;
        input_.close();
        return;
    }
    require(!is_vhdx,"VHDX renamed to another extension is not a raw image");
    if(suffix==L".vhd") {
        require(physical_length>=1024,"VHD image has no full footer and disk data");
        input_.seekg(static_cast<std::streamoff>(physical_length-512));
        require(bool(input_),"cannot seek to VHD footer");
        std::array<std::uint8_t,512> footer{};
        input_.read(reinterpret_cast<char*>(footer.data()),
                    static_cast<std::streamsize>(footer.size()));
        require(bool(input_),"truncated VHD footer");
        const auto info=parse_vhd_footer(footer,physical_length);
        if(info.disk_type==2u) {
            capacity_=info.logical_size;
            format_=VirtualDiskFormat::fixed_vhd;
        }else if(info.disk_type==3u) {
            dynamic_vhd_=std::make_unique<DynamicVhdReader>(
                image,info.logical_size,physical_length,be64(footer.data()+16),footer);
            capacity_=info.logical_size;
            format_=VirtualDiskFormat::dynamic_vhd;
        }else {
            throw std::runtime_error(
                "differencing VHD parent chains are deliberately unsupported");
        }
    }
    require(capacity_>=512,"virtual disk has no sector data");
}

VirtualDiskReader::~VirtualDiskReader() noexcept = default;

std::uint32_t VirtualDiskReader::logical_sector_size() const noexcept {
    return vhdx_ ? vhdx_->logical_sector_size() : sector_size_;
}

std::vector<std::uint8_t> VirtualDiskReader::read(
        std::uint64_t offset,std::size_t length) {
    require(length<=4u*1024u*1024u,"virtual disk metadata read exceeds 4 MiB");
    require(offset<=capacity_ && length<=capacity_-offset,
            "read exceeds virtual disk capacity");
    require(offset<=static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()),
            "virtual disk offset exceeds supported seek range");
    if(vhdx_)return vhdx_->read(offset,length);
    if(dynamic_vhd_)return dynamic_vhd_->read(offset,length);
    std::vector<std::uint8_t> output(length);
    if(length==0)return output;
    if(format_==VirtualDiskFormat::compressed_floppy) {
        std::copy_n(imz_bytes_.data()+static_cast<std::size_t>(offset),length,
                    output.data());
        return output;
    }
    input_.clear();
    require(data_offset_<=UINT64_MAX-offset &&
            offset+data_offset_<=
                static_cast<std::uint64_t>(
                    std::numeric_limits<std::streamoff>::max()),
            "legacy disk physical offset exceeds supported seek range");
    input_.seekg(static_cast<std::streamoff>(offset+data_offset_),
                 std::ios::beg);
    require(bool(input_),"cannot seek in virtual disk");
    input_.read(reinterpret_cast<char*>(output.data()),
                static_cast<std::streamsize>(length));
    require(bool(input_),"truncated virtual disk data");
    return output;
}

} // namespace iso_wcx
