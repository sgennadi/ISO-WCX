#include "iso_wcx/update_worker_package.hpp"
#ifdef _WIN32
#include "iso_wcx/update_policy.hpp"
#include "iso_wcx/signed_update.hpp"
#include <stdexcept>
#include <array>
#include <algorithm>

namespace iso_wcx::update {
namespace {
constexpr std::size_t max_zip=64u*1024u*1024u;
void need(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
bool canonical_tag(std::string_view tag) {
    const auto v=parse_version(tag);
    return v && tag=="v"+std::to_string(v->major)+"."+std::to_string(v->minor)+"."+std::to_string(v->patch);
}
bool digest_text(std::string_view digest) {
    return digest.size()==64 && std::all_of(digest.begin(),digest.end(),[](char c) {
        return (c>='0' && c<='9') || (c>='a' && c<='f');
    });
}
std::vector<PackageMember> verify_one(ReleaseProof proof,std::string_view tag,
    std::string_view digest,DownloadTrust trust,std::string_view pin) {
    need(!proof.zip.empty() && proof.zip.size()<=max_zip,"invalid worker archive size");
    need(!proof.manifest.empty() && proof.manifest.size()<=16384,
         "invalid worker release manifest size");
    need(digest_text(digest),"invalid approved SHA-256");
    if(trust==DownloadTrust::signed_manifest) {
        std::array<std::uint8_t,64> key{};
        need(signed_update::decode_public_key(pin,key),"invalid embedded release key");
        need(signed_update::verify_p256_sha256(proof.manifest,proof.signature,key),
             "worker release signature verification failed");
    } else {
        need(trust==DownloadTrust::checksum_only,"worker update not authorized");
        // An unpinned signature does not authenticate the publisher.
        // Its presence never upgrades checksum-only consent to signed trust.
        need(proof.signature.empty() || proof.signature.size()==64,
             "invalid optional signature size");
    }
    const auto manifest=std::string_view(
        reinterpret_cast<const char*>(proof.manifest.data()),proof.manifest.size());
    const auto expected=checksum(manifest,"ISO-WCX-"+std::string(tag)+".zip");
    need(expected && *expected==digest,"manifest differs from approved archive digest");
    need(worker_sha256(proof.zip)==digest,"worker archive digest mismatch");
    return decode_stable_package(proof.zip,tag);
}
std::string_view extensions(const std::vector<PackageMember>& members) {
    // The strict decoder has already validated every INF key and list.
    // Refuse automatic association changes on a schema/extension change.
    for(const auto& m:members)if(m.name=="pluginst.inf") {
        auto text=std::string_view(reinterpret_cast<const char*>(m.bytes.data()),m.bytes.size());
        constexpr std::string_view key="\ndefaultextension=";
        auto at=text.find(key);
        need(at!=text.npos,"missing verified extension list");
        text.remove_prefix(at+key.size());
        return text.substr(0,text.find_first_of("\r\n"));
    }
    throw std::runtime_error("missing verified INF");
}
}
std::string worker_sha256(std::span<const std::uint8_t> bytes) {
    need(!bytes.empty() && bytes.size()<=max_zip,"invalid worker hash input");
    struct Crypto {
        BCRYPT_ALG_HANDLE alg=nullptr;
        BCRYPT_HASH_HANDLE hash=nullptr;
        ~Crypto(){if(hash)BCryptDestroyHash(hash);if(alg)BCryptCloseAlgorithmProvider(alg,0);}
    } c;
    need(BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&c.alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)),
         "worker SHA-256 unavailable");
    need(BCRYPT_SUCCESS(BCryptCreateHash(c.alg,&c.hash,nullptr,0,nullptr,0,0)),
         "cannot initialize worker SHA-256");
    need(BCRYPT_SUCCESS(BCryptHashData(c.hash,const_cast<PUCHAR>(bytes.data()),
        static_cast<ULONG>(bytes.size()),0)),"cannot hash worker archive");
    std::array<UCHAR,32> out{};
    need(BCRYPT_SUCCESS(BCryptFinishHash(c.hash,out.data(),static_cast<ULONG>(out.size()),0)),
         "cannot finish worker SHA-256");
    constexpr char hex[]="0123456789abcdef";
    std::string result;
    result.reserve(64);
    for(auto b:out){result+=hex[b>>4];result+=hex[b&15];}
    return result;
}
VerifiedPackagePair verify_worker_packages(
    const ApprovedUpgrade& approval,std::string_view installed_tag,
    std::string_view embedded_pin,ReleaseProof previous,ReleaseProof candidate) {
    need(canonical_tag(installed_tag) && canonical_tag(approval.previous_tag) &&
         canonical_tag(approval.candidate_tag) && installed_tag==approval.previous_tag,
         "worker previous version mismatch");
    need(newer(*parse_version(approval.candidate_tag),*parse_version(installed_tag)),
         "worker candidate must be a newer Stable version");
    const auto trust=stable_download_trust(embedded_pin,approval.checksum_only_consent);
    need(trust!=DownloadTrust::deny,"worker trust policy denied upgrade");
    auto old=verify_one(previous,approval.previous_tag,approval.previous_sha256,trust,embedded_pin);
    auto next=verify_one(candidate,approval.candidate_tag,approval.candidate_sha256,trust,embedded_pin);
    need(extensions(old)==extensions(next),"changed extension list requires normal INF install");
    return {std::move(old),std::move(next)};
}
}
#endif
