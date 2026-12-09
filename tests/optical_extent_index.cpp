#include "iso_wcx/optical_extent_index.hpp"
#include <array>
#include <chrono>
#include <iostream>
#include <random>
#include <stdexcept>
#include <vector>

namespace {
using Index=iso_wcx::OpticalExtentIndex<int>;
struct Range {std::uint64_t start,bytes;const int* owner;};
void need(bool ok,const char* message) {
    if(!ok)throw std::runtime_error(message);
}
bool exhaustive(const std::vector<Range>& ranges,std::uint64_t start,
                std::uint64_t bytes,const int* excluded) {
    if(!bytes)return false;
    for(const auto& r:ranges)
        if(r.bytes && (!excluded || r.owner!=excluded) &&
           r.start<start+bytes && start<r.start+r.bytes)return true;
    return false;
}
void check(const Index& index,const std::vector<Range>& ranges,
           std::uint64_t at,std::uint64_t bytes,const int* exclude) {
    need(index.overlaps_except(at,bytes,exclude)==
         exhaustive(ranges,at,bytes,exclude),"indexed/exhaustive overlap mismatch");
}
}
int main() {
    try {
        std::array<int,32> owners{};
        // Nested ranges, duplicate physical extents, zero lengths,
        // adjacency, and exclusions for multiple extents of one file.
        std::vector<Range> ranges{
            {0,1000,&owners[0]},{5,5,&owners[1]},
            {20,10,&owners[1]},{100,1,&owners[2]},
            {1000,20,&owners[3]},{1000,20,&owners[4]},
            {1200,0,&owners[5]},{2000,20,&owners[3]},
            {UINT64_MAX-20,20,&owners[6]}
        };
        Index index;
        for(const auto& r:ranges)need(index.add(r.start,r.bytes,r.owner),"add");
        index.finish();
        for(const auto at:{0ull,5ull,10ull,30ull,99ull,100ull,101ull,999ull,
                          1000ull,1020ull,1200ull,1999ull,2000ull,2020ull}) {
            for(const auto bytes:{0ull,1ull,5ull,20ull,200ull})
                for(std::size_t i=0;i<=owners.size();++i)
                    check(index,ranges,at,bytes,i==owners.size()?nullptr:&owners[i]);
        }
        check(index,ranges,UINT64_MAX-1,1,nullptr);
        check(index,ranges,UINT64_MAX-1,1,&owners[6]);
        check(index,ranges,UINT64_MAX,0,nullptr);
        bool rejected=false;
        try{index.overlaps_except(UINT64_MAX,1,nullptr);}
        catch(const std::overflow_error&){rejected=true;}
        need(rejected,"query overflow accepted");
        rejected=false;
        try{Index bad;bad.add(UINT64_MAX-1,3,&owners[0]);}
        catch(const std::overflow_error&){rejected=true;}
        need(rejected,"extent overflow accepted");
        // Deterministic randomized differential verification. Mix dense
        // and sparse ranges to exercise both early hits and long gaps.
        std::mt19937_64 rng(0x49534f574358ULL);
        std::uint64_t queries=0;
        for(unsigned trial=0;trial<128;++trial) {
            Index random_index;
            std::vector<Range> random_ranges;
            for(unsigned i=0;i<512;++i) {
                const Range r{rng()%1000000,rng()%2048,
                              &owners[static_cast<std::size_t>(rng()%owners.size())]};
                random_ranges.push_back(r);
                need(random_index.add(r.start,r.bytes,r.owner),"random add");
            }
            random_index.finish();
            for(unsigned i=0;i<1024;++i) {
                const auto at=rng()%1100000,bytes=rng()%4096;
                const auto which=static_cast<std::size_t>(rng()%(owners.size()+1));
                check(random_index,random_ranges,at,bytes,
                      which==owners.size()?nullptr:&owners[which]);
                ++queries;
            }
        }
        // A realistic disjoint ISO layout. Report measured query cost
        // separately from index creation; no timing-based pass threshold.
        Index large;
        ranges.clear();
        constexpr unsigned files=100000;
        for(unsigned i=0;i<files;++i) {
            Range r{std::uint64_t(i)*4096,2048,&owners[i%owners.size()]};
            ranges.push_back(r);
            need(large.add(r.start,r.bytes,r.owner),"large add");
        }
        large.finish();
        std::vector<std::size_t> selections;
        for(unsigned i=0;i<4096;++i)selections.push_back(static_cast<std::size_t>(rng()%files));
        auto start=std::chrono::steady_clock::now();
        unsigned indexed_hits=0;
        for(const auto i:selections) {
            const auto& r=ranges[i];
            indexed_hits+=large.overlaps_except(r.start,r.bytes,r.owner);
            indexed_hits+=large.overlaps_except(r.start,r.bytes,nullptr);
        }
        const auto indexed=std::chrono::steady_clock::now()-start;
        start=std::chrono::steady_clock::now();
        unsigned exhaustive_hits=0;
        for(const auto i:selections) {
            const auto& r=ranges[i];
            exhaustive_hits+=exhaustive(ranges,r.start,r.bytes,r.owner);
            exhaustive_hits+=exhaustive(ranges,r.start,r.bytes,nullptr);
        }
        const auto linear=std::chrono::steady_clock::now()-start;
        need(indexed_hits==4096 && exhaustive_hits==indexed_hits,
             "large layout overlap mismatch");
        std::cout<<"PASS "<<queries<<" randomized comparisons; "
                 <<files<<" extents, 8192 large-layout queries; indexed_ms="
                 <<std::chrono::duration<double,std::milli>(indexed).count()
                 <<" exhaustive_ms="
                 <<std::chrono::duration<double,std::milli>(linear).count()
                 <<"\n";
        return 0;
    }catch(const std::exception& e){
        std::cerr<<"FAIL "<<e.what()<<"\n";return 1;
    }
}
