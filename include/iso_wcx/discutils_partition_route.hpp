#pragma once

#include <cstdint>
#include <cstddef>
#include <optional>
#include <span>

namespace iso_wcx::discutils {

// Both readers must describe the same partition geometry in bytes.
// Their enumeration orders need not match. Reject ambiguous, overlapping,
// empty and out-of-bounds intervals instead of guessing a write target.
struct PartitionRange {
    std::uint64_t offset{};
    std::uint64_t length{};
    friend constexpr bool operator==(const PartitionRange&,const PartitionRange&)=default;
};

inline std::optional<std::uint32_t> match_partition(
    std::span<const PartitionRange> native,
    std::span<const PartitionRange> managed,
    std::size_t selected,
    std::uint64_t capacity,
    std::uint32_t sector) noexcept {
    if ((sector!=512 && sector!=4096) || !capacity || capacity%sector ||
        native.empty() || native.size()>4096 || native.size()!=managed.size() ||
        selected>=native.size()) return std::nullopt;

    const auto valid=[&](std::span<const PartitionRange> list) {
        for(std::size_t i=0;i<list.size();++i) {
            const auto& a=list[i];
            if (!a.length || a.offset%sector || a.length%sector ||
                a.offset>capacity || a.length>capacity-a.offset) return false;
            // Previous entries have already been checked for overflow.
            for(std::size_t j=0;j<i;++j) {
                const auto& b=list[j];
                if(a.offset<b.offset+b.length && b.offset<a.offset+a.length)
                    return false;
            }
        }
        return true;
    };
    if (!valid(native) || !valid(managed)) return std::nullopt;
    std::optional<std::uint32_t> index;
    for(std::size_t i=0;i<native.size();++i) {
        bool found=false;
        for(std::size_t j=0;j<managed.size();++j) {
            if(native[i]==managed[j]) {
                found=true;
                if(i==selected) index=static_cast<std::uint32_t>(j);
                break;
            }
        }
        if(!found) return std::nullopt;
    }
    return index;
}
}
