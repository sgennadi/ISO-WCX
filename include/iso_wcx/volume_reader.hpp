#pragma once
#include <array>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <string_view>
#include <vector>

namespace iso_wcx {
// Common read-only filesystem interface. Never resolves host paths or writes
// to a disk image. All paths must first be discovered by list().
struct VolumeNamedStream {
    std::string name;
    std::uint64_t size = 0;
    friend bool operator==(const VolumeNamedStream&,const VolumeNamedStream&)=default;
};
struct VolumeFile {
    std::string path;
    std::uint64_t size = 0;
    std::uint32_t first_cluster = 0;
    bool directory = false;
    std::uint32_t dos_time = 0;
    std::uint32_t attributes = 0;
    // Native timestamp tuple. NTFS supplies FILE_NAME creation,
    // modification, MFT-change and access times; other readers leave zeroes.
    std::array<std::uint64_t,4> filesystem_times{};
    // Named NTFS $DATA streams only. The default stream remains size/extract().
    std::vector<VolumeNamedStream> named_streams{};
};
class VolumeReader {
public:
    virtual ~VolumeReader() = default;
    virtual std::vector<VolumeFile> list() = 0;
    virtual void extract(std::string_view path, std::ostream& output) = 0;
    // Returns false when this reader does not support named streams. Stream
    // names remain separate from guest paths and are never host-resolved.
    virtual bool extract_named_stream(std::string_view,std::string_view,
                                      std::ostream&) { return false; }
};
} // namespace iso_wcx
