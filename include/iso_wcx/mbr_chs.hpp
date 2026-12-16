#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

namespace iso_wcx::mbr_chs {
using Triplet=std::array<std::uint8_t,3>;
using Fields=std::array<Triplet,4>;
using Lbas=std::array<std::uint64_t,4>;
enum class Result { unmatched, matched, ambiguous };

// The mastering geometry is not stored separately in an MBR.
// A clamped CHS endpoint represents the last addressable sector.
inline Triplet encode(std::uint64_t lba,unsigned heads,unsigned sectors,unsigned overflow) {
    if(lba/(heads*sectors)>1023) {
        if(overflow==1)return {0xfe,0xff,0xff};
        if(overflow==2)return {0xff,0xff,0xff};
        lba=1024ull*heads*sectors-1;
    }
    const auto cylinder=lba/(heads*sectors);
    return {static_cast<std::uint8_t>((lba/sectors)%heads),
            static_cast<std::uint8_t>((lba%sectors+1)|((cylinder>>2)&0xc0u)),
            static_cast<std::uint8_t>(cylinder&0xffu)};
}

inline Result relocate(const Fields& old,const Lbas& before,const Lbas& after,Fields& updated) {
    if(std::all_of(old.begin(),old.end(),[&](const auto& value){
        return value==old[0] && (value==Triplet{0xfe,0xff,0xff} ||
                                 value==Triplet{0xff,0xff,0xff});
    })) {updated=old;return Result::matched;}

    auto result=Result::unmatched;
    const auto consider=[&](unsigned heads,unsigned sectors) {
        for(unsigned overflow=0;overflow<3;++overflow) {
            Fields candidate{};
            bool match=true;
            for(unsigned i=0;i<4;++i) {
                if(encode(before[i],heads,sectors,overflow)!=old[i]) {match=false;break;}
                candidate[i]=encode(after[i],heads,sectors,overflow);
            }
            if(!match)continue;
            if(result==Result::matched && updated!=candidate) {
                result=Result::ambiguous;return;
            }
            updated=candidate;result=Result::matched;
        }
    };
    // Preserve previously recognized mastering geometries, including their
    // ambiguity checks. For other media infer geometry from all four CHS/LBA
    // pairs, including the final saturated entry on the reported Dell ISO.
    for(const auto& [heads,sectors]:
        std::array<std::pair<unsigned,unsigned>,3>{{{64,32},{255,63},{16,63}}}) {
        consider(heads,sectors);
        if(result==Result::ambiguous)return result;
    }
    if(result!=Result::unmatched)return result;
    for(unsigned sectors=1;sectors<=63;++sectors)
        for(unsigned heads=1;heads<=256;++heads) {
            consider(heads,sectors);
            if(result==Result::ambiguous)return result;
        }
    return result;
}
} // namespace iso_wcx::mbr_chs
