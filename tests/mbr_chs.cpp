#include "iso_wcx/mbr_chs.hpp"
#include <iostream>
using namespace iso_wcx::mbr_chs;

int main() {
    const Lbas before{64,5802735,5802736,5843695};
    const Fields original{{{0x02,0x01,0x00},{0x83,0xd0,0xfa},
                           {0x83,0xd1,0xfa},{0xb1,0xe0,0xff}}};
    Fields expected{},output{};
    auto check=[&](const Lbas& from,const Fields& bytes,const Lbas& to) {
        for(unsigned i=0;i<4;++i)expected[i]=encode(to[i],178,32,0);
        return relocate(bytes,from,to,output)==Result::matched && output==expected;
    };
    Lbas after=before;
    for(unsigned i=1;i<4;++i)after[i]+=64;
    if(!check(before,original,after))return 1;
    const auto first=output;
    Lbas saturated=after;
    for(unsigned i=1;i<4;++i)saturated[i]+=40000;
    if(!check(after,first,saturated) || output[1]!=Triplet{0xb1,0xe0,0xff})return 2;
    const auto second=output;
    auto later=saturated;
    for(unsigned i=1;i<4;++i)later[i]+=4096;
    if(!check(saturated,second,later))return 3;
    auto damaged=original;damaged[2][1]^=1;
    if(relocate(damaged,before,after,output)!=Result::unmatched)return 4;
    for(unsigned i=0;i<4;++i)
        if(encode(before[i],178,32,0)!=original[i])return 5;
    std::cout<<"PASS: exact Dell T560 CHS, relocation across cylinder 1023, repeat growth and corrupt geometry refusal\n";
}
