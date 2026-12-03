#pragma once
// Optional, query-independent BPLG dispatch.  No access to completed search traces.
#include "query_grouping.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace qshape {

using BeamRegion = std::pair<uint64_t,uint64_t>; // exact (file offset, length)
struct BeamPrefixRecord {
    uint32_t entry_id = std::numeric_limits<uint32_t>::max();
    std::vector<BeamRegion> regions;
};

// Probe receives the original query ID and returns a signature generated from
// resident PQ codes and a preloaded entry neighborhood. It must perform no disk
// reads per query. Selection is deterministic; all query IDs are preserved.
template<class Probe>
GroupingResult group_beam_prefix(size_t n, const GroupingConfig& cfg, Probe probe) {
    if (n > std::numeric_limits<uint32_t>::max() || cfg.group_size == 0 ||
        cfg.prefix_width == 0)
        throw std::invalid_argument("invalid beam-prefix grouping parameters");

    GroupingResult result;
    result.entry_ids.assign(n, std::numeric_limits<uint32_t>::max());
    std::vector<BeamPrefixRecord> signatures(n);
    std::map<uint32_t,std::vector<uint32_t>> entries;
    for(size_t i=0;i<n;++i) {
        auto record=probe(static_cast<uint32_t>(i));
        if(record.entry_id==std::numeric_limits<uint32_t>::max())
            throw std::runtime_error("invalid prefix entry");
        if(record.regions.size()>cfg.prefix_width)
            throw std::runtime_error("prefix exceeds configured width");
        for(const auto& r:record.regions)
            if(r.second==0)throw std::runtime_error("zero-length prefix region");
        std::sort(record.regions.begin(),record.regions.end());
        record.regions.erase(std::unique(record.regions.begin(),record.regions.end()),
                             record.regions.end());
        result.entry_ids[i]=record.entry_id;
        signatures[i]=std::move(record);
        entries[result.entry_ids[i]].push_back(static_cast<uint32_t>(i));
    }
    result.order.reserve(n);
    result.group_ids.reserve(n);
    result.group_offsets.push_back(0);
    auto emit=[&](const std::vector<uint32_t>& members) {
        for(size_t i=0;i<members.size();i+=cfg.group_size) {
            const auto end=std::min(members.size(),i+cfg.group_size);
            const auto id=static_cast<uint32_t>(result.group_offsets.size()-1);
            result.order.insert(result.order.end(),members.begin()+i,members.begin()+end);
            result.group_ids.insert(result.group_ids.end(),end-i,id);
            result.group_offsets.push_back(result.order.size());
        }
    };
    const BeamRegion none={0,0};
    for(const auto& entry:entries) {
        const auto& bucket=entry.second;
        // Cheap path: an entry bucket no larger than one dispatch group.
        if(bucket.size()<=cfg.group_size) {
            emit(bucket);
            continue;
        }
        std::map<BeamRegion,size_t> freq;
        for(auto q:bucket)
            for(const auto& r:signatures[q].regions)++freq[r];

        auto choose=[&](uint32_t q, BeamRegion excluded)->BeamRegion {
            BeamRegion best=none;
            size_t best_freq=0;
            for(const auto& r:signatures[q].regions) {
                if(r==excluded)continue;
                const auto f=freq.at(r);
                if(best==none || f>best_freq || (f==best_freq&&r<best)) {
                    best=r;best_freq=f;
                }
            }
            return best;
        };
        std::map<BeamRegion,std::vector<uint32_t>> first;
        for(auto q:bucket) first[choose(q,none)].push_back(q);
        for(const auto& anchor:first) {
            const auto& members=anchor.second;
            if(members.size()<=cfg.group_size || !cfg.second_anchor) {
                emit(members);
                continue;
            }
            std::map<BeamRegion,std::vector<uint32_t>> second;
            for(auto q:members)second[choose(q,anchor.first)].push_back(q);
            for(const auto& sub:second)emit(sub.second);
        }
    }
    if(result.order.size()!=n || result.group_ids.size()!=n ||
       result.group_offsets.back()!=n)
        throw std::runtime_error("incomplete BPLG permutation or grouping boundaries");
    return result;
}
} // namespace qshape
