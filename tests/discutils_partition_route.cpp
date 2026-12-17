#include "iso_wcx/discutils_partition_route.hpp"
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
using namespace iso_wcx::discutils;
void require(bool ok,const char* what) {
    if(!ok) {std::cerr<<"FAIL "<<what<<'\n'; std::exit(1);}
}
int main() {
    constexpr std::uint64_t capacity=64ull*1024*1024;
    constexpr std::array<PartitionRange,3> native{{{1048576,1048576},{2097152,16777216},{33554432,1048576}}};
    constexpr std::array<PartitionRange,3> reordered{{native[2],native[0],native[1]}};
    require(match_partition(native,reordered,1,capacity,512)==2,"reordered GPT data");
    require(match_partition(native,reordered,0,capacity,4096)==1,"4Kn exact bytes");
    require(!match_partition(native,reordered,3,capacity,512),"invalid panel index");
    auto wrong=reordered;wrong[1].offset+=512;
    require(!match_partition(native,wrong,1,capacity,512),"unselected partition mismatch");
    wrong=reordered;wrong[2]=wrong[0];
    require(!match_partition(native,wrong,1,capacity,512),"duplicate range");
    wrong=reordered;wrong[2].offset=wrong[1].offset+512;
    require(!match_partition(native,wrong,1,capacity,512),"overlap");
    wrong=reordered;wrong[2].offset=capacity;
    require(!match_partition(native,wrong,1,capacity,512),"out of bounds");
    wrong=reordered;wrong[2].length=std::numeric_limits<std::uint64_t>::max();
    require(!match_partition(native,wrong,1,capacity,512),"overflow");
    wrong=reordered;wrong[2].length=0;
    require(!match_partition(native,wrong,1,capacity,512),"zero length");
    require(!match_partition(native,std::span(reordered).first(2),1,capacity,512),"different count");
    require(!match_partition(native,reordered,1,capacity,2048),"unsupported sector");
    require(!match_partition(native,reordered,1,capacity-1,512),"misaligned disk");
    std::cout<<"PASS 12 partition routing checks\n";
}
