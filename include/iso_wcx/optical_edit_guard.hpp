#pragma once
// Reusable pre-commit protected-region verifier for ISO/UDF/boot images.
// Native WCX edit transactions use this to preserve immutable structures
// regardless of whether their editable filesystem is ISO9660 or UDF.
#include "iso_wcx/archive_edit.hpp"
#include "iso_wcx/optical_async_verify.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <utility>
#include <vector>

namespace iso_wcx {
class OpticalEditGuard final {
public:
    explicit OpticalEditGuard(std::uint64_t physical_size)
        :size_(physical_size) {}

    void protect(std::uint64_t start,std::uint64_t bytes) {
        if(start>size_ || bytes>size_-start)
            throw EditUnsupported("optical protection range exceeds image size");
        if(!bytes)return;
        if(ranges_.size()>=200000)
            throw EditUnsupported("too many immutable optical regions");
        ranges_.emplace_back(start,bytes);
    }

    void verify(const std::filesystem::path& original,
                const std::filesystem::path& staged,
                const EditProgress& progress = {}) const {
        verify_ranges(original,staged,progress,false);
    }

    // A plain ISO9660/Joliet rebuild appends new filesystem records after the
    // original image. Validate unchanged immutable ranges within the original
    // prefix while permitting only growth, never truncation. All staging still
    // occurs in a private transaction followed by an atomic commit.
    void verify_appended(const std::filesystem::path& original,
                         const std::filesystem::path& staged,
                         const EditProgress& progress = {}) const {
        verify_ranges(original,staged,progress,true);
    }

private:
    void verify_ranges(const std::filesystem::path& original,
                       const std::filesystem::path& staged,
                       const EditProgress& progress,bool allow_growth) const {
        const auto original_size=std::filesystem::file_size(original);
        const auto staged_size=std::filesystem::file_size(staged);
        if(original_size!=size_ ||
           (allow_growth ? staged_size<size_ : staged_size!=size_))
            throw EditUnsupported("staged optical size differs from original");
        auto protected_ranges=ranges_;
        std::sort(protected_ranges.begin(),protected_ranges.end());
        std::vector<std::pair<std::uint64_t,std::uint64_t>> merged;
        for(const auto& [begin,length]:protected_ranges) {
            // All protected ranges were validated before storage.
            if(!merged.empty() &&
               begin<=merged.back().first+merged.back().second) {
                merged.back().second=std::max(
                    merged.back().first+merged.back().second,begin+length)
                    -merged.back().first;
            } else merged.emplace_back(begin,length);
        }
#ifdef _WIN32
        // Default Windows backend; set ISO_WCX_OPTICAL_ASYNC_VERIFY=0 to use serial.
        // The same merged byte ranges, exact comparison and cancellation
        // contract apply to both paths. Fall back only on reader setup;
        // any read failure or mismatch after submission remains fatal.
        if(optical_async_detail::enabled() &&
           optical_async_detail::verify(original,staged,merged,progress))
            return;
#endif
        std::ifstream source,copy;
        // Keep open, verification and cleanup in the same explicit scope.
        try {
            source.open(original,std::ios::binary);
            copy.open(staged,std::ios::binary);
            if(!source||!copy)
                throw EditUnsupported("cannot reopen staged optical image");
            // Do not allocate multi-megabyte buffers on the Win32 WCX call
            // stack. Windows worker threads often have 1 MiB reserved stack;
            // two 1 MiB std::array buffers caused STATUS_STACK_OVERFLOW in CI.
            // Dynamic buffers are independent of TC's stack size and keep
            // cancellation checks at each bounded read.
            // Small metadata-only verifications need only their actual
            // extent size. Large protected prefixes use 4 MiB reads to
            // reduce stream operations and UI cancellation callback traffic.
            // No gaps are authorized or skipped: the merged spans remain
            // the exact byte-for-byte verification contract.
            constexpr std::uint64_t max_buffer=4u*1024u*1024u;
            std::uint64_t longest=0;
            for(const auto& range:merged)longest=std::max(longest,range.second);
            const auto buffer_size=static_cast<std::size_t>(
                std::min(max_buffer,longest));
            std::vector<char> original_bytes(buffer_size);
            std::vector<char> staged_bytes(buffer_size);
            for(const auto& [begin,length]:merged) {
                source.clear();copy.clear();
                source.seekg(static_cast<std::streamoff>(begin));
                copy.seekg(static_cast<std::streamoff>(begin));
                if(!source||!copy)
                    throw EditUnsupported("cannot seek protected optical extent");
                auto remaining=length;
                while(remaining) {
                    if(progress && !progress())throw EditCancelled();
                    const auto amount=static_cast<std::streamsize>(
                        std::min<std::uint64_t>(remaining,original_bytes.size()));
                    source.read(original_bytes.data(),amount);
                    copy.read(staged_bytes.data(),amount);
                    if(!source||!copy ||
                       std::memcmp(original_bytes.data(),staged_bytes.data(),
                                   static_cast<std::size_t>(amount))!=0)
                        throw EditUnsupported(
                            "staged writer changed protected ISO/El Torito data");
                    remaining-=static_cast<std::uint64_t>(amount);
                }
            }
        } catch(...) {
            if(copy.is_open())copy.close();
            if(source.is_open())source.close();
            throw;
        }
        copy.close();
        source.close();
    }

    std::uint64_t size_;
    std::vector<std::pair<std::uint64_t,std::uint64_t>> ranges_;
};

// An already authorized, sorted replacement plan. A span describes exact
// literal metadata, while a source file describes an entire replacement.
struct OpticalOverlay {
    std::uint64_t at,bytes;
    const std::filesystem::path* source;
    std::span<const unsigned char> field;
};

// Compare every staged byte, in physical order, against either the original
// image, a replacement file or exact metadata. No digest shortcut or skipped
// immutable span. The independent metadata parser remains a separate gate.
// A single forward scan avoids revisiting the stage after reading its gaps.
inline void verify_optical_overlay(const std::filesystem::path& original,
                                  const std::filesystem::path& staged,
                                  std::uint64_t size,
                                  std::span<const OpticalOverlay> overlays,
                                  const EditProgress& progress = {},
                                  std::uint64_t final_size=0,
                                  std::uint64_t insertion_at=std::numeric_limits<std::uint64_t>::max()) {
    // Default growth appends zero space. Explicit insertion maps every
    // original suffix byte to its shifted physical position.
    if(!final_size)final_size=size;
    if(insertion_at==std::numeric_limits<std::uint64_t>::max())insertion_at=size;
    if(insertion_at>size || final_size<size || std::filesystem::file_size(original)!=size ||
       std::filesystem::file_size(staged)!=final_size ||
       final_size>static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()))
        throw EditUnsupported("staged optical size differs from original");
    std::uint64_t end=0;
    for(const auto& overlay:overlays) {
        if(!overlay.bytes || overlay.at<end || overlay.at>final_size ||
           overlay.bytes>final_size-overlay.at ||
           (overlay.source ? !overlay.field.empty() : overlay.field.size()!=overlay.bytes))
            throw EditUnsupported("invalid optical overlay verification plan");
        end=overlay.at+overlay.bytes;
    }
    // All three streams exist outside the guarded scope. Explicitly close
    // them on cancellation, mismatch, failed opens or allocation failures,
    // including Windows sanitizer builds where unwinding leaked handles.
    std::ifstream source,copy,replacement;
    const auto close_streams=[&] {
        if(replacement.is_open())replacement.close();
        if(copy.is_open())copy.close();
        if(source.is_open())source.close();
    };
    try {
        source.open(original,std::ios::binary);
        copy.open(staged,std::ios::binary);
        if(!source||!copy)throw EditUnsupported("cannot reopen staged optical image");
        constexpr std::uint64_t chunk=4u*1024u*1024u;
        const auto capacity=static_cast<std::size_t>(std::min(size,chunk));
        std::vector<char> expected(capacity),actual(capacity);
        const auto tick=[&] {
            if(progress && !progress())throw EditCancelled();
        };
        const auto compare_stream=[&](std::istream& input,std::uint64_t length,
                                      const char* mismatch) {
            while(length) {
                tick();
                const auto amount=static_cast<std::streamsize>(
                    std::min<std::uint64_t>(length,capacity));
                input.read(expected.data(),amount);
                copy.read(actual.data(),amount);
                if(!input||!copy||input.gcount()!=amount||copy.gcount()!=amount||
                   std::memcmp(expected.data(),actual.data(),
                               static_cast<std::size_t>(amount))!=0)
                    throw EditUnsupported(mismatch);
                length-=static_cast<std::uint64_t>(amount);
            }
        };
        const auto compare_gap=[&](std::uint64_t at,std::uint64_t length) {
            const auto shift=final_size-size;
            const auto insert_end=insertion_at+shift;
            while(length) {
                if(at<insertion_at || at>=insert_end) {
                    const auto old_at=at<insertion_at?at:at-shift;
                    const auto boundary=at<insertion_at?insertion_at:final_size;
                    const auto count=std::min(length,boundary-at);
                    source.seekg(static_cast<std::streamoff>(old_at));
                    if(!source)throw EditUnsupported("cannot seek protected optical extent");
                    compare_stream(source,count,
                        "staged writer changed protected ISO/El Torito data");
                    at+=count;length-=count;
                } else {
                    tick();
                    const auto amount=static_cast<std::streamsize>(
                        std::min<std::uint64_t>({length,insert_end-at,capacity}));
                    copy.read(actual.data(),amount);
                    if(!copy || copy.gcount()!=amount ||
                       !std::all_of(actual.begin(),actual.begin()+amount,
                           [](char b){return b==0;}))
                        throw EditUnsupported("staged optical inserted gap is not zero");
                    at+=static_cast<std::uint64_t>(amount);
                    length-=static_cast<std::uint64_t>(amount);
                }
            }
        };
        std::uint64_t cursor=0;
        for(const auto& overlay:overlays) {
            compare_gap(cursor,overlay.at-cursor);
            if(overlay.source) {
                replacement.clear();
                replacement.open(*overlay.source,std::ios::binary);
                if(!replacement)throw EditUnsupported("cannot reopen ISO replacement source");
                compare_stream(replacement,overlay.bytes,
                               "staged hybrid file differs from its F5 source");
                // Also reject a source that grew after the staging pass.
                if(replacement.peek()!=std::char_traits<char>::eof() || replacement.bad())
                    throw EditUnsupported("ISO replacement source grew or became unreadable");
                replacement.close();
            } else {
                auto field=overlay.field;
                while(!field.empty()) {
                    tick();
                    const auto amount=std::min(field.size(),capacity);
                    copy.read(actual.data(),static_cast<std::streamsize>(amount));
                    if(!copy || copy.gcount()!=static_cast<std::streamsize>(amount) ||
                       std::memcmp(actual.data(),field.data(),amount)!=0)
                        throw EditUnsupported("staged ISO directory size field differs from plan");
                    field=field.subspan(amount);
                }
            }
            cursor=overlay.at+overlay.bytes;
        }
        compare_gap(cursor,final_size-cursor);
        if(copy.peek()!=std::char_traits<char>::eof() || copy.bad())
            throw EditUnsupported("staged optical size differs from original");
    } catch(...) {
        close_streams();
        throw;
    }
    close_streams();
}

} // namespace iso_wcx
