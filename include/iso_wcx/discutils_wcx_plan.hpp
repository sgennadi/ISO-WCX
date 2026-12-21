#pragma once
#include "iso_wcx/archive_edit.hpp"
#include "iso_wcx/discutils_partition_route.hpp"
#include <array>

namespace iso_wcx { class VirtualDiskReader; }
namespace iso_wcx::discutils {
struct PlannedOperation {
    std::uint32_t code{};
    std::string guest_path; // UTF-8, relative slash-separated
    std::filesystem::path payload;
};
struct PlannedEntry {
    std::string path;
    std::uint64_t size{};
    bool directory{};
    friend bool operator==(const PlannedEntry&,const PlannedEntry&)=default;
};
struct PlannedMetadata {
    std::string path;
    std::uint32_t dos_time{}, attributes{};
    std::array<std::uint64_t,4> filesystem_times{};
    friend bool operator==(const PlannedMetadata&,const PlannedMetadata&)=default;
};
struct PlannedNamedStream {
    std::string path, name;
    std::uint64_t size{};
    friend bool operator==(const PlannedNamedStream&,const PlannedNamedStream&)=default;
};
struct WcxEditPlan {
    std::uint64_t capacity{};
    std::uint32_t sector{}, partition{}, filesystem{};
    std::vector<PartitionRange> ranges;
    std::vector<PlannedOperation> operations;
    std::vector<PlannedEntry> expected_entries;
    // Metadata outside operation targets and their ancestors. Ancestors can
    // legitimately change when the set of children changes.
    std::vector<PlannedMetadata> unchanged_metadata;
    // Exact named NTFS streams for every entry that remains after the batch.
    // These streams are read-only evidence and are never edit targets.
    std::vector<PlannedNamedStream> expected_named_streams;
};
// Read-only preflight. The checked DLL batch must independently validate the
// complete geometry under its locked source before this plan may be executed.
// No archive dispatch or production capability is enabled here.
WcxEditPlan plan_vhdx_wcx_edit(const std::filesystem::path& image,
                              const std::vector<ArchiveChange>& changes,
                              bool infer_delete_type=false);
WcxEditPlan plan_vhdx_wcx_edit(VirtualDiskReader& disk,
                              const std::vector<ArchiveChange>& changes,
                              bool infer_delete_type=false);
// Independent native readback: complete partition geometry and selected tree,
// plus exact bytes of each written default stream. Caller must lock payloads.
// Returns false on a semantic mismatch; parser/IO errors can throw.
bool verify_vhdx_wcx_stage(const std::filesystem::path& image,const WcxEditPlan& plan);
bool verify_vhdx_wcx_stage(VirtualDiskReader& disk,const WcxEditPlan& plan);
// Transaction gate: additionally compare every logical byte outside the
// selected partition, unchanged listed default and named streams, and stable
// listed metadata against the still-locked original. Container allocation
// metadata may differ. Progress returns false to cancel.
using ProtectedReadbackProgress=std::function<bool(std::uint64_t,std::uint64_t)>;
bool verify_vhdx_wcx_stage(VirtualDiskReader& original,VirtualDiskReader& staged,
                          const WcxEditPlan& plan,const ProtectedReadbackProgress& progress={});
}
