// Copyright (c) 2026. MIT License.
// Behavioral checks for the adapted CatapultDB random-hyperplane LSH and
// history-based bounded LRU bucket implementation.
#include <boost/test/unit_test.hpp>
#include "hash_start/catapult_store.h"
#include "hash_start/lru_set.h"

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <thread>
#include <vector>

BOOST_AUTO_TEST_CASE(catapult_lru_capacity_and_recency)
{
    diskann::LruSet lru(3);
    lru.insert(10);
    lru.insert(11);
    lru.insert(12);
    lru.insert(11); // Duplicate refreshes recency.
    lru.insert(13); // Evicts 10, not 11.
    BOOST_CHECK((lru.get() == std::vector<size_t>{12, 11, 13}));
}

BOOST_AUTO_TEST_CASE(catapult_signature_and_online_history)
{
    std::vector<float> q(128, 0.0f);
    q[0] = 0.25f;
    q[1] = -0.75f;
    diskann::CatapultStore<float> a(q.size(), 8, 3, 42);
    diskann::CatapultStore<float> b(q.size(), 8, 3, 42);
    const auto hash = a.signature(q.data());
    BOOST_CHECK_EQUAL(hash, b.signature(q.data()));
    BOOST_CHECK(a.get_bucket(hash).empty());
    a.insert(hash, 1);
    a.insert(hash, 2);
    a.insert(hash, 1);
    a.insert(hash, 3);
    a.insert(hash, 4);
    const auto history = a.get_bucket(hash);
    BOOST_CHECK((history == std::vector<size_t>{1, 3, 4}));
    BOOST_CHECK(b.get_bucket(hash).empty());
}

BOOST_AUTO_TEST_CASE(catapult_rejects_invalid_configuration)
{
    BOOST_CHECK_THROW(diskann::CatapultStore<float>(128, 0, 10), std::invalid_argument);
    BOOST_CHECK_THROW(diskann::CatapultStore<float>(128, 17, 10), std::invalid_argument);
    BOOST_CHECK_THROW(diskann::CatapultStore<float>(128, 8, 0), std::invalid_argument);
    BOOST_CHECK_THROW(diskann::CatapultStore<float>(0, 8, 10), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(catapult_bucket_concurrent_insert)
{
    diskann::CatapultStore<float> a(128, 8, 40, 42);
    const size_t hash = 0;
    std::thread writer_a([&] {
        for (size_t i = 0; i < 100; ++i)
            a.insert(hash, i);
    });
    std::thread writer_b([&] {
        for (size_t i = 100; i < 200; ++i)
            a.insert(hash, i);
    });
    writer_a.join();
    writer_b.join();
    const auto result = a.get_bucket(hash);
    BOOST_CHECK_EQUAL(result.size(), 40u);
    auto sorted = result;
    std::sort(sorted.begin(), sorted.end());
    BOOST_CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end());
}
