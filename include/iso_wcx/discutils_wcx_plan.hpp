#pragma once
#include "iso_wcx/archive_edit.hpp"
#include "iso_wcx/discutils_partition_route.hpp"

namespace iso_wcx::discutils {
struct PlannedOperation {
    std::uint32_t code{};
    std::string guest_path; // UTF-8, relative slash-separated
    std::filesystem::path payload;
};
struct WcxEditPlan {
    std::uint64_t capacity{};
    std::uint32_t sector{}, partition{}, filesystem{};
    std::vector<PartitionRange> ranges;
    std::vector<PlannedOperation> operations;
};
// Read-only preflight. The checked DLL batch must independently validate the
// complete geometry under its locked source before this plan may be executed.
// No archive dispatch or production capability is enabled here.
WcxEditPlan plan_vhdx_wcx_edit(const std::filesystem::path& image,
                              const std::vector<ArchiveChange>& changes);
}
