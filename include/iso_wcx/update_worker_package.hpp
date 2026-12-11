#pragma once
#ifdef _WIN32
#include "iso_wcx/update_package.hpp"
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace iso_wcx::update {
struct ReleaseProof {
    std::span<const std::uint8_t> zip,manifest,signature;
};
struct ApprovedUpgrade {
    std::string previous_tag,candidate_tag;
    std::string previous_sha256,candidate_sha256;
    bool checksum_only_consent=false;
};
struct VerifiedPackagePair {
    std::vector<PackageMember> previous,candidate;
};

// Reverify exact approved release bytes inside the offline worker before
// staging or modifying any installed member. A nonempty embedded key
// requires valid signatures for BOTH archives; never downgrade to hashes.
// The caller MUST obtain approval and its digest values through an
// authenticated handoff, not from the recovery directory or CLI alone.
// installed_tag and embedded_pin come from the trusted running worker,
// not the downloaded ZIP. This function makes no writes or trust prompts.
VerifiedPackagePair verify_worker_packages(
    const ApprovedUpgrade& approval,std::string_view installed_tag,
    std::string_view embedded_pin,ReleaseProof previous,ReleaseProof candidate);
std::string worker_sha256(std::span<const std::uint8_t> bytes);
}
#endif
