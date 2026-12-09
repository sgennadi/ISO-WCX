#pragma once
// Transaction-local exact interval ownership lookup. The prefix maximum
// must include nested and overlapping ranges; binary searching by end alone
// would miss a long extent beginning before a shorter unrelated extent.
#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>
namespace iso_wcx {
template<class Owner>
class OpticalExtentIndex {
    struct Range {
        std::uint64_t begin,end,prefix_end;
        const Owner* owner;
    };
    std::vector<Range> ranges_;
    bool ready_=false;
public:
    static constexpr std::size_t max_ranges=1024u*1024u;
    // Return false at the bounded memory limit; the caller retains its
    // original exhaustive scan rather than accepting unindexed extents.
    bool add(std::uint64_t at,std::uint64_t length,const Owner* owner) {
        if(ready_)throw std::logic_error("extent index already finalized");
        if(!length)return true;
        if(length>std::numeric_limits<std::uint64_t>::max()-at)
            throw std::overflow_error("extent index overflow");
        if(ranges_.size()>=max_ranges)return false;
        ranges_.push_back({at,at+length,0,owner});
        return true;
    }
    void finish() {
        std::sort(ranges_.begin(),ranges_.end(),
            [](const Range& a,const Range& b){return a.begin<b.begin;});
        std::uint64_t maximum=0;
        for(auto& range:ranges_) {
            maximum=std::max(maximum,range.end);
            range.prefix_end=maximum;
        }
        ready_=true;
    }
    bool overlaps_except(std::uint64_t at,std::uint64_t length,
                         const Owner* excluded) const {
        if(!ready_)throw std::logic_error("extent index not finalized");
        if(!length)return false;
        if(length>std::numeric_limits<std::uint64_t>::max()-at)
            throw std::overflow_error("extent query overflow");
        const auto end=at+length;
        auto pos=std::lower_bound(ranges_.begin(),ranges_.end(),end,
            [](const Range& range,std::uint64_t limit){return range.begin<limit;});
        while(pos!=ranges_.begin()) {
            --pos;
            if(pos->prefix_end<=at)break;
            if(pos->end>at && (!excluded || pos->owner!=excluded))return true;
        }
        return false;
    }
};
} // namespace iso_wcx
