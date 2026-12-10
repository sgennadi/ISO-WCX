#pragma once
#ifdef _WIN32
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace iso_wcx::update {
using MemberBytes=std::optional<std::vector<std::uint8_t>>;

// Development-only Windows file primitive. Caller must hold an exclusive
// installation lock, own a trusted local NTFS directory and prevent any
// outside process from changing paths, including ancestors. Authenticate
// all payloads and durably retain verified old/new bytes separately first.
// This does not authorize installation or stop/restart any TC process.
// ReplaceFileW preserves destination security metadata; no ignore-ACL
// flags or reboot-time fallback are used. Process interruption and
// unexpected-byte detection are tested separately from power-loss safety.
MemberBytes read_offline_member(const std::filesystem::path& directory,
                               std::wstring_view name);
void change_offline_member(const std::filesystem::path& directory,
                           std::wstring_view name,
                           const MemberBytes& expected,
                           const MemberBytes& desired);
}
#endif
