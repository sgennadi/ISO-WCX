#include <windows.h>
#include "iso_wcx/discutils_bridge.hpp"
#include "iso_wcx/discutils_partition_route.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <string>
#include <chrono>

namespace fs=std::filesystem;
namespace bridge=iso_wcx::discutils;
constexpr uint64_t MiB=1024*1024;
void require(bool ok, const char* what) { if (!ok) throw std::runtime_error(what); }

struct Api {
    du_abi_version_fn version;
    du_open_read_fn open;
    du_geometry_fn geometry;
    du_read_fn read;
    du_close_fn close;
    int32_t openPath(const fs::path& path,uint64_t* id) const {
        static_assert(sizeof(wchar_t)==sizeof(uint16_t));
        auto s=fs::absolute(path).wstring();
        return open(reinterpret_cast<const uint16_t*>(s.data()),static_cast<uint32_t>(s.size()),id);
    }
};
void verify(const Api& api, const fs::path& image,const fs::path& raw,uint32_t expectedSector) {
    const auto start=std::chrono::steady_clock::now();
    uint64_t id=0,cap=0;
    uint32_t sector=0;
    require(api.openPath(image,&id)==DU_OK && id!=0,"open");
    require(api.geometry(id,&cap,&sector)==DU_OK && sector==expectedSector,"geometry");
    require(cap==(expectedSector==4096 ? 128*MiB : 64*MiB),"capacity");
    std::ifstream input;
    if (!raw.empty()) {
        input.open(raw,std::ios::binary);
        require(static_cast<bool>(input),"reference open");
    }
    std::vector<uint8_t> got(MiB),want(MiB);
    for(uint64_t offset=0;offset<cap;offset+=MiB) {
        require(api.read(id,offset,got.data(),static_cast<uint32_t>(got.size()))==DU_OK,"read");
        if (!raw.empty()) {
            require(static_cast<bool>(input.read(reinterpret_cast<char*>(want.data()),want.size())),"short reference");
        } else {
            for(size_t i=0;i<want.size();++i) {
                auto at=offset+i;
                want[i]=at>=4089 && at<4108 ? 0x41 :
                    at<8192 ? 0x27 :
                    at>=32*MiB-137 && at<32*MiB-137+8192 ? 0xa5 :
                    at>=cap-4096 ? 0x69 : 0;
            }
        }
        auto mismatch=std::mismatch(got.begin(),got.end(),want.begin());
        if(mismatch.first!=got.end()) throw std::runtime_error("byte mismatch at "+std::to_string(offset+(mismatch.first-got.begin())));
    }
    if (!raw.empty()) require(input.peek()==std::char_traits<char>::eof() && !input.bad(),"reference tail");
    require(api.read(id,cap-1,got.data(),2)==DU_RANGE,"end bounds");
    require(api.read(id,UINT64_MAX,got.data(),1)==DU_RANGE,"overflow bounds");
    require(api.read(id,cap,nullptr,0)==DU_OK,"zero at EOF");
    require(api.read(id,0,nullptr,1)==DU_INVALID,"null buffer");
    require(api.read(id,0,got.data(),16*MiB+1)==DU_INVALID,"oversized request");
    require(api.close(id)==DU_OK,"close");
    require(api.close(id)==DU_UNKNOWN_HANDLE && api.read(id,0,got.data(),1)==DU_UNKNOWN_HANDLE,"stale token");
    uint64_t reopened=0;
    require(api.openPath(image,&reopened)==DU_OK && reopened!=id,"reopen");
    require(api.read(reopened,cap-1,got.data(),1)==DU_OK && got[0]==want.back(),"last byte on reopen");
    require(api.close(reopened)==DU_OK,"close reopened");
    std::cout<<"PASS "<<cap<<" logical bytes, sector="<<sector<<" ms="
             <<std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count()<<'\n';
}
struct FsApi {
    du_partition_count_fn count;
    du_fs_mount_fn mount;
    du_fs_unmount_fn unmount;
    du_fs_list_fn list;
    du_fs_file_size_fn size;
    du_fs_file_read_fn read;
};
const uint16_t* u16(const std::wstring& s) { return reinterpret_cast<const uint16_t*>(s.data()); }
uint32_t units(const std::wstring& s) { return static_cast<uint32_t>(s.size()); }
std::vector<std::wstring> names(const FsApi& api,uint64_t id,const std::wstring& path,uint32_t dirs) {
    uint32_t n=0;
    auto status=api.list(id,u16(path),units(path),dirs,nullptr,0,&n);
    if(n==0) { if(status!=DU_OK) throw std::runtime_error("list query status="+std::to_string(status)); return {}; }
    require(status==DU_BUFFER_SMALL && n<1024*1024,"list size");
    std::vector<uint16_t> buffer(n,0xffff);
    uint32_t actual=0;
    require(api.list(id,u16(path),units(path),dirs,buffer.data(),n-1,&actual)==DU_BUFFER_SMALL
        && actual==n && buffer.front()==0xffff,"list no partial output");
    require(api.list(id,u16(path),units(path),dirs,buffer.data(),n,&actual)==DU_OK && n==actual,"list");
    std::vector<std::wstring> out;
    for(size_t i=0;i<buffer.size();) {
        auto end=std::find(buffer.begin()+i,buffer.end(),0);
        require(end!=buffer.end() && end!=buffer.begin()+i,"list terminator");
        out.emplace_back(buffer.begin()+i,end);
        i=static_cast<size_t>(end-buffer.begin())+1;
    }
    return out;
}
void contains(const std::vector<std::wstring>& ns,const std::wstring& name) {
    require(std::find(ns.begin(),ns.end(),name)!=ns.end(),"expected listing entry");
}
void file(const FsApi& api,uint64_t id,const std::wstring& path,const std::string& expected) {
    uint64_t bytes=0;
    require(api.size(id,u16(path),units(path),&bytes)==DU_OK && bytes==expected.size(),"file size");
    std::vector<uint8_t> buffer(expected.size());
    require(api.read(id,u16(path),units(path),0,buffer.data(),static_cast<uint32_t>(buffer.size()))==DU_OK,"file read");
    require(std::string(buffer.begin(),buffer.end())==expected,"file content");
    require(api.read(id,u16(path),units(path),bytes,buffer.data(),1)==DU_RANGE,"file bounds");
    require(api.read(id,u16(path),units(path),UINT64_MAX,buffer.data(),1)==DU_RANGE,"file overflow");
    require(api.read(id,u16(path),units(path),bytes,nullptr,0)==DU_OK,"file EOF");
    if(bytes>4) {
        require(api.read(id,u16(path),units(path),1,buffer.data(),3)==DU_OK,"partial read");
        require(std::string(buffer.begin(),buffer.begin()+3)==expected.substr(1,3),"partial bytes");
    }
}
uint64_t fixtureLE(const uint8_t* p,unsigned n) {
    uint64_t v=0;
    for(unsigned i=0;i<n;++i) v|=uint64_t(p[i])<<(8*i);
    return v;
}
bridge::PartitionProof verifyPartitionGeometry(const bridge::Api& api,const Api& disk,const fs::path& path) {
    using bridge::PartitionRange;
    uint64_t id=0,capacity=0;
    uint32_t sector=0,count=0;
    require(disk.openPath(path,&id)==DU_OK,"geometry fixture open");
    require(disk.geometry(id,&capacity,&sector)==DU_OK && (sector==512 || sector==4096),"geometry disk");
    auto read=[&](uint64_t pos,uint32_t len) {
        std::vector<uint8_t> bytes(len);
        require(disk.read(id,pos,bytes.data(),len)==DU_OK,"geometry fixture read");
        return bytes;
    };
    // Independent, fixture-only MBR/GPT interpretation. The raw bytes
    // are read through the block ABI, not the DiscUtils partition API.
    auto mbr=read(0,sector);
    require(mbr[510]==0x55 && mbr[511]==0xaa,"geometry MBR signature");
    std::vector<PartitionRange> raw,managed;
    if(mbr[450]==0xee) {
        auto gpt=read(sector,sector);
        require(std::equal(gpt.begin(),gpt.begin()+8,"EFI PART"),"geometry GPT signature");
        auto lba=fixtureLE(gpt.data()+72,8),entries=fixtureLE(gpt.data()+80,4),
            size=fixtureLE(gpt.data()+84,4);
        require(entries>0 && entries<=4096 && size>=128 && size<=1024 &&
            lba<capacity/sector && entries*size<=capacity-lba*sector,"geometry GPT bounds");
        auto bytes=read(lba*sector,static_cast<uint32_t>(entries*size));
        for(uint64_t i=0;i<entries;++i) {
            auto p=bytes.data()+i*size;
            if(std::all_of(p,p+16,[](uint8_t c){return c==0;})) continue;
            auto first=fixtureLE(p+32,8),last=fixtureLE(p+40,8);
            require(first<=last && last<capacity/sector,"geometry GPT entry");
            raw.push_back({first*sector,(last-first+1)*sector});
        }
    } else {
        for(unsigned i=0;i<4;++i) {
            auto p=mbr.data()+446+16*i;
            if(p[4]==0) continue;
            require(p[4]!=0x05 && p[4]!=0x0f && p[4]!=0x85,"fixture not extended MBR");
            raw.push_back({fixtureLE(p+8,4)*sector,fixtureLE(p+12,4)*sector});
        }
    }
    require(api.count(id,&count)==DU_OK && count==raw.size() && count>0,"partition geometry count");
    for(uint32_t i=0;i<count;++i) {
        PartitionRange r{};
        require(api.partition_geometry(id,i,&r.offset,&r.length)==DU_OK,"partition geometry ABI");
        managed.push_back(r);
    }
    std::sort(raw.begin(),raw.end(),[](auto a,auto b){return a.offset<b.offset;});
    for(size_t i=0;i<raw.size();++i) {
        auto index=bridge::match_partition(raw,managed,i,capacity,sector);
        require(index.has_value() && managed[*index]==raw[i],"exact partition geometry correspondence");
    }
    uint64_t offset=1,length=1;
    require(api.partition_geometry(id,count,&offset,&length)==DU_RANGE && !offset && !length,
        "partition geometry bad index");
    require(api.partition_geometry(id,0,nullptr,&length)==DU_INVALID,"partition geometry null");
    require(disk.close(id)==DU_OK,"partition geometry close");
    require(api.partition_geometry(id,0,&offset,&length)==DU_UNKNOWN_HANDLE && !offset && !length,
        "partition geometry stale");
    std::cout<<"PASS exact partition geometry, "<<count<<" entries, "<<sector<<"-byte sectors\n";
    bridge::PartitionProof proof{capacity,sector,{}};
    for(auto r:raw) proof.ranges.push_back({r.offset,r.length});
    return proof;
}
void verifyFs(const Api& disk,const FsApi& api,const fs::path& path,uint32_t kind,const std::string& fat,bool gpt=true) {
    uint64_t id=0;
    require(disk.openPath(path,&id)==DU_OK,"FS disk open");
    uint32_t count=0;
    require(api.count(id,&count)==DU_OK && count==1,"partition count");
    require(api.mount(id,count,kind)==DU_RANGE,"bad partition refusal");
    require(api.mount(id,0,3-kind)==DU_UNSUPPORTED,"wrong filesystem refusal");
    require(api.mount(id,0,kind)==DU_OK,"select filesystem");
    require(api.mount(id,0,kind)==DU_BUSY,"duplicate select");
    if(kind==1) {
        contains(names(api,id,L"",1),L"Reports");
        auto entries=names(api,id,L"Reports",0);
        contains(entries,L"KEEP.TXT");
        if(gpt) contains(entries,L"\u05e9\u05dc\u05d5\u05dd-\u0434\u0430\u043d\u043d\u044b\u0435.txt");
        file(api,id,L"Reports\\KEEP.TXT","Independent NTFS edit: \u05e9\u05dc\u05d5\u05dd \u0434\u0430\u043d\u043d\u044b\u0435");
        if(gpt) file(api,id,L"Reports\\\u05e9\u05dc\u05d5\u05dd-\u0434\u0430\u043d\u043d\u044b\u0435.txt","native DLL Unicode");
    } else {
        contains(names(api,id,L"",1),L"TESTDIR");
        auto entries=names(api,id,L"",0);
        contains(entries,L"README.TXT");
        contains(entries,L"Long Filename.txt");
        std::string content;
        for(int j=0;j<48;++j) content+="Hello from "+fat+"!\n";
        file(api,id,L"README.TXT",content);
        file(api,id,L"Long Filename.txt","VFAT-"+fat);
        file(api,id,L"TESTDIR\\NESTED.TXT","nested-"+fat);
    }
    uint64_t bytes=9;
    std::wstring missing=L"not-present.txt", traversal=L"..\\KEEP.TXT";
    require(api.size(id,u16(missing),units(missing),&bytes)==DU_NOT_FOUND && bytes==0,"missing file");
    require(api.size(id,u16(traversal),units(traversal),&bytes)==DU_INVALID,"guest traversal");
    require(api.unmount(id)==DU_OK && api.unmount(id)==DU_NOT_FOUND,"unmount");
    require(api.mount(id,0,kind)==DU_OK,"reselect");
    require(disk.close(id)==DU_OK,"close selected filesystem");
    require(api.count(id,&count)==DU_UNKNOWN_HANDLE,"closed disk token");
    std::cout<<"PASS filesystem "<<(kind==1?(gpt?"NTFS GPT":"NTFS MBR"):fat)<<" listing, extraction, bounds, cleanup\n";
}
int32_t edit(du_edit_copy_fn fn,const fs::path& source,const fs::path& dest,
    uint32_t kind,uint32_t operation,const std::wstring& guest,const std::string& payload={},uint32_t part=0) {
    auto s=fs::absolute(source).wstring(),d=fs::absolute(dest).wstring();
    return fn(u16(s),units(s),u16(d),units(d),part,kind,operation,
        u16(guest),units(guest),reinterpret_cast<const uint8_t*>(payload.data()),static_cast<uint32_t>(payload.size()));
}
void verifyEditedFile(const Api& disk,const FsApi& api,const fs::path& path,uint32_t kind,
    const std::wstring& guest,const std::string& expected,bool absent=false) {
    uint64_t id=0;
    require(disk.openPath(path,&id)==DU_OK && api.mount(id,0,kind)==DU_OK,"reopen edited copy");
    if(absent) {
        uint64_t n=123;
        require(api.size(id,u16(guest),units(guest),&n)==DU_NOT_FOUND && n==0,"deleted file");
    } else {
        file(api,id,guest,expected);
    }
    require(disk.close(id)==DU_OK,"close edited copy");
}
void verifyEdits(const Api& disk,const FsApi& api,du_edit_copy_fn fn,
    const fs::path& root,const fs::path& source,uint32_t kind,const std::string& mode) {
    auto a=root/L"edit-a.vhdx",b=root/L"edit-b.vhdx",c=root/L"edit-c.vhdx",
         d=root/L"edit-d.vhdx",e=root/L"edit-e.vhdx",z=root/L"edit-rejected.vhdx";
    std::wstring existing=kind==1?L"Reports\\KEEP.TXT":L"README.TXT";
    std::wstring added=L"NewDir\\NewFile.txt";
    std::string replacement="replace via native ABI";
    std::string payload(1024*1024+37,'\0');
    for(size_t i=0;i<payload.size();++i) payload[i]=static_cast<char>((i*19+7)%251);
    require(edit(fn,source,z,kind,3,L"DOES-NOT-EXIST.TXT")==DU_NOT_FOUND && !fs::exists(z),"failed delete rollback");
    require(edit(fn,source,z,kind,1,L"test.txt","test",20)==DU_RANGE && !fs::exists(z),"bad partition rollback");
    require(edit(fn,source,z,3-kind,1,L"test.txt","test")==DU_UNSUPPORTED && !fs::exists(z),"wrong FS rollback");
    require(edit(fn,source,z,kind,1,L"..\\bad.txt","test")==DU_INVALID && !fs::exists(z),"bad path rollback");
    require(edit(fn,source,source,kind,1,existing,replacement)==DU_INVALID,"in-place refusal");
    require(edit(fn,source,a,kind,1,existing,replacement)==DU_OK,"replace copy");
    verifyEditedFile(disk,api,a,kind,existing,replacement);
    require(edit(fn,source,a,kind,1,existing,"must not overwrite")==DU_INVALID,"existing destination refusal");
    verifyEditedFile(disk,api,a,kind,existing,replacement);
    require(edit(fn,a,b,kind,2,L"NewDir")==DU_OK,"mkdir copy");
    require(edit(fn,b,c,kind,1,added,payload)==DU_OK,"add copy");
    verifyEditedFile(disk,api,c,kind,added,payload);
    require(edit(fn,c,z,kind,4,L"NewDir")==DU_UNSUPPORTED && !fs::exists(z),"nonempty directory refusal");
    require(edit(fn,c,d,kind,3,added)==DU_OK,"delete file copy");
    verifyEditedFile(disk,api,d,kind,added,"",true);
    require(edit(fn,d,e,kind,4,L"NewDir")==DU_OK,"rmdir copy");
    verifyEditedFile(disk,api,e,kind,existing,replacement);
    uint64_t id=0;
    require(disk.openPath(e,&id)==DU_OK && api.mount(id,0,kind)==DU_OK,"final reopen");
    auto dirs=names(api,id,L"",1);
    require(std::find(dirs.begin(),dirs.end(),L"NewDir")==dirs.end(),"deleted dir");
    require(disk.close(id)==DU_OK,"final close");
    for(auto path:{a,b,c,d,e}) fs::remove(path);
    for(const auto& item:fs::directory_iterator(root))
        require(item.path().filename().wstring().rfind(L".du-edit-",0)!=0,"temporary output leaked");
    std::cout<<"PASS transactional "<<mode<<" add/replace/mkdir/delete/rmdir, reopen, refusal and cleanup\n";
}
struct ProgressState {
    uint32_t phase=0, cancelPhase=0;
    uint64_t done=0,total=0,cancelAfter=0;
    bool valid=true;
};
int32_t __cdecl onProgress(uint32_t phase,uint64_t done,uint64_t total,intptr_t context) {
    auto& state=*reinterpret_cast<ProgressState*>(context);
    if(phase<1 || phase>3 || done>total ||
        (phase==state.phase && (done<state.done || total!=state.total)) ||
        (phase!=state.phase && (phase!=state.phase+1 || done!=0 ||
            (state.phase!=0 && state.done!=state.total)))) {
        state.valid=false;
        return 1;
    }
    state.phase=phase; state.done=done; state.total=total;
    return phase==state.cancelPhase && done>state.cancelAfter ? 1 : 0;
}
int32_t streamEdit(du_edit_copy_file_fn fn,const fs::path& source,const fs::path& dest,
    uint32_t kind,const std::wstring& guest,const fs::path& payload,ProgressState& state,uint32_t partition=0) {
    auto s=fs::absolute(source).wstring(),d=fs::absolute(dest).wstring(),p=fs::absolute(payload).wstring();
    return fn(u16(s),units(s),u16(d),units(d),partition,kind,u16(guest),units(guest),
        u16(p),units(p),onProgress,reinterpret_cast<intptr_t>(&state));
}
void verifyStreaming(const Api& disk,const FsApi& api,du_edit_copy_file_fn fn,
    const fs::path& root,const fs::path& source,uint32_t kind,const std::string& label) {
    constexpr uint64_t bytes=24*MiB+37;
    auto payload=root/L"payload-\u0414\u0430\u043d\u043d\u044b\u0435.bin";
    auto output=root/L"stream-result.vhdx";
    std::wstring target=L"BIGFILE.BIN";
    std::vector<uint8_t> expected(MiB),actual(MiB);
    for(size_t i=0;i<expected.size();++i) expected[i]=static_cast<uint8_t>((i*19+7)%251);
    {
        std::ofstream out(payload,std::ios::binary);
        for(uint64_t pos=0;pos<bytes;pos+=MiB) {
            auto count=static_cast<std::streamsize>((std::min)(MiB,bytes-pos));
            out.write(reinterpret_cast<const char*>(expected.data()),count);
        }
        require(static_cast<bool>(out),"payload creation");
    }
    for(uint32_t phase:{1u,2u,3u}) {
        ProgressState cancelled; cancelled.cancelPhase=phase;
        require(streamEdit(fn,source,output,kind,target,payload,cancelled)==DU_CANCELLED &&
            cancelled.valid && cancelled.phase==phase && !fs::exists(output),"stream cancel rollback");
        for(const auto& item:fs::directory_iterator(root))
            require(item.path().filename().wstring().rfind(L".du-edit-",0)!=0,"stream cancellation temp leak");
    }
    ProgressState finished;
    require(streamEdit(fn,source,output,kind,target,payload,finished)==DU_OK &&
        finished.valid && finished.phase==3 && finished.done==bytes && finished.total==bytes,"stream edit");
    uint64_t id=0,n=0;
    require(disk.openPath(output,&id)==DU_OK && api.mount(id,0,kind)==DU_OK,"stream result reopen");
    require(api.size(id,u16(target),units(target),&n)==DU_OK && n==bytes,"stream result size");
    for(uint64_t pos=0;pos<bytes;pos+=MiB) {
        auto count=static_cast<uint32_t>((std::min)(MiB,bytes-pos));
        require(api.read(id,u16(target),units(target),pos,actual.data(),count)==DU_OK,"stream result read");
        require(std::equal(actual.begin(),actual.begin()+count,expected.begin()),"stream result bytes");
    }
    require(disk.close(id)==DU_OK,"stream result close");
    uint64_t original=0;
    require(disk.openPath(source,&original)==DU_OK && api.mount(original,0,kind)==DU_OK,"original reopen");
    require(api.size(original,u16(target),units(target),&n)==DU_NOT_FOUND,"stream original unchanged");
    require(disk.close(original)==DU_OK,"original close");
    fs::remove(output); fs::remove(payload);
    std::cout<<"PASS streaming "<<label<<" "<<bytes<<" bytes, all three progress phases, cancellation and exact readback\n";
}
// 64-bit offset regression; the per-chunk identity prevents repeated-block
// patterns from hiding a 32-bit wrap. Byte-for-byte readback stays bounded.
uint64_t allocatedBytes(const fs::path& path) {
    DWORD high=0;
    SetLastError(NO_ERROR);
    DWORD low=GetCompressedFileSizeW(path.c_str(),&high);
    require(low!=INVALID_FILE_SIZE || GetLastError()==NO_ERROR,"physical allocation query");
    return (static_cast<uint64_t>(high)<<32)|low;
}
void verifySparseClone(const Api& disk,const FsApi& api,du_edit_copy_file_fn fn,const fs::path& root) {
    auto base=root/L"ntfs-gpt.vhdx",source=root/L"sparse-clone-source.vhdx",
         output=root/L"sparse-clone-result.vhdx",payload=root/L"sparse-clone-payload.bin";
    require(fs::copy_file(base,source),"sparse fixture copy");
    const uint64_t start=fs::file_size(source);
    const uint64_t tail=128*MiB;
    // Dense zero tail with isolated nonzero sentinels, including an unaligned
    // final marker. No VHDX metadata is changed in this generated fixture.
    std::vector<char> block(MiB,0);
    {
        std::ofstream out(source,std::ios::binary|std::ios::app);
        for(uint64_t pos=0;pos<tail;pos+=MiB) {
            block[17]=pos==16*MiB?char(0x61):0;
            block[MiB-1]=pos==tail-MiB?char(0x73):0;
            out.write(block.data(),block.size());
        }
        require(static_cast<bool>(out),"sparse fixture tail write");
    }
    { std::ofstream out(payload,std::ios::binary); out<<"sparse cloned"; require(bool(out),"sparse payload"); }
    std::wstring target=L"Reports\\KEEP.TXT";
    ProgressState cancelled; cancelled.cancelPhase=1; cancelled.cancelAfter=start+32*MiB;
    require(streamEdit(fn,source,output,1,target,payload,cancelled)==DU_CANCELLED &&
        cancelled.valid && cancelled.done>cancelled.cancelAfter && !fs::exists(output),"sparse clone cancel");
    ProgressState done;
    auto status=streamEdit(fn,source,output,1,target,payload,done);
    if(status!=DU_OK) throw std::runtime_error("sparse clone status="+std::to_string(status));
    require(done.valid && done.phase==3,"sparse progress");
    verifyEditedFile(disk,api,output,1,target,"sparse cloned");
    require(fs::file_size(output)>=start+tail,"sparse tail length");
    std::ifstream before(source,std::ios::binary),after(output,std::ios::binary),reference(base,std::ios::binary);
    std::vector<char> actual(MiB),original(MiB);
    for(uint64_t pos=0;pos<start;pos+=MiB) {
        auto n=static_cast<std::streamsize>((std::min)(MiB,start-pos));
        require(bool(before.read(original.data(),n)) && bool(reference.read(actual.data(),n)) &&
            std::equal(original.begin(),original.begin()+n,actual.begin()),"sparse source prefix changed");
    }
    after.seekg(static_cast<std::streamoff>(start));
    for(uint64_t pos=0;pos<tail;pos+=MiB) {
        block[17]=pos==16*MiB?char(0x61):0;
        block[MiB-1]=pos==tail-MiB?char(0x73):0;
        require(bool(before.read(original.data(),block.size())) && original==block,"sparse source tail changed");
        require(bool(after.read(actual.data(),block.size())) && actual==block,"sparse output tail mismatch");
    }
    require(before.peek()==std::char_traits<char>::eof(),"sparse source size changed");
    before.close(); after.close(); reference.close();
    const auto allocated=allocatedBytes(output);
    require((GetFileAttributesW(output.c_str())&FILE_ATTRIBUTE_SPARSE_FILE)!=0 &&
        allocated+96*MiB<fs::file_size(output),"sparse clone allocation saving");
    std::cout<<"PASS sparse clone logical_bytes="<<fs::file_size(output)<<" allocated_bytes="<<allocated
        <<" preserved zero tail and cancellation\n";
    fs::remove(source); fs::remove(output); fs::remove(payload);
    for(const auto& item:fs::directory_iterator(root))
        require(item.path().filename().wstring().rfind(L".du-edit-",0)!=0,"sparse temporary leak");
}

void largePattern(std::vector<uint8_t>& data,uint64_t pos) {
    const uint64_t chunk=pos/MiB;
    std::fill(data.begin(),data.end(),static_cast<uint8_t>((chunk*19+7)%251));
    for(size_t i=0;i<8;++i) data[i]=static_cast<uint8_t>(chunk>>(8*i));
}
void verifyLargeNtfs(const Api& disk,const FsApi& api,du_edit_copy_file_fn fn,const fs::path& root) {
    constexpr uint64_t bytes=4096*MiB+37;
    auto source=root/L"ntfs-large.vhdx",output=root/L"large-result.vhdx",payload=root/L"large-payload.bin";
    require(fs::space(root).available>=10ull*1024*MiB,"large NTFS fixture needs 10 GiB free");
    std::wstring target=L"OVER4G.BIN";
    uint64_t probe=0,marker=0;
    uint32_t count=0,partition=UINT32_MAX;
    require(disk.openPath(source,&probe)==DU_OK && api.count(probe,&count)==DU_OK,"large fixture partition count");
    for(uint32_t i=0;i<count;++i) {
        if(api.mount(probe,i,1)!=DU_OK) continue;
        if(api.size(probe,u16(L"KEEP.TXT"),units(L"KEEP.TXT"),&marker)==DU_OK && marker==8) {
            require(partition==UINT32_MAX,"ambiguous large NTFS fixture");
            partition=i;
        }
        require(api.unmount(probe)==DU_OK,"large fixture unmount");
    }
    require(partition!=UINT32_MAX && disk.close(probe)==DU_OK,"large NTFS partition selection");
    std::cout<<"Large NTFS selected partition "<<partition<<" of "<<count<<"\n";
    std::vector<uint8_t> expected(MiB),actual(MiB);
    {
        std::ofstream out(payload,std::ios::binary);
        for(uint64_t pos=0;pos<bytes;pos+=MiB) {
            largePattern(expected,pos);
            auto count=static_cast<std::streamsize>((std::min)(MiB,bytes-pos));
            out.write(reinterpret_cast<const char*>(expected.data()),count);
        }
        require(static_cast<bool>(out),"large payload creation");
    }
    require(fs::file_size(payload)==bytes,"large payload exact size");
    const auto start=std::chrono::steady_clock::now();
    ProgressState finished;
    auto result=streamEdit(fn,source,output,1,target,payload,finished,partition);
    if(result!=DU_OK) throw std::runtime_error("large NTFS edit status="+std::to_string(result)+
        " phase="+std::to_string(finished.phase)+" offset="+std::to_string(finished.done));
    require(finished.valid && finished.phase==3 && finished.done==bytes && finished.total==bytes,
        "large NTFS 64-bit progress");
    uint64_t id=0,n=0;
    require(disk.openPath(output,&id)==DU_OK && api.mount(id,partition,1)==DU_OK,"large NTFS reopen");
    require(api.size(id,u16(target),units(target),&n)==DU_OK && n==bytes,"large NTFS file size");
    file(api,id,L"KEEP.TXT","original");
    for(uint64_t pos=0;pos<bytes;pos+=MiB) {
        largePattern(expected,pos);
        auto count=static_cast<uint32_t>((std::min)(MiB,bytes-pos));
        require(api.read(id,u16(target),units(target),pos,actual.data(),count)==DU_OK,"large NTFS read");
        if(!std::equal(actual.begin(),actual.begin()+count,expected.begin()))
            throw std::runtime_error("large NTFS byte mismatch at chunk "+std::to_string(pos));
    }
    require(api.read(id,u16(target),units(target),bytes,nullptr,0)==DU_OK,"large NTFS EOF");
    require(api.read(id,u16(target),units(target),bytes,actual.data(),1)==DU_RANGE,"large NTFS bounds");
    require(disk.close(id)==DU_OK,"large NTFS close");
    require(disk.openPath(source,&id)==DU_OK && api.mount(id,partition,1)==DU_OK,"large NTFS original reopen");
    require(api.size(id,u16(target),units(target),&n)==DU_NOT_FOUND,"large NTFS original unchanged");
    file(api,id,L"KEEP.TXT","original");
    require(disk.close(id)==DU_OK,"large NTFS original close");
    fs::remove(output); fs::remove(payload);
    for(const auto& item:fs::directory_iterator(root))
        require(item.path().filename().wstring().rfind(L".du-edit-",0)!=0,"large NTFS temporary leak");
    const auto elapsed=std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now()-start).count();
    std::cout<<"PASS large NTFS "<<bytes<<" bytes, 64-bit progress, exact readback, elapsed_ms="<<elapsed<<"\n";
}
struct BatchState {
    uint32_t phase=0, index=UINT32_MAX, count=0, clones=0;
    uint32_t cancelPhase=0,cancelIndex=UINT32_MAX;
    uint64_t done=0,total=0;
    bool valid=true;
};
int32_t __cdecl batchProgress(uint32_t phase,uint32_t index,uint32_t count,
    uint64_t done,uint64_t total,intptr_t context) {
    auto& s=*reinterpret_cast<BatchState*>(context);
    bool newItem=phase!=s.phase || index!=s.index;
    if(phase<1 || phase>3 || count==0 || done>total ||
        (s.count!=0 && count!=s.count) ||
        (phase==1 ? index!=UINT32_MAX : index>=count) ||
        (!newItem && (done<s.done || total!=s.total)) ||
        (newItem && (done!=0 || (s.phase!=0 && s.done!=s.total))) ||
        (phase==s.phase && newItem && index!=s.index+1) ||
        (phase!=s.phase && (phase!=s.phase+1 || (phase>1 && index!=0) ||
            (phase==3 && s.index!=s.count-1)))) {
        s.valid=false;
        return 1;
    }
    if(newItem && phase==1) ++s.clones;
    s.phase=phase; s.index=index; s.count=count; s.done=done; s.total=total;
    return phase==s.cancelPhase && index==s.cancelIndex ? 1 : 0;
}
du_batch_operation batchOp(uint32_t op,const std::wstring& guest,const std::wstring* payload=nullptr) {
    return {op,units(guest),payload?units(*payload):0u,0,u16(guest),payload?u16(*payload):nullptr};
}
int32_t invokeBatch(du_edit_batch_fn fn,const fs::path& source,const fs::path& dest,uint32_t kind,
    const std::vector<du_batch_operation>& ops,BatchState& state,uint32_t& failed) {
    auto s=fs::absolute(source).wstring(),d=fs::absolute(dest).wstring();
    return fn(u16(s),units(s),u16(d),units(d),0,kind,ops.data(),static_cast<uint32_t>(ops.size()),
        batchProgress,reinterpret_cast<intptr_t>(&state),&failed);
}
struct ReplaceCollisionState {
    BatchState progress;
    fs::path backup;
    bool injected=false;
};

int32_t __cdecl replaceCollisionProgress(uint32_t phase,uint32_t index,uint32_t count,
    uint64_t done,uint64_t total,intptr_t context) {
    auto& s=*reinterpret_cast<ReplaceCollisionState*>(context);
    if(batchProgress(phase,index,count,done,total,reinterpret_cast<intptr_t>(&s.progress))) return 1;
    if(phase==3 && !s.injected) {
        HANDLE h=CreateFileW(s.backup.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL,nullptr);
        if(h==INVALID_HANDLE_VALUE) return 1;
        constexpr char marker[]="late-collision";
        DWORD written=0;
        s.injected=WriteFile(h,marker,sizeof(marker)-1,&written,nullptr) &&
            written==sizeof(marker)-1;
        CloseHandle(h);
        if(!s.injected) return 1;
    }
    return 0;
}
bool equalPhysical(const fs::path& lhs,const fs::path& rhs) {
    const auto size=fs::file_size(lhs);
    if(size!=fs::file_size(rhs)) return false;
    std::ifstream a(lhs,std::ios::binary),b(rhs,std::ios::binary);
    std::vector<char> x(MiB),y(MiB);
    for(uint64_t pos=0;pos<size;pos+=MiB) {
        auto n=static_cast<std::streamsize>((std::min)(MiB,size-pos));
        if(!a.read(x.data(),n)||!b.read(y.data(),n)||!std::equal(x.begin(),x.begin()+n,y.begin()))
            return false;
    }
    return true;
}
void verifyReplace(const bridge::Api& loaded,const Api& disk,const FsApi& api,const fs::path& root) {
    auto base=fs::absolute(root/L"ntfs-gpt.vhdx"),src=fs::absolute(root/L"replace-input.vhdx"),
        stage=fs::absolute(root/L"replace-stage.vhdx"),backup=fs::absolute(root/L"replace-backup.vhdx"),
        payload=fs::absolute(root/L"replace-payload.bin");
    require(fs::copy_file(base,src),"replace fixture copy");
    { std::ofstream out(payload,std::ios::binary); out<<"published bytes"; require(bool(out),"replace payload"); }
    std::vector<bridge::Operation> ops{{1,L"Reports\\KEEP.TXT",payload}};
    const auto proof=verifyPartitionGeometry(loaded,disk,base);
    auto invalidProof=proof;
    invalidProof.ranges[0].length-=proof.sector;
    BatchState mismatch;
    auto rejectedProof=bridge::replace_batch(loaded,src,stage,backup,0,1,ops,
        batchProgress,reinterpret_cast<intptr_t>(&mismatch),&invalidProof);
    require(rejectedProof.status==DU_UNSUPPORTED && mismatch.phase==0 &&
        !fs::exists(stage) && !fs::exists(backup) && equalPhysical(base,src),
        "locked geometry mismatch refuses before clone");

    { std::ofstream collision(backup,std::ios::binary); collision<<"sentinel"; }
    auto rejected=bridge::replace_batch(loaded,src,stage,backup,0,1,ops);
    require(rejected.status==DU_INVALID && !fs::exists(stage),"replace backup collision refusal");
    fs::remove(backup);
    HANDLE reader=CreateFileW(src.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    require(reader!=INVALID_HANDLE_VALUE,"replace external reader");
    auto locked=bridge::replace_batch(loaded,src,stage,backup,0,1,ops);
    CloseHandle(reader);
    require(locked.status!=DU_OK && !fs::exists(stage) && !fs::exists(backup),"replace locked source refusal");
    BatchState cancelled; cancelled.cancelPhase=3; cancelled.cancelIndex=0;
    auto stopped=bridge::replace_batch(loaded,src,stage,backup,0,1,ops,
        batchProgress,reinterpret_cast<intptr_t>(&cancelled));
    require(stopped.status==DU_CANCELLED && !fs::exists(stage) && !fs::exists(backup) &&
        fs::exists(src),"replace cancellation rollback");
    require(equalPhysical(base,src),"cancelled original physical equality");
    auto alias=root/L"replace-link.vhdx";
    require(CreateHardLinkW(alias.c_str(),src.c_str(),nullptr)!=FALSE,"create source hardlink");
    auto linked=bridge::replace_batch(loaded,src,stage,backup,0,1,ops);
    require(linked.status!=DU_OK && !fs::exists(stage) && !fs::exists(backup),"hardlink source refusal");
    require(fs::remove(alias),"delete source hardlink");
    auto ads=src.wstring()+L":fixture";
    {
        HANDLE stream=CreateFileW(ads.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
        require(stream!=INVALID_HANDLE_VALUE,"create named stream");
        DWORD written=0;
        BOOL ok=WriteFile(stream,"X",1,&written,nullptr);
        CloseHandle(stream);
        require(ok && written==1,"write named stream");
    }
    auto streamed=bridge::replace_batch(loaded,src,stage,backup,0,1,ops);
    require(streamed.status!=DU_OK && !fs::exists(stage) && !fs::exists(backup),"named stream source refusal");
    require(DeleteFileW(ads.c_str())!=FALSE,"remove named stream");
    ReplaceCollisionState collision{};
    collision.backup=backup;
    auto conflicted=bridge::replace_batch(loaded,src,stage,backup,0,1,ops,
        replaceCollisionProgress,reinterpret_cast<intptr_t>(&collision));
    require(collision.injected && collision.progress.valid &&
        conflicted.status!=DU_OK && !conflicted.published && conflicted.staged_retained &&
        !conflicted.backup_retained && equalPhysical(base,src),"late backup conflict recovery");
    {
        std::ifstream existing(backup,std::ios::binary);
        std::string marker;
        existing>>marker;
        require(marker=="late-collision","late collision file not overwritten");
    }
    verifyEditedFile(disk,api,stage,1,L"Reports\\KEEP.TXT","published bytes");
    require(fs::remove(stage) && fs::remove(backup),"cleanup conflict recovery files");
    std::cout<<"PASS hardlink, named stream, late backup collision and intact staged image\n";
    auto completed=bridge::replace_batch(loaded,src,stage,backup,0,1,ops,nullptr,0,&proof);
    if(completed.status!=DU_OK) throw std::runtime_error("replace status="+
        std::to_string(completed.status)+" backup="+std::to_string(completed.backup_retained)+
        " stage="+std::to_string(completed.staged_retained));
    require(completed.published && completed.backup_retained && !completed.staged_retained &&
        fs::exists(src) && fs::exists(backup) && !fs::exists(stage),"replace state");
    verifyEditedFile(disk,api,src,1,L"Reports\\KEEP.TXT","published bytes");
    require(equalPhysical(base,backup),"replace full backup equality");
    fs::remove(src); fs::remove(backup); fs::remove(payload);
    std::cout<<"PASS recoverable replacement, full backup equality, lock/collision/cancel refusal\n";
}
void verifyCheckedBatch(const bridge::Api& loaded,const Api& disk,const FsApi& api,const fs::path& root) {
    auto src=root/L"ntfs-large.vhdx",dst=root/L"checked-result.vhdx";
    auto payload=root/L"checked-payload.bin";
    { std::ofstream out(payload,std::ios::binary); out<<"checked route"; require(bool(out),"checked payload"); }
    auto proof=verifyPartitionGeometry(loaded,disk,src);
    require(proof.ranges.size()==2,"checked multi partition fixture");
    // Present table in reversed order, with the larger NTFS data partition
    // as caller-selected index. Managed enumeration order is irrelevant.
    std::reverse(proof.ranges.begin(),proof.ranges.end());
    uint32_t selected=proof.ranges[0].length>proof.ranges[1].length?0u:1u;
    std::vector<bridge::Operation> ops{{1,L"CHECKED.TXT",payload}};
    uint32_t failed=0;
    auto bad=proof;
    bad.ranges[1-selected].length-=proof.sector;
    BatchState rejected;
    require(bridge::edit_batch(loaded,src,dst,selected,1,ops,batchProgress,
        reinterpret_cast<intptr_t>(&rejected),failed,&bad)==DU_UNSUPPORTED &&
        failed==UINT32_MAX && rejected.phase==0 && !fs::exists(dst),
        "checked mismatched unselected partition refused before clone");
    bad=proof;
    bad.ranges[1-selected]=bad.ranges[selected];
    require(bridge::edit_batch(loaded,src,dst,selected,1,ops,nullptr,0,failed,&bad)==DU_UNSUPPORTED &&
        !fs::exists(dst),"checked duplicate partition refusal");
    bad=proof;
    bad.capacity+=proof.sector;
    require(bridge::edit_batch(loaded,src,dst,selected,1,ops,nullptr,0,failed,&bad)==DU_UNSUPPORTED &&
        !fs::exists(dst),"checked capacity mismatch refusal");
    BatchState finished;
    require(bridge::edit_batch(loaded,src,dst,selected,1,ops,batchProgress,
        reinterpret_cast<intptr_t>(&finished),failed,&proof)==DU_OK &&
        finished.valid && finished.clones==1 && finished.phase==3 && failed==UINT32_MAX,
        "checked reversed partition table edit");
    const auto verify=[&](const fs::path& path,bool exists) {
        uint64_t id=0;
        require(disk.openPath(path,&id)==DU_OK,"checked reopen");
        uint32_t count=0,index=UINT32_MAX;
        require(api.count(id,&count)==DU_OK,"checked reopen count");
        for(uint32_t i=0;i<count;++i) {
            uint64_t start=0,len=0;
            require(loaded.partition_geometry(id,i,&start,&len)==DU_OK,"checked reopen geometry");
            if(start==proof.ranges[selected].offset && len==proof.ranges[selected].length) index=i;
        }
        require(index!=UINT32_MAX && api.mount(id,index,1)==DU_OK,"checked target mount");
        file(api,id,L"KEEP.TXT","original");
        if(exists) file(api,id,L"CHECKED.TXT","checked route");
        else {
            uint64_t size=123;
            require(api.size(id,u16(L"CHECKED.TXT"),units(L"CHECKED.TXT"),&size)==DU_NOT_FOUND,
                "checked original unchanged");
        }
        require(disk.close(id)==DU_OK,"checked target close");
    };
    verify(dst,true);
    verify(src,false);
    fs::remove(dst);fs::remove(payload);
    std::cout<<"PASS checked multi-partition edit, reordered geometry, wrong table/capacity refusal before clone\n";
}
void verifyBatch(const Api& disk,const FsApi& api,du_edit_batch_fn fn,const fs::path& root,
    const fs::path& source,uint32_t kind,const std::string& label) {
    static_assert(sizeof(du_batch_operation)==16+2*sizeof(void*));
    auto output=root/L"batch-result.vhdx",payloadFile=root/L"batch-payload.bin";
    const std::string content(1024*1024+73,'Q');
    { std::ofstream out(payloadFile,std::ios::binary); out.write(content.data(),content.size());
      require(static_cast<bool>(out),"batch payload create"); }
    auto payload=fs::absolute(payloadFile).wstring();
    std::wstring dir=L"BatchDir",one=L"BatchDir\\ONE.BIN",two=L"BatchDir\\TWO.BIN",
        missing=L"MISSING.TXT",alias=L"batchdir",
        removed=kind==1?L"Reports\\\u05e9\u05dc\u05d5\u05dd-\u0434\u0430\u043d\u043d\u044b\u0435.txt":L"TESTDIR\\NESTED.TXT";
    std::vector<du_batch_operation> ops{batchOp(2,dir),batchOp(1,one,&payload),
        batchOp(1,two,&payload),batchOp(3,removed)};
    uint32_t failed=0;
    BatchState duplicate;
    require(invokeBatch(fn,source,output,kind,{batchOp(2,dir),batchOp(2,alias)},duplicate,failed)==DU_INVALID
        && failed==1 && duplicate.phase==0 && !fs::exists(output),"duplicate batch target refusal");
    auto invalid=ops; invalid[3]=batchOp(3,missing);
    BatchState rollback;
    require(invokeBatch(fn,source,output,kind,invalid,rollback,failed)==DU_NOT_FOUND
        && failed==3 && rollback.valid && rollback.clones==1 && !fs::exists(output),"batch late failure rollback");
    BatchState cancelled; cancelled.cancelPhase=3; cancelled.cancelIndex=2;
    require(invokeBatch(fn,source,output,kind,ops,cancelled,failed)==DU_CANCELLED
        && failed==2 && cancelled.valid && cancelled.clones==1 && !fs::exists(output),"batch verification cancellation");
    BatchState completed;
    require(invokeBatch(fn,source,output,kind,ops,completed,failed)==DU_OK
        && failed==UINT32_MAX && completed.valid && completed.clones==1 && completed.phase==3
        && completed.index==ops.size()-1,"batch success");
    verifyEditedFile(disk,api,output,kind,one,content);
    verifyEditedFile(disk,api,output,kind,two,content);
    verifyEditedFile(disk,api,output,kind,removed,"",true);
    uint64_t id=0;
    require(disk.openPath(output,&id)==DU_OK && api.mount(id,0,kind)==DU_OK,"batch final reopen");
    contains(names(api,id,L"",1),dir);
    require(disk.close(id)==DU_OK,"batch final close");
    fs::remove(output); fs::remove(payloadFile);
    for(const auto& item:fs::directory_iterator(root))
        require(item.path().filename().wstring().rfind(L".du-edit-",0)!=0,"batch temporary leak");
    std::cout<<"PASS batch "<<label<<" 4 operations, one clone, late failure and cancel rollback\n";
}
int wmain(int argc,wchar_t** argv) {
    try {
        require(argc==3,"usage: HOST DLL FIXTURES");
        const auto dll=fs::absolute(argv[1]);
        require(!bridge::load(L"."),"relative DLL directory refusal");
        require(!bridge::load(dll.parent_path()/L"nonexistent-directory"),"missing DLL refusal");
        auto loaded=bridge::load(dll.parent_path());
        require(loaded.has_value(),"bridge load/ABI");
        auto repeated=bridge::load(dll.parent_path());
        require(repeated && repeated->open==loaded->open,"bridge repeat load");
        Api api{loaded->version,loaded->open,loaded->geometry,loaded->read,loaded->close};
        require(api.version()==7,"ABI version");
        std::cout<<"Native host architecture "<<sizeof(void*)*8<<"-bit\n";
        fs::path root=fs::canonical(argv[2]);
        FsApi fileApi{loaded->count,loaded->mount,loaded->unmount,loaded->list,loaded->size,loaded->file_read};
        {
            uint64_t stale=0;
            {
                bridge::Session session(*loaded);
                require(session.open(fs::absolute(root/L"ntfs-gpt.vhdx"))==DU_OK,"bridge RAII open");
                stale=session.id();
                require(session.open(fs::absolute(root/L"ntfs-gpt.vhdx"))==DU_BUSY,"bridge duplicate open");
                require(loaded->mount(stale,0,1)==DU_OK,"bridge RAII mount");
            }
            uint64_t capacity=0; uint32_t sector=0;
            require(loaded->geometry(stale,&capacity,&sector)==DU_UNKNOWN_HANDLE,"bridge RAII close");
            auto src=fs::absolute(root/L"ntfs-gpt.vhdx");
            auto dst=fs::absolute(root/L"bridge-output.vhdx");
            auto payload=fs::absolute(root/L"bridge-payload.bin");
            { std::ofstream out(payload,std::ios::binary); out<<"bridge payload"; require(bool(out),"bridge payload"); }
            std::vector<bridge::Operation> ops{
                {2,L"BRIDGE",{}},{1,L"BRIDGE\\FILE.TXT",payload}};
            uint32_t failed=0;
            require(bridge::edit_batch(*loaded,src,dst,0,1,ops,nullptr,0,failed)==DU_OK &&
                failed==UINT32_MAX,"bridge batch");
            verifyEditedFile(api,fileApi,dst,1,L"BRIDGE\\FILE.TXT","bridge payload");
            require(bridge::edit_batch(*loaded,src,dst,0,1,ops,nullptr,0,failed)==DU_INVALID,
                "bridge no overwrite");
            fs::remove(dst); fs::remove(payload);
            std::cout<<"PASS bridge load, repeat load, RAII cleanup, typed batch and refusal\n";
        }
        for(auto fixture:{L"ntfs-gpt.vhdx",L"ntfs-mbr.vhd",L"fat16.vhdx",L"fat32.vhdx",L"ntfs-large.vhdx"})
            verifyPartitionGeometry(*loaded,api,root/fixture);
        verifyFs(api,fileApi,root/L"ntfs-gpt.vhdx",1,"");
        verifyFs(api,fileApi,root/L"ntfs-mbr.vhd",1,"",false);
        verifyFs(api,fileApi,root/L"fat16.vhdx",2,"fat16");
        verifyFs(api,fileApi,root/L"fat32.vhdx",2,"fat32");
        auto editCopy=loaded->edit_copy;
        verifyEdits(api,fileApi,editCopy,root,root/L"ntfs-gpt.vhdx",1,"NTFS");
        verifyEdits(api,fileApi,editCopy,root,root/L"fat16.vhdx",2,"FAT16");
        verifyEdits(api,fileApi,editCopy,root,root/L"fat32.vhdx",2,"FAT32");
        auto editFile=loaded->edit_file;
        verifyStreaming(api,fileApi,editFile,root,root/L"ntfs-gpt.vhdx",1,"NTFS");
        verifyStreaming(api,fileApi,editFile,root,root/L"fat32.vhdx",2,"FAT32");
        verifySparseClone(api,fileApi,editFile,root);
        verifyLargeNtfs(api,fileApi,editFile,root);
        auto batch=loaded->edit_batch;
        verifyReplace(*loaded,api,fileApi,root);
        verifyCheckedBatch(*loaded,api,fileApi,root);
        verifyBatch(api,fileApi,batch,root,root/L"ntfs-gpt.vhdx",1,"NTFS");
        verifyBatch(api,fileApi,batch,root,root/L"fat16.vhdx",2,"FAT16");
        verifyBatch(api,fileApi,batch,root,root/L"fat32.vhdx",2,"FAT32");
        for(auto mode:{L"fixed",L"dynamic"}) {
            auto stem=std::wstring(L"vhdx-")+mode;
            verify(api,root/(stem+L".vhdx"),root/(stem+L".raw"),512);
            verify(api,root/(std::wstring(L"4kn-")+mode+L".vhdx"),{},4096);
        }
        for(auto ext:{L"vhd",L"vdi",L"vmdk"}) {
            for(auto mode:{L"fixed",L"dynamic"}) {
                if(std::wstring(ext)==L"vmdk" && std::wstring(mode)==L"fixed") continue;
                auto stem=std::wstring(ext)+L"-"+mode;
                verify(api,root/(stem+L"."+ext),root/(stem+L".raw"),512);
            }
        }
        std::cout<<"PASS VHD/VDI fixed and dynamic, VMDK monolithic sparse logical bytes\n";
        auto descriptor=root/L"external.vmdk";
        { std::ofstream out(descriptor); out<<"# Disk DescriptorFile\nRW 1024 FLAT \"missing-flat.vmdk\" 0\n"; }
        uint64_t descriptorId=42;
        require(api.openPath(descriptor,&descriptorId)==DU_UNSUPPORTED && descriptorId==0,"external VMDK refusal");
        fs::remove(descriptor);
        auto unicode=root/L"\u0414\u0438\u0441\u043a-\u05d1\u05d3\u05d9\u05e7\u05d4.vhdx";
        fs::copy_file(root/L"vhdx-dynamic.vhdx",unicode);
        verify(api,unicode,root/L"vhdx-dynamic.raw",512);
        fs::remove(unicode); // proves the image handle was released
        auto child=root/L"child-refusal.vhdx";
        fs::copy_file(root/L"child.avhdx",child);
        uint64_t id=42;
        require(api.openPath(child,&id)==DU_UNSUPPORTED && id==0,"parent refusal");
        fs::remove(child);
        auto bad=root/L"invalid.vhdx";
        { std::ofstream out(bad,std::ios::binary); out<<"not a virtual disk"; }
        require(api.openPath(bad,&id)==DU_IO && id==0,"malformed refusal");
        fs::remove(bad);
        require(api.openPath(root/L"missing.vhdx",&id)!=DU_OK && id==0,"missing image");
        // Deliberately do not call FreeLibrary: Native AOT is process-lifetime.
        std::cout<<"PASS native DLL export, Unicode, bounds, stale handle, parent and malformed refusal\n";
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"FAIL "<<e.what()<<" (Win32 error "<<GetLastError()<<")\n";
        return 1;
    }
}
