#include "iso_wcx/update_package.hpp"
#include "iso_wcx/update_policy.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>
#include <zlib.h>

namespace iso_wcx::update {
namespace {
using Bytes=std::span<const std::uint8_t>;
constexpr std::size_t mib=1024u*1024u;
constexpr std::array<std::string_view,15> allowed={
    "ISO-WCX.wcx","ISO-WCX.wcx64","pluginst.inf","PREVIEW.md",
    "INSTALL_RU.txt","INSTALL_EN.txt","THIRD_PARTY_NOTICES.txt","LICENSE",
    "RELEASE_NOTES.md","CHANGELOG.md","ISO-WCX-libwim-x86.dll",
    "ISO-WCX-libwim-x64.dll","wimlib-1.14.5.tar.gz",
    "WIMLIB-NOTICES.txt","WIMLIB-REBUILD.md"};
void need(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}
Bytes slice(Bytes b,std::size_t offset,std::size_t count) {
    need(offset<=b.size() && count<=b.size()-offset,"ZIP range out of bounds");
    return b.subspan(offset,count);
}
std::uint16_t u16(Bytes b,std::size_t offset) {
    const auto v=slice(b,offset,2);
    return std::uint16_t(v[0]) | (std::uint16_t(v[1])<<8);
}
std::uint32_t u32(Bytes b,std::size_t offset) {
    return std::uint32_t(u16(b,offset)) | (std::uint32_t(u16(b,offset+2))<<16);
}
std::string_view string_at(Bytes b,std::size_t offset,std::size_t count) {
    const auto v=slice(b,offset,count);
    return {reinterpret_cast<const char*>(v.data()),v.size()};
}
std::vector<std::uint8_t> unpack(Bytes input,unsigned method,std::size_t size) {
    if(method==0) {
        need(input.size()==size,"invalid stored ZIP member size");
        return {input.begin(),input.end()};
    }
    std::vector<std::uint8_t> result(size);
    z_stream stream{};
    stream.next_in=const_cast<Bytef*>(input.data());
    stream.avail_in=static_cast<uInt>(input.size());
    stream.next_out=result.data();
    stream.avail_out=static_cast<uInt>(result.size());
    need(inflateInit2(&stream,-MAX_WBITS)==Z_OK,"cannot initialize ZIP DEFLATE");
    const auto status=inflate(&stream,Z_FINISH);
    const bool ok=status==Z_STREAM_END && stream.total_in==input.size()
                 && stream.total_out==size;
    inflateEnd(&stream);
    need(ok,"malformed ZIP DEFLATE stream");
    return result;
}
void check_pe(Bytes b,bool x64) {
    need(b.size()>=128 && u16(b,0)==0x5a4d,"missing DOS header");
    const auto pe=static_cast<std::size_t>(u32(b,60));
    need(pe>=64 && pe<=b.size()-26,"invalid PE offset");
    need(u32(b,pe)==0x4550,"missing PE signature");
    need(u16(b,pe+4)==(x64?0x8664:0x014c),"wrong PE architecture");
    const auto optional=u16(b,pe+20);
    need(optional>=2 && optional<=b.size()-pe-24,"truncated optional header");
    need(u16(b,pe+24)==(x64?0x020b:0x010b),"wrong PE optional header");
    need((u16(b,pe+22)&0x2000u)!=0,"PE member is not a DLL");
}
void check_inf(Bytes bytes,std::string_view tag) {
    need(bytes.size()<=65536,"oversized pluginst.inf");
    auto text=string_at(bytes,0,bytes.size());
    if(text.starts_with("\xef\xbb\xbf"))text.remove_prefix(3);
    need(text.find('\0')==text.npos,"embedded NUL in INF");
    bool section=false,version=false,type=false,file=false,dir=false;
    bool description=false,extensions=false;
    while(!text.empty()) {
        const auto end=text.find('\n');
        auto line=text.substr(0,end);
        if(!line.empty() && line.back()=='\r')line.remove_suffix(1);
        if(end==text.npos)text={};else text.remove_prefix(end+1);
        if(line.empty())continue;
        if(line.front()=='[') {
            need(!section && line=="[plugininstall]","unexpected INF section");
            section=true;
            continue;
        }
        need(section,"INF key outside plugininstall");
        const auto equals=line.find('=');
        need(equals!=line.npos,"invalid INF key");
        const auto key=line.substr(0,equals),value=line.substr(equals+1);
        if(key=="version") {
            need(!version && value==tag.substr(1),"INF version mismatch");
            version=true;
        } else if(key=="type") {
            need(!type && value=="wcx","INF type mismatch");type=true;
        } else if(key=="file") {
            need(!file && value=="ISO-WCX.wcx","INF filename mismatch");file=true;
        } else if(key=="defaultdir") {
            need(!dir && value=="ISO-WCX","INF directory mismatch");dir=true;
        } else if(key=="description") {
            const auto prefix=std::string("ISO-WCX ")+std::string(tag)+" Stable";
            need(!description && (value==prefix || value.starts_with(prefix+": ")),
                 "INF channel or description mismatch");
            description=true;
        } else if(key=="defaultextension") {
            need(!extensions && !value.empty() && value.size()<=1024,
                 "invalid INF extension list");
            std::vector<std::string_view> parsed;
            auto rest=value;
            while(!rest.empty()) {
                const auto comma=rest.find(',');
                const auto ext=rest.substr(0,comma);
                need(!ext.empty() && ext.size()<=16 &&
                     std::all_of(ext.begin(),ext.end(),[](char ch){
                        return (ch>='a' && ch<='z') || (ch>='0' && ch<='9');
                     }) && std::find(parsed.begin(),parsed.end(),ext)==parsed.end(),
                     "invalid or duplicate INF extension");
                parsed.push_back(ext);
                if(comma==rest.npos)break;
                rest.remove_prefix(comma+1);
                need(!rest.empty(),"empty trailing INF extension");
            }
            need(std::find(parsed.begin(),parsed.end(),"iso")!=parsed.end() &&
                 std::find(parsed.begin(),parsed.end(),"wim")!=parsed.end(),
                 "missing primary INF extensions");
            extensions=true;
        } else {
            need(false,"unexpected INF key");
        }
    }
    need(section && version && type && file && dir && description && extensions,
         "incomplete pluginst.inf");
}
}
std::vector<PackageMember> decode_stable_package(Bytes zip,std::string_view tag) {
    need(bool(parse_version(tag)),"invalid expected Stable tag");
    need(zip.size()>=22 && zip.size()<=64*mib,"unsupported update ZIP size");
    // Our packaging uses a seekable Python zipfile writer: one disk, no
    // archive comment, ZIP64, data descriptors, or per-member extra fields.
    const auto end=zip.size()-22;
    need(u32(zip,end)==0x06054b50 && u16(zip,end+20)==0,"invalid ZIP trailer");
    need(u16(zip,end+4)==0 && u16(zip,end+6)==0 &&
         u16(zip,end+8)==allowed.size() && u16(zip,end+10)==allowed.size(),
         "unexpected ZIP disk or member count");
    const auto central=static_cast<std::size_t>(u32(zip,end+16));
    need(central<=end && u32(zip,end+12)==end-central,"invalid ZIP central range");
    std::array<bool,allowed.size()> seen{};
    std::vector<std::pair<std::size_t,std::size_t>> ranges;
    std::vector<PackageMember> result;
    std::size_t at=central,total=0;
    for(std::size_t i=0;i<allowed.size();++i) {
        need(at<=end && end-at>=46 && u32(zip,at)==0x02014b50,
             "invalid central ZIP header");
        const auto flags=u16(zip,at+8),method=u16(zip,at+10);
        need((flags & ~0x0806u)==0 && (method==0 || method==8) &&
             (method==8 || (flags&6u)==0),"unsupported ZIP flags or method");
        need(u16(zip,at+30)==0 && u16(zip,at+32)==0 && u16(zip,at+34)==0,
             "unexpected ZIP extra, comment or split member");
        const auto attrs=u32(zip,at+38);
        const auto unix_type=(attrs>>16)&0170000u;
        need((attrs&0x410u)==0 && (unix_type==0 || unix_type==0100000u),
             "non-regular ZIP member");
        const auto name_size=static_cast<std::size_t>(u16(zip,at+28));
        need(name_size>0 && name_size<=end-at-46,"invalid ZIP name length");
        const auto name=string_at(zip,at+46,name_size);
        const auto item=std::find(allowed.begin(),allowed.end(),name);
        need(item!=allowed.end(),"unknown or unsafe ZIP member");
        const auto index=static_cast<std::size_t>(item-allowed.begin());
        need(!seen[index],"duplicate ZIP member");
        seen[index]=true;
        const auto crc=u32(zip,at+16);
        const auto packed=static_cast<std::size_t>(u32(zip,at+20));
        const auto size=static_cast<std::size_t>(u32(zip,at+24));
        const auto local=static_cast<std::size_t>(u32(zip,at+42));
        need(packed>0 && size>0 && size<=64*mib && size<=128*mib-total,
             "ZIP member size exceeds limit");
        total+=size;
        need(local<=central && central-local>=30 && u32(zip,local)==0x04034b50,
             "invalid local ZIP header");
        need(u16(zip,local+6)==flags && u16(zip,local+8)==method &&
             u32(zip,local+14)==crc && u32(zip,local+18)==packed &&
             u32(zip,local+22)==size && u16(zip,local+26)==name_size &&
             u16(zip,local+28)==0,"local and central ZIP headers disagree");
        need(name_size<=central-local-30,"local ZIP name outside data");
        need(string_at(zip,local+30,name_size)==name,"local ZIP name mismatch");
        const auto payload=local+30+name_size;
        need(packed<=central-payload,"ZIP data overlaps central directory");
        ranges.emplace_back(local,payload+packed);
        auto data=unpack(slice(zip,payload,packed),method,size);
        need(crc32(0,data.data(),static_cast<uInt>(data.size()))==crc,
             "ZIP CRC32 mismatch");
        if(name=="ISO-WCX.wcx" || name=="ISO-WCX-libwim-x86.dll")check_pe(data,false);
        if(name=="ISO-WCX.wcx64" || name=="ISO-WCX-libwim-x64.dll")check_pe(data,true);
        if(name=="pluginst.inf")check_inf(data,tag);
        result.push_back({std::string(name),std::move(data)});
        at+=46+name_size;
    }
    need(at==end,"unexpected central directory bytes");
    std::sort(ranges.begin(),ranges.end());
    std::size_t next=0;
    for(const auto& [begin,finish]:ranges) {
        need(begin==next,"overlapping or hidden ZIP local entries");
        next=finish;
    }
    need(next==central,"hidden ZIP data before central directory");
    return result;
}
}
