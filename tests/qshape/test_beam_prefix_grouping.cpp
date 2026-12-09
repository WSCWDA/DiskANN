#include "qshape/beam_prefix_grouping.h"
#include "qshape/query_scheduler.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <vector>

int main() {
    qshape::GroupingConfig cfg;
    cfg.group_size=2;
    cfg.prefix_width=3;
    cfg.second_anchor=true;
    using R=qshape::BeamRegion;
    const R r1{4096,4096},r2{8192,4096},r3{12288,4096},r4{16384,4096};
    std::vector<qshape::BeamPrefixRecord> input={
      {10,{r1,r2}}, {10,{r2,r1}}, {10,{r3,r4}},
      {10,{r4,r3}}, {20,{r1}}, {20,{r1}}
    };
    auto probe=[&](uint32_t i) {return input.at(i);};
    const auto a=qshape::group_beam_prefix(input.size(),cfg,probe);
    assert(a.order.size()==input.size());
    assert(a.entry_ids.size()==input.size());
    std::vector<uint32_t> sorted=a.order;
    std::sort(sorted.begin(),sorted.end());
    for(uint32_t i=0;i<sorted.size();++i)assert(sorted[i]==i);
    assert(a.entry_ids[0]==10 && a.entry_ids[5]==20);
    assert(a.group_offsets.front()==0 && a.group_offsets.back()==input.size());
    assert(a.group_ids.size()==input.size());
    for(size_t g=1;g<a.group_offsets.size();++g) {
        const auto entry=a.entry_ids[a.order[a.group_offsets[g-1]]];
        for(size_t j=a.group_offsets[g-1];j<a.group_offsets[g];++j)
            assert(a.entry_ids[a.order[j]]==entry && a.group_ids[j]==g-1);
    }
    // First entry bucket is split into two region-anchor groups.
    assert((a.order[0]==0 || a.order[0]==1));
    assert((a.order[1]==0 || a.order[1]==1));
    assert((a.order[2]==2 || a.order[2]==3));
    assert((a.order[3]==2 || a.order[3]==3));
    assert(a.order[4]==4 && a.order[5]==5);

    // The scheduler must preserve variable-length entry/anchor groups.
    qshape::GroupScheduler scheduler(input.size(),cfg.group_size,4,a.group_offsets);
    for(size_t i=0;i<input.size();++i) {
        const auto pos=scheduler.take();
        assert(pos==i);
        scheduler.done(a.group_ids[pos]);
    }
    assert(scheduler.take()==qshape::GroupScheduler::none());

    // All entries, and even empty candidate lists, remain valid.
    input[0].regions.clear();
    const auto b=qshape::group_beam_prefix(input.size(),cfg,probe);
    assert(b.order.size()==input.size());

    bool failed=false;
    cfg.prefix_width=0;
    try {(void)qshape::group_beam_prefix(input.size(),cfg,probe);}
    catch(const std::invalid_argument&) {failed=true;}
    assert(failed);
    return 0;
}
