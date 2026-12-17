#pragma once
#ifdef _WIN32
#include "iso_wcx/discutils_native.h"
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace iso_wcx::discutils {
inline constexpr uint32_t required_abi=5;

// Copyable function table; the Windows loader pins its module for process lifetime.
// No function pointer is published until every required export and ABI is validated.
struct Api {
    du_abi_version_fn version{};
    du_open_read_fn open{};
    du_geometry_fn geometry{};
    du_read_fn read{};
    du_close_fn close{};
    du_partition_count_fn count{};
    du_fs_mount_fn mount{};
    du_fs_unmount_fn unmount{};
    du_fs_list_fn list{};
    du_fs_file_size_fn size{};
    du_fs_file_read_fn file_read{};
    du_edit_copy_fn edit_copy{};
    du_edit_copy_file_fn edit_file{};
    du_edit_batch_fn edit_batch{};
};

// Caller supplies a trusted absolute installation directory, never the CWD.
// This loader does not yet verify a signed release manifest.
std::optional<Api> load(const std::filesystem::path& installation_dir);

// One opaque disk handle, closed on destruction even after mount/read failure.
class Session {
public:
    explicit Session(Api api) noexcept : api_(api) {}
    ~Session() noexcept { (void)close(); }
    Session(const Session&)=delete;
    Session& operator=(const Session&)=delete;
    int32_t open(const std::filesystem::path& path);
    int32_t close() noexcept;
    uint64_t id() const noexcept { return id_; }
private:
    Api api_;
    uint64_t id_{};
};

struct Operation {
    uint32_t code{};
    std::wstring guest_path;
    std::filesystem::path payload;
};

// Adapter for future WCX F5/F7/Delete routing; output must be a new sibling
// image. Deliberately does not replace the original or enable a TC capability.
int32_t edit_batch(const Api& api,const std::filesystem::path& source,
    const std::filesystem::path& destination,uint32_t partition,uint32_t filesystem,
    const std::vector<Operation>& operations,du_batch_progress_fn callback,
    intptr_t context,uint32_t& failed_index);
}
#endif
