#pragma once

#include "iso_wcx/disc.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace iso_wcx {

// Windows WIMGAPI is provided by Windows itself. This implementation is
// inside ISO-WCX.wcx/.wcx64: no wimlib-imagex.exe, WIM mount, driver,
// redistributable codec DLL, or external helper is required at runtime.
class WimArchive final {
public:
    // selected_index != 0 restricts verification to one image index.
    // Only explicit panel opens may reuse a bounded, identity-checked
    // metadata snapshot. Verification and independent readers never do.
    explicit WimArchive(const std::filesystem::path& image,
                        std::uint32_t selected_index = 0,
                        ArchiveOpenProgress open_progress = {},
                        bool use_panel_cache = false);
    ~WimArchive();
    WimArchive(const WimArchive&) = delete;
    WimArchive& operator=(const WimArchive&) = delete;

    [[nodiscard]] const std::vector<Item>& items() const noexcept { return entries_; }
    [[nodiscard]] const std::string& format() const noexcept { return format_; }

    // Release read-only WIMGAPI handles before a WCX edit/rename. Image
    // metadata remains cached for panel listing; read() lazily reopens
    // sources only if they still match the original file identities.
    // Also called after initial enumeration so idle TC panels don't lock
    // WIM files against atomic replacement.
    void release_handles_for_edit();

    // Read the entire original file through WIMGAPI to the WCX transaction
    // callback. false means the WCX progress callback requested cancellation.
    bool read(std::size_t item_index,
              const std::function<bool(const std::uint8_t*, std::size_t)>& consumer);

private:
    struct Impl;
    struct Location {
        std::uint32_t image_index = 0;
        std::wstring image_path;
    };
    std::unique_ptr<Impl> api_;
    std::vector<Item> entries_;
    std::vector<Location> locations_;
    std::string format_;
    std::mutex read_mutex_;
};

} // namespace iso_wcx
