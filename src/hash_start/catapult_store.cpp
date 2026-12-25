// Adapted from sacs-epfl/catapulted-diskann cpp_main @ c1dbaec (MIT)
#include "hash_start/catapult_store.h"
#include "hash_start/hasher.h"
#include <cassert>
#include <cstdlib>
#include <stdexcept>

namespace diskann {

    template<typename T>
    CatapultStore<T>::CatapultStore(size_t dimensions, size_t num_hash, size_t lru_evict, uint64_t seed)
        : _dimensions(dimensions), _num_hash(num_hash), _lru_evict(lru_evict), hasher(num_hash, dimensions, seed) {
        if (num_hash == 0 || num_hash > 16 || lru_evict == 0) {
            throw std::invalid_argument("Catapult requires 1..16 hash planes and a nonzero bucket capacity");
        }
        auto bucket_count = size_t{1} << num_hash;

        buckets = std::make_unique<std::optional<LockedBucket>[]>(bucket_count);
        for (size_t i = 0; i < bucket_count; ++i) {
            buckets[i].emplace(lru_evict);
        }
    }

    template<typename T>
    uint64_t CatapultStore<T>::signature(const T* vector) {
        return hasher.hash_int(vector);
    }

    template<typename T>
    void CatapultStore<T>::insert(uint64_t signature, size_t id) {
        assert(signature < (size_t{1} << _num_hash));
        buckets[signature].value().insert(id);
    }

    template<typename T>
    std::vector<size_t> CatapultStore<T>::get_bucket(uint64_t signature) {
        assert(signature < (size_t{1} << _num_hash));
        return buckets[signature].value().get();
    }
}

template class diskann::CatapultStore<float>;
template class diskann::CatapultStore<int8_t>;
template class diskann::CatapultStore<uint8_t>;
