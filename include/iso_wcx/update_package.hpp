#pragma once
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace iso_wcx::update {
struct PackageMember {
    std::string name;
    std::vector<std::uint8_t> bytes;
};

// Strict decoder for our flat Stable installable ZIP schema. No disk writes,
// DLL loads or execution. The caller MUST authenticate the entire archive
// according to the configured update trust policy before calling this.
// This does not authenticate the publisher or check Windows VERSIONINFO.
std::vector<PackageMember> decode_stable_package(
    std::span<const std::uint8_t> archive, std::string_view expected_tag);
}
