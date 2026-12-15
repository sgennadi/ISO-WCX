#pragma once
// Bounded boot-profile identity check. SHA-256 per FIPS 180-4.
// This is layout recognition, not signature verification or an execution policy.
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace iso_wcx::boot_profile {
using Digest=std::array<std::uint8_t,32>;
[[nodiscard]] constexpr Digest sha256(std::span<const std::uint8_t> input) {
    constexpr std::array<std::uint32_t,64> k{
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u};
    std::array<std::uint32_t,8> h{0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};
    const auto bit_length=std::uint64_t(input.size())*8u;
    const auto total=(input.size()/64u+1u+(input.size()%64u>=56u?1u:0u))*64u;
    for(std::size_t offset=0;offset<total;offset+=64u) {
        std::array<std::uint32_t,64> w{};
        for(std::size_t j=0;j<64u;++j) {
            const auto p=offset+j;
            const auto v=p<input.size()?input[p]:p==input.size()?0x80u:
                p>=total-8u?static_cast<unsigned>((bit_length>>(8u*(total-1u-p)))&0xffu):0u;
            w[j/4u]|=std::uint32_t(v)<<(8u*(3u-j%4u));
        }
        for(std::size_t i=16;i<64;++i) {
            const auto x=w[i-15],y=w[i-2];
            const auto s0=std::rotr(x,7)^std::rotr(x,18)^(x>>3);
            const auto s1=std::rotr(y,17)^std::rotr(y,19)^(y>>10);
            w[i]=w[i-16]+s0+w[i-7]+s1;
        }
        auto [a,b,c,d,e,f,g,z]=h;
        for(std::size_t i=0;i<64;++i) {
            const auto s1=std::rotr(e,6)^std::rotr(e,11)^std::rotr(e,25);
            const auto ch=(e&f)^((~e)&g);
            const auto t1=z+s1+ch+k[i]+w[i];
            const auto s0=std::rotr(a,2)^std::rotr(a,13)^std::rotr(a,22);
            const auto maj=(a&b)^(a&c)^(b&c);
            const auto t2=s0+maj;
            z=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
        }
        h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=z;
    }
    Digest digest{};
    for(std::size_t i=0;i<digest.size();++i)
        digest[i]=static_cast<std::uint8_t>(h[i/4u]>>(8u*(3u-i%4u)));
    return digest;
}
static_assert(sha256(std::array<std::uint8_t,3>{'a','b','c'})==Digest{
    0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
    0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad});
static_assert(sha256(std::span<const std::uint8_t>{})==Digest{
    0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
    0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55});
inline constexpr std::size_t grub2_mbr_code_bytes=432u;
// Independently installed Ubuntu grub-pc-bin 2.12-1ubuntu7.3,
// CI run 49523849281 / job 152470131809; all four original boots passed.
// Only the first 432 immutable bytes are hashed, never embedded loader code.
inline constexpr Digest grub2_ubuntu_212{
    0xfd,0x0e,0xa3,0x59,0x6e,0xdd,0xaf,0x55,0x24,0x56,0xc8,0xee,0x82,0x3e,0x10,0x8c,
    0x4b,0xc1,0x6d,0x1e,0xff,0xba,0xb9,0x65,0x46,0x26,0xc3,0xed,0x3c,0xf6,0x24,0x76};
[[nodiscard]] inline bool known_grub2_mbr(std::span<const std::uint8_t> bytes) {
    return bytes.size()>=grub2_mbr_code_bytes &&
        sha256(bytes.first(grub2_mbr_code_bytes))==grub2_ubuntu_212;
}
[[nodiscard]] inline std::string hex(const Digest& digest) {
    constexpr char digits[]="0123456789abcdef";
    std::string result;result.reserve(64);
    for(auto b:digest){result+=digits[b>>4];result+=digits[b&15u];}
    return result;
}
} // namespace iso_wcx::boot_profile
