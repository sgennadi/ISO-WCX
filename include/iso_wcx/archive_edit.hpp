#pragma once
#include <cstdint>
#include <filesystem>
#include <utility>
#include <functional>
#include <string>
#include <set>
#include <vector>
#include <stdexcept>
namespace iso_wcx {
struct EditUnsupported : std::runtime_error { using std::runtime_error::runtime_error; };
struct EditCancelled : std::runtime_error { EditCancelled():runtime_error("operation cancelled"){} };
// Internal pre-staging signal: the bounded writable Type-1 allocator
// found valid file runs, but the optical plan needs additional records.
// Only the ordinary ISO/UDF metadata coordinator may retry this case.
struct EditSharedFragmentationRequired : EditUnsupported {
    EditSharedFragmentationRequired():
        EditUnsupported("shared payload needs fragmented ISO Level-3 planning"){}
};
struct ArchiveChange {
    std::string path; // UTF-8, relative, slash-separated
    std::filesystem::path source; // empty for removal or directory creation
    bool remove = false;
    bool directory = false;
};
using EditProgress = std::function<bool()>;
void edit_iso(const std::filesystem::path&, const std::vector<ArchiveChange>&, const EditProgress& = {});
// Optional staged-image validator. It runs after UDF readback verification,
// before the original image is atomically replaced, for ISO/UDF bridges.
using EditStageValidator = std::function<void(const std::filesystem::path&)>;
// Immutable physical [start,length] spans owned by ISO9660/El Torito.
// For Bridge writes, keep these sectors unavailable to the UDF bitmap
// allocator, even if the UDF bitmap advertises them as free. The staged
// image validator remains mandatory independently of this preflight.
using EditProtectedRanges =
    std::vector<std::pair<std::uint64_t,std::uint64_t>>;
// Result of the synchronous fixed-size Type-1 allocator reservation.
// The ISO plan owns this object until its staged-image callback returns.
struct FixedIsoMetadataReservation {
    std::uint64_t limit_lba=0; // exclusive common optical volume boundary
    std::uint64_t first_lba=0; // allocator-selected absolute sector
    // Existing RRIP Level-3 directories have enough record capacity
    // and all path tables remain unchanged. No new optical blocks
    // are allocated; the staged callback proves the exact original tree.
    bool reuse_existing_tree=false;
};
// Explicit coordinator contract: old shared data remains immutable.
struct CoordinatedIsoUpdate {
    std::set<std::string> shared_replacements;
    std::set<std::string> shared_deletions;
    std::set<std::string> shared_additions;
    std::set<std::string> shared_directories;
    // Fixed-size writable physical Type-1 shared regular-file edits.
    // Replace in newly allocated blocks or unlink; retain the old
    // payload bytes through the optical byte-preservation check.
    // An existing FE survives replacement, but not deletion.
    bool type1_fixed_shared_existing=false;
    // Fixed-size shared file/directory creation. Reuse existing optical
    // directory capacity, or reserve fresh ISO metadata in the UDF map.
    // Combined with fixed_shared_existing only in a reserved tree
    // remaster for existing fragmented regular files.
    bool type1_fixed_shared_add=false;
    // The reserved optical tree has capacity for a bounded ShortAD
    // chain; new shared payloads may use noncontiguous physical runs.
    bool type1_fragmented_payload=false;
    // A fully expanded mixed Sparable subtree deletion. The strict
    // allocator must prove every descendant is explicitly deleted.
    bool type1_fixed_recursive_delete=false;
    // Explicit fixed-size partition envelope authorization, separate
    // from ROM/VAT growth. No partition table or partition payload may
    // change, even if the UDF allocator advertises those blocks as free.
    bool type1_fixed_partitioned=false;
    FixedIsoMetadataReservation* type1_fixed_metadata=nullptr;
    // Only for sequential mirrored-tree mastering: independently
    // expanded, canonical directory/file removals, including roots.
    // shared_deletions retains the explicit user selections.
    std::set<std::string> vat_tree_deletions;
    // VAT-only remaster with no UDF namespace mutations. The unmapped
    // reservation contains a new ISO directory tree/path tables and,
    // for this mode only, independent ISO replacement payloads.
    bool vat_iso_only_remaster=false;
    // Mixed VAT mastering uses one UDF append plan plus one ISO tree.
    // Private UDF requests have separate exact authorizations; they
    // must not be marked shared (which would force external payloads).
    bool vat_mixed_remaster=false;
    std::set<std::string> vat_private_replacements;
    std::set<std::string> vat_private_deletions;
    std::set<std::string> vat_private_additions;
    std::set<std::string> vat_private_directories;
    std::uint64_t iso_metadata_blocks=0;
    // Independently bounded ISO-only payload sectors, not counted
    // against the directory/path-table memory budget.
    std::uint64_t iso_payload_blocks=0;
    EditProtectedRanges metadata_writes;
};
// UDF Type-1 Preview: plain-UDF writes by default. Bridge writes are opt-in
// and MUST supply an ISO/El Torito protection validator.
void edit_udf(const std::filesystem::path&, const std::vector<ArchiveChange>&,
              const EditProgress& = {}, bool allow_bridge = false,
              const EditStageValidator& = {},
              const EditProtectedRanges& = {},
              const CoordinatedIsoUpdate* = nullptr,
              bool bounded_partitioned_bridge = false,
              std::uint64_t mbr_append_alignment_blocks = 0,
              std::uint64_t gpt_append_trailer_blocks = 0);
// Read-only proof for fixed-length ISO-only patches in a sequential VAT
// bridge. Reuse the strict VAT input parser; never authorize UDF sectors.
void validate_udf_vat_iso_payloads(const std::filesystem::path&,
              const EditProtectedRanges&,std::uint64_t gpt_trailer_blocks,
              const EditProgress& = {});
// Transactional native FAT12/16/32 editor: exact raw/fixed VHD filesystems.
void edit_dynamic_vhd(const std::filesystem::path&,
                      const std::vector<ArchiveChange>&,
                      const EditProgress& = {});
// Native fixed/fully-allocated VHDX FAT write Preview: physical block
// mapping, independent full logical readback and atomic source replacement.
void edit_fixed_vhdx(const std::filesystem::path&,
                     const std::vector<ArchiveChange>&,
                     const EditProgress& = {});
// Transactional native FAT12/16/32 editor, including VHD/VHDX dispatch.
void edit_fat(const std::filesystem::path&, const std::vector<ArchiveChange>&, const EditProgress& = {});
// Content-based ISO/Joliet, ISO/UDF Bridge and UDF-only dispatch.
void edit_optical(const std::filesystem::path&, const std::vector<ArchiveChange>&, const EditProgress& = {});
#ifdef _WIN32
// Stage label and overall 0..100 percentage for WCX pack-progress callbacks.
// This is an independent, optional observer; the cancellation contract is
// identical to EditProgress. Called by WIMGAPI worker callbacks when active.
using WimEditStatus = std::function<bool(const wchar_t*, unsigned)>;
void edit_wim(const std::filesystem::path&, const std::vector<ArchiveChange>&,
              const EditProgress& = {}, const WimEditStatus& = {});
#endif
std::string edit_path(std::string path);
}
