// Copyright (c) Microsoft Corporation. All rights reserved.
// Licensed under the MIT license.

#include "common_includes.h"
#include "qshape/baseline.h"
#include "qshape/query_grouping.h"
#include "qshape/beam_prefix_grouping.h"
#include "qshape/query_scheduler.h"
#include <boost/program_options.hpp>

#include "index.h"
#include "disk_utils.h"
#include "math_utils.h"
#include "memory_mapper.h"
#include "partition.h"
#include "pq_flash_index.h"
#include "timer.h"
#include "percentile_stats.h"
#include "program_options_utils.hpp"

#ifndef _WINDOWS
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "linux_aligned_file_reader.h"
#else
#ifdef USE_BING_INFRA
#include "bing_aligned_file_reader.h"
#else
#include "windows_aligned_file_reader.h"
#endif
#endif

#define WARMUP false

namespace po = boost::program_options;

void print_stats(std::string category, std::vector<float> percentiles, std::vector<float> results)
{
    diskann::cout << std::setw(20) << category << ": " << std::flush;
    for (uint32_t s = 0; s < percentiles.size(); s++)
    {
        diskann::cout << std::setw(8) << percentiles[s] << "%";
    }
    diskann::cout << std::endl;
    diskann::cout << std::setw(22) << " " << std::flush;
    for (uint32_t s = 0; s < percentiles.size(); s++)
    {
        diskann::cout << std::setw(9) << results[s];
    }
    diskann::cout << std::endl;
}

template <typename T, typename LabelT = uint32_t>
int search_disk_index(diskann::Metric &metric, const std::string &index_path_prefix,
                      const std::string &result_output_prefix, const std::string &query_file, std::string &gt_file,
                      const uint32_t num_threads, const uint32_t recall_at, const uint32_t beamwidth,
                      const uint32_t num_nodes_to_cache, const uint32_t search_io_limit,
                      const std::vector<uint32_t> &Lvec, const float fail_if_recall_below,
                      const std::vector<std::string> &query_filters, const bool use_reorder_data = false)
{
    diskann::cout << "Search parameters: #threads: " << num_threads << ", ";
    if (beamwidth <= 0)
        diskann::cout << "beamwidth to be optimized for each L value" << std::flush;
    else
        diskann::cout << " beamwidth: " << beamwidth << std::flush;
    if (search_io_limit == std::numeric_limits<uint32_t>::max())
        diskann::cout << "." << std::endl;
    else
        diskann::cout << ", io_limit: " << search_io_limit << "." << std::endl;

    std::string warmup_query_file = index_path_prefix + "_sample_data.bin";

    // load query bin
    T *query = nullptr;
    uint32_t *gt_ids = nullptr;
    float *gt_dists = nullptr;
    size_t query_num, query_dim, query_aligned_dim, gt_num, gt_dim;
    diskann::load_aligned_bin<T>(query_file, query, query_num, query_dim, query_aligned_dim);

    bool filtered_search = false;
    if (!query_filters.empty())
    {
        filtered_search = true;
        if (query_filters.size() != 1 && query_filters.size() != query_num)
        {
            std::cout << "Error. Mismatch in number of queries and size of query "
                         "filters file"
                      << std::endl;
            return -1; // To return -1 or some other error handling?
        }
    }

    bool calc_recall_flag = false;
    if (gt_file != std::string("null") && gt_file != std::string("NULL") && file_exists(gt_file))
    {
        diskann::load_truthset(gt_file, gt_ids, gt_dists, gt_num, gt_dim);
        if (gt_num != query_num)
        {
            diskann::cout << "Error. Mismatch in number of queries and ground truth data" << std::endl;
        }
        calc_recall_flag = true;
    }

    std::shared_ptr<AlignedFileReader> reader = nullptr;
#ifdef _WINDOWS
#ifndef USE_BING_INFRA
    reader.reset(new WindowsAlignedFileReader());
#else
    reader.reset(new diskann::BingAlignedFileReader());
#endif
#else
    reader.reset(new LinuxAlignedFileReader());
#endif

    std::unique_ptr<diskann::PQFlashIndex<T, LabelT>> _pFlashIndex(
        new diskann::PQFlashIndex<T, LabelT>(reader, metric));

    int res = _pFlashIndex->load(num_threads, index_path_prefix.c_str());

    if (res != 0)
    {
        return res;
    }

    std::vector<uint32_t> node_list;
    diskann::cout << "Caching " << num_nodes_to_cache << " nodes around medoid(s)" << std::endl;
    _pFlashIndex->cache_bfs_levels(num_nodes_to_cache, node_list);
    // if (num_nodes_to_cache > 0)
    //     _pFlashIndex->generate_cache_list_from_sample_queries(warmup_query_file, 15, 6, num_nodes_to_cache,
    //     num_threads, node_list);
    _pFlashIndex->load_cache_list(node_list);
    node_list.clear();
    node_list.shrink_to_fit();

    omp_set_num_threads(num_threads);

    uint64_t warmup_L = 20;
    uint64_t warmup_num = 0, warmup_dim = 0, warmup_aligned_dim = 0;
    T *warmup = nullptr;

    if (WARMUP)
    {
        if (file_exists(warmup_query_file))
        {
            diskann::load_aligned_bin<T>(warmup_query_file, warmup, warmup_num, warmup_dim, warmup_aligned_dim);
        }
        else
        {
            warmup_num = (std::min)((uint32_t)150000, (uint32_t)15000 * num_threads);
            warmup_dim = query_dim;
            warmup_aligned_dim = query_aligned_dim;
            diskann::alloc_aligned(((void **)&warmup), warmup_num * warmup_aligned_dim * sizeof(T), 8 * sizeof(T));
            std::memset(warmup, 0, warmup_num * warmup_aligned_dim * sizeof(T));
            std::random_device rd;
            std::mt19937 gen(rd());
            std::uniform_int_distribution<> dis(-128, 127);
            for (uint32_t i = 0; i < warmup_num; i++)
            {
                for (uint32_t d = 0; d < warmup_dim; d++)
                {
                    warmup[i * warmup_aligned_dim + d] = (T)dis(gen);
                }
            }
        }
        diskann::cout << "Warming up index... " << std::flush;
        std::vector<uint64_t> warmup_result_ids_64(warmup_num, 0);
        std::vector<float> warmup_result_dists(warmup_num, 0);

#pragma omp parallel for schedule(dynamic, 1)
        for (int64_t i = 0; i < (int64_t)warmup_num; i++)
        {
            _pFlashIndex->cached_beam_search(warmup + (i * warmup_aligned_dim), 1, warmup_L,
                                             warmup_result_ids_64.data() + (i * 1),
                                             warmup_result_dists.data() + (i * 1), 4);
        }
        diskann::cout << "..done" << std::endl;
    }

    diskann::cout.setf(std::ios_base::fixed, std::ios_base::floatfield);
    diskann::cout.precision(2);

    std::string recall_string = "Recall@" + std::to_string(recall_at);
    diskann::cout << std::setw(6) << "L" << std::setw(12) << "Beamwidth" << std::setw(16) << "QPS" << std::setw(16)
                  << "Mean Latency" << std::setw(16) << "99.9 Latency" << std::setw(16) << "Mean IOs" << std::setw(16)
                  << "Mean IO (us)" << std::setw(16) << "CPU (s)";
    if (calc_recall_flag)
    {
        diskann::cout << std::setw(16) << recall_string << std::endl;
    }
    else
        diskann::cout << std::endl;
    diskann::cout << "=================================================================="
                     "================================================================="
                  << std::endl;

    std::vector<std::vector<uint32_t>> query_result_ids(Lvec.size());
    std::vector<std::vector<float>> query_result_dists(Lvec.size());

    uint32_t optimized_beamwidth = 2;

    double best_recall = 0.0;

    for (uint32_t test_id = 0; test_id < Lvec.size(); test_id++)
    {
        uint32_t L = Lvec[test_id];

        if (L < recall_at)
        {
            diskann::cout << "Ignoring search with L:" << L << " since it's smaller than K:" << recall_at << std::endl;
            continue;
        }

        if (beamwidth <= 0)
        {
            diskann::cout << "Tuning beamwidth.." << std::endl;
            optimized_beamwidth =
                optimize_beamwidth(_pFlashIndex, warmup, warmup_num, warmup_aligned_dim, L, optimized_beamwidth);
        }
        else
            optimized_beamwidth = beamwidth;

        query_result_ids[test_id].resize(recall_at * query_num);
        query_result_dists[test_id].resize(recall_at * query_num);

        auto stats = new diskann::QueryStats[query_num];

        std::vector<uint64_t> query_result_ids_64(recall_at * query_num);
        std::vector<qshape::Query> records(qshape::config().enabled ? query_num : 0);
        const auto arrival = qshape::config().enabled ? qshape::now_ns() : 0;
        qshape::GroupingResult grouping;
        const auto grouping_start = qshape::config().enabled ? qshape::now_ns() : 0;
        if(qshape::config().enabled) {
            const auto metric_name = metric == diskann::Metric::L2 ? "l2" : (metric == diskann::Metric::COSINE ? "cosine" : "mips");
            if(qshape::grouping_config().policy=="nearest-entry") {
                if(filtered_search) throw std::runtime_error("nearest-entry does not support filtered search");
                _pFlashIndex->prepare_qshape_prefix_entries(qshape::grouping_config().entry_file);
                auto cfg=qshape::grouping_config();
                cfg.policy="original";
                grouping=qshape::group_queries(query,query_num,query_dim,query_aligned_dim,cfg,metric_name);
                grouping.entry_ids.resize(query_num);
                for(size_t id=0;id<query_num;++id)
                    grouping.entry_ids[id]=_pFlashIndex->probe_qshape_prefix(query+id*query_aligned_dim,1).first;
            } else if(qshape::grouping_config().policy=="bplg") {
                if(filtered_search)throw std::runtime_error("BPLG entry override is not supported with filtered search");
                _pFlashIndex->prepare_qshape_prefix_entries(qshape::grouping_config().entry_file);
                grouping=qshape::group_beam_prefix(query_num,qshape::grouping_config(),[&](uint32_t id){
                    auto probed=_pFlashIndex->probe_qshape_prefix(query+size_t(id)*query_aligned_dim,
                        qshape::grouping_config().prefix_width);
                    return qshape::BeamPrefixRecord{probed.first,std::move(probed.second)};
                });
            } else {
                grouping = qshape::group_queries(query,query_num,query_dim,query_aligned_dim,qshape::grouping_config(),metric_name);
            }
        }
        const auto grouping_ns = qshape::config().enabled ? qshape::now_ns()-grouping_start : 0;
        const bool group_aware=qshape::config().enabled && qshape::scheduler_config().policy=="group-aware";
        const auto scheduler_init_start=qshape::config().enabled?qshape::now_ns():0;
        qshape::GroupScheduler scheduler(group_aware?query_num:0,qshape::grouping_config().group_size,qshape::scheduler_config().lookahead,
            group_aware?grouping.group_offsets:std::vector<size_t>{});
        auto group_for=[&](size_t pos)->size_t {
            return grouping.group_ids.empty()?pos/qshape::grouping_config().group_size:grouping.group_ids[pos];
        };
        const auto scheduler_init_ns=qshape::config().enabled?qshape::now_ns()-scheduler_init_start:0;
        auto s = std::chrono::high_resolution_clock::now();
        auto search_one = [&](int64_t pos, uint64_t dispatch_ns, uint64_t take_ns)
        {
            const int64_t i = qshape::config().enabled ? grouping.order[pos] : pos;
            auto* record = qshape::config().enabled ? &records[i] : nullptr;
            if(record) { record->id=i; record->execution_id=pos; record->group_id=group_for(pos); record->thread=omp_get_thread_num(); record->dispatch_ns=dispatch_ns; record->scheduler_ns=take_ns;
                if(!grouping.entry_ids.empty())record->entry_override=grouping.entry_ids[i]; }
            qshape::Scope scope(record);
            if (!filtered_search)
            {
                _pFlashIndex->cached_beam_search(query + (i * query_aligned_dim), recall_at, L,
                                                 query_result_ids_64.data() + (i * recall_at),
                                                 query_result_dists[test_id].data() + (i * recall_at),
                                                 optimized_beamwidth, use_reorder_data, stats + i);
            }
            else
            {
                LabelT label_for_search;
                if (query_filters.size() == 1)
                { // one label for all queries
                    label_for_search = _pFlashIndex->get_converted_label(query_filters[0]);
                }
                else
                { // one label for each query
                    label_for_search = _pFlashIndex->get_converted_label(query_filters[i]);
                }
                _pFlashIndex->cached_beam_search(
                    query + (i * query_aligned_dim), recall_at, L, query_result_ids_64.data() + (i * recall_at),
                    query_result_dists[test_id].data() + (i * recall_at), optimized_beamwidth, true, label_for_search,
                    use_reorder_data, stats + i);
            }
        };
        if(group_aware){
#pragma omp parallel
            {
                while(true){
                    const auto t=qshape::now_ns();
                    const auto pos=scheduler.take();
                    const auto dispatch=qshape::now_ns();
                    if(pos==qshape::GroupScheduler::none())break;
                    search_one(pos,dispatch,dispatch-t);
                    const auto done_start=qshape::now_ns();
                    scheduler.done(group_for(pos));
                    records[grouping.order[pos]].scheduler_ns+=qshape::now_ns()-done_start;
                }
            }
        }else{
#pragma omp parallel for schedule(dynamic, 1)
            for(int64_t pos=0;pos<(int64_t)query_num;++pos)
                search_one(pos,qshape::config().enabled?qshape::now_ns():0,0);
        }
        auto e = std::chrono::high_resolution_clock::now();
        std::chrono::duration<double> diff = e - s;
        double qps = (1.0 * query_num) / (1.0 * diff.count());
        if(qshape::config().enabled) {
            const auto finish=qshape::now_ns();
            const auto prefix=qshape::config().prefix+"_L"+std::to_string(L)+"_run"+std::to_string(test_id);
            qshape::write(records,prefix,arrival,finish);
            std::ofstream out(prefix+"_grouping.csv");
            out<<"policy,group_size,candidate_pool,seed,comparisons,grouping_ns,search_ns,e2e_ns,e2e_qps\n"
               <<qshape::grouping_config().policy<<','<<qshape::grouping_config().group_size<<','<<qshape::grouping_config().candidate_pool<<','<<qshape::grouping_config().seed<<','<<grouping.comparisons<<','<<grouping_ns<<','<<static_cast<uint64_t>(diff.count()*1e9)<<','<<finish-arrival<<','<<query_num*1e9/(finish-arrival)<<'\n';
            if(!out) throw std::runtime_error("grouping output failed");
            std::ofstream so(prefix+"_scheduler.csv");
            uint64_t cost=0;for(const auto& q:records)cost+=q.scheduler_ns;
            so<<"scheduler,lookahead,init_ns,worker_scheduler_ns,distance_ns,ranking_ns,maintenance_ns\n"
              <<qshape::scheduler_config().policy<<','<<qshape::scheduler_config().lookahead<<','<<scheduler_init_ns<<','<<cost<<','<<grouping.distance_ns<<','<<grouping.ranking_ns<<','<<grouping.maintenance_ns<<'\n';
            if(!so)throw std::runtime_error("scheduler output failed");
            if(!grouping.entry_ids.empty()) {
                std::ofstream entries(prefix+"_beam_entries.csv");
                entries<<"query_id,entry_id,execution_id,group_id\n";
                for(size_t pos=0;pos<grouping.order.size();++pos) {
                    const auto qid=grouping.order[pos];
                    entries<<qid<<','<<grouping.entry_ids[qid]<<','<<pos<<','
                           <<group_for(pos)<<'\n';
                }
                if(!entries)throw std::runtime_error("BPLG entries output failed");
                std::ofstream options(prefix+"_beam_options.csv");
                options<<"prefix_width,second_anchor,entry_file,grouping_ns\n";
                options<<qshape::grouping_config().prefix_width<<','
                       <<(qshape::grouping_config().second_anchor?1:0)<<','
                       <<qshape::grouping_config().entry_file<<','<<grouping_ns<<'\n';
                if(!options)throw std::runtime_error("BPLG options output failed");
            }
        }

        diskann::convert_types<uint64_t, uint32_t>(query_result_ids_64.data(), query_result_ids[test_id].data(),
                                                   query_num, recall_at);

        auto mean_latency = diskann::get_mean_stats<float>(
            stats, query_num, [](const diskann::QueryStats &stats) { return stats.total_us; });

        auto latency_999 = diskann::get_percentile_stats<float>(
            stats, query_num, 0.999, [](const diskann::QueryStats &stats) { return stats.total_us; });

        auto mean_ios = diskann::get_mean_stats<uint32_t>(stats, query_num,
                                                          [](const diskann::QueryStats &stats) { return stats.n_ios; });

        auto mean_cpuus = diskann::get_mean_stats<float>(stats, query_num,
                                                         [](const diskann::QueryStats &stats) { return stats.cpu_us; });

        auto mean_io_us = diskann::get_mean_stats<float>(stats, query_num,
                                                         [](const diskann::QueryStats &stats) { return stats.io_us; });

        double recall = 0;
        if (calc_recall_flag)
        {
            recall = diskann::calculate_recall((uint32_t)query_num, gt_ids, gt_dists, (uint32_t)gt_dim,
                                               query_result_ids[test_id].data(), recall_at, recall_at);
            best_recall = std::max(recall, best_recall);
        }

        if(qshape::config().enabled) {
            std::ofstream metrics(qshape::config().prefix+"_L"+std::to_string(L)+"_entry_metrics.csv");
            uint64_t hops=0;
            for(size_t i=0;i<query_num;++i) hops+=stats[i].n_hops;
            metrics<<"queries,L,recall,mean_io_rounds,mean_ios,search_qps,preparation_ns\n"
                   <<query_num<<','<<L<<','<<recall<<','<<double(hops)/query_num<<','<<mean_ios<<','<<qps<<','<<grouping_ns<<'\n';
            if(!metrics) throw std::runtime_error("entry metrics output failed");
        }
        diskann::cout << std::setw(6) << L << std::setw(12) << optimized_beamwidth << std::setw(16) << qps
                      << std::setw(16) << mean_latency << std::setw(16) << latency_999 << std::setw(16) << mean_ios
                      << std::setw(16) << mean_io_us << std::setw(16) << mean_cpuus;
        if (calc_recall_flag)
        {
            diskann::cout << std::setw(16) << recall << std::endl;
        }
        else
            diskann::cout << std::endl;
        delete[] stats;
    }

    diskann::cout << "Done searching. Now saving results " << std::endl;
    uint64_t test_id = 0;
    for (auto L : Lvec)
    {
        if (L < recall_at)
            continue;

        std::string cur_result_path = result_output_prefix + "_" + std::to_string(L) + "_idx_uint32.bin";
        diskann::save_bin<uint32_t>(cur_result_path, query_result_ids[test_id].data(), query_num, recall_at);

        cur_result_path = result_output_prefix + "_" + std::to_string(L) + "_dists_float.bin";
        diskann::save_bin<float>(cur_result_path, query_result_dists[test_id++].data(), query_num, recall_at);
    }

    diskann::aligned_free(query);
    if (warmup != nullptr)
        diskann::aligned_free(warmup);
    return best_recall >= fail_if_recall_below ? 0 : -1;
}

int main(int argc, char **argv)
{
    std::string data_type, dist_fn, index_path_prefix, result_path_prefix, query_file, gt_file, filter_label,
        label_type, query_filters_file;
    uint32_t num_threads, K, W, num_nodes_to_cache, search_io_limit;
    std::vector<uint32_t> Lvec;
    bool use_reorder_data = false;
    float fail_if_recall_below = 0.0f;

    po::options_description desc{
        program_options_utils::make_program_description("search_disk_index", "Searches on-disk DiskANN indexes")};
    try
    {
        desc.add_options()("help,h", "Print information on arguments");

        // Required parameters
        po::options_description required_configs("Required");
        required_configs.add_options()("data_type", po::value<std::string>(&data_type)->required(),
                                       program_options_utils::DATA_TYPE_DESCRIPTION);
        required_configs.add_options()("dist_fn", po::value<std::string>(&dist_fn)->required(),
                                       program_options_utils::DISTANCE_FUNCTION_DESCRIPTION);
        required_configs.add_options()("index_path_prefix", po::value<std::string>(&index_path_prefix)->required(),
                                       program_options_utils::INDEX_PATH_PREFIX_DESCRIPTION);
        required_configs.add_options()("result_path", po::value<std::string>(&result_path_prefix)->required(),
                                       program_options_utils::RESULT_PATH_DESCRIPTION);
        required_configs.add_options()("query_file", po::value<std::string>(&query_file)->required(),
                                       program_options_utils::QUERY_FILE_DESCRIPTION);
        required_configs.add_options()("recall_at,K", po::value<uint32_t>(&K)->required(),
                                       program_options_utils::NUMBER_OF_RESULTS_DESCRIPTION);
        required_configs.add_options()("search_list,L",
                                       po::value<std::vector<uint32_t>>(&Lvec)->multitoken()->required(),
                                       program_options_utils::SEARCH_LIST_DESCRIPTION);

        // Optional parameters
        po::options_description optional_configs("Optional");
        optional_configs.add_options()("gt_file", po::value<std::string>(&gt_file)->default_value(std::string("null")),
                                       program_options_utils::GROUND_TRUTH_FILE_DESCRIPTION);
        optional_configs.add_options()("beamwidth,W", po::value<uint32_t>(&W)->default_value(2),
                                       program_options_utils::BEAMWIDTH);
        optional_configs.add_options()("num_nodes_to_cache", po::value<uint32_t>(&num_nodes_to_cache)->default_value(0),
                                       program_options_utils::NUMBER_OF_NODES_TO_CACHE);
        optional_configs.add_options()(
            "search_io_limit",
            po::value<uint32_t>(&search_io_limit)->default_value(std::numeric_limits<uint32_t>::max()),
            "Max #IOs for search.  Default value: uint32::max()");
        optional_configs.add_options()("num_threads,T",
                                       po::value<uint32_t>(&num_threads)->default_value(omp_get_num_procs()),
                                       program_options_utils::NUMBER_THREADS_DESCRIPTION);
        optional_configs.add_options()("use_reorder_data", po::bool_switch()->default_value(false),
                                       "Include full precision data in the index. Use only in "
                                       "conjuction with compressed data on SSD.  Default value: false");
        optional_configs.add_options()("filter_label",
                                       po::value<std::string>(&filter_label)->default_value(std::string("")),
                                       program_options_utils::FILTER_LABEL_DESCRIPTION);
        optional_configs.add_options()("query_filters_file",
                                       po::value<std::string>(&query_filters_file)->default_value(std::string("")),
                                       program_options_utils::FILTERS_FILE_DESCRIPTION);
        optional_configs.add_options()("label_type", po::value<std::string>(&label_type)->default_value("uint"),
                                       program_options_utils::LABEL_TYPE_DESCRIPTION);
        optional_configs.add_options()("fail_if_recall_below",
                                       po::value<float>(&fail_if_recall_below)->default_value(0.0f),
                                       program_options_utils::FAIL_IF_RECALL_BELOW);

        optional_configs.add_options()("qshape-hash",po::value<std::string>(&qshape::config().hash_policy)->default_value("mixed"),"legacy/mixed; fixed for process lifetime");
        optional_configs.add_options()("qshape-shard-stats",po::value<bool>(&qshape::config().shard_stats)->default_value(false),"Enable per-query shard lock profiling");
        optional_configs.add_options()("qshape-sharing",po::value<std::string>(&qshape::config().sharing)->default_value("off"),"off/inflight");
        optional_configs.add_options()("qshape-inflight-budget",po::value<uint64_t>(&qshape::config().inflight_budget)->default_value(67108864),"Shared payload byte budget");
        optional_configs.add_options()("qshape-enable", po::value<bool>(&qshape::config().enabled)->default_value(false), "Enable P0 counters");
        optional_configs.add_options()("qshape-trace", po::value<bool>(&qshape::config().trace)->default_value(false), "Enable IO trace");
        optional_configs.add_options()("qshape-beam-trace",po::value<bool>(&qshape::config().beam_trace)->default_value(false),"Capture first-hop candidate prefix and exact node reads (diagnostic only)");
        optional_configs.add_options()("qshape-beam-prefix-limit",po::value<uint32_t>(&qshape::config().beam_prefix_limit)->default_value(16),"Maximum first-hop candidates captured per query");
        optional_configs.add_options()("qshape-output-prefix", po::value<std::string>(&qshape::config().prefix)->default_value("qshape"), "Output prefix");
        optional_configs.add_options()("qshape-grouping",po::value<std::string>(&qshape::grouping_config().policy)->default_value("original"),"original/random/similarity/oracle/bplg/nearest-entry");
        optional_configs.add_options()("qshape-prefix-width",po::value<uint32_t>(&qshape::grouping_config().prefix_width)->default_value(4),"BPLG top candidate regions per query");
        optional_configs.add_options()("qshape-entry-file",po::value<std::string>(&qshape::grouping_config().entry_file)->default_value(""),"Optional text file with BPLG entry node IDs; empty retains index medoids");
        optional_configs.add_options()("qshape-second-anchor",po::value<bool>(&qshape::grouping_config().second_anchor)->default_value(true),"Subdivide oversized BPLG first-anchor buckets");
        optional_configs.add_options()("qshape-group-size",po::value<uint32_t>(&qshape::grouping_config().group_size)->default_value(256),"Logical group size");
        optional_configs.add_options()("qshape-candidate-pool",po::value<uint32_t>(&qshape::grouping_config().candidate_pool)->default_value(512),"Bounded candidate pool");
        optional_configs.add_options()("qshape-seed",po::value<uint32_t>(&qshape::grouping_config().seed)->default_value(42),"Random seed");
        optional_configs.add_options()("qshape-oracle-file",po::value<std::string>(&qshape::grouping_config().oracle_file)->default_value(""),"Offline evaluation permutation");
        optional_configs.add_options()("qshape-scheduler",po::value<std::string>(&qshape::scheduler_config().policy)->default_value("reorder"),"reorder/group-aware");
        optional_configs.add_options()("qshape-lookahead",po::value<uint32_t>(&qshape::scheduler_config().lookahead)->default_value(4),"Pending group lookahead");
        optional_configs.add_options()("qshape-region-trace",po::value<bool>(&qshape::config().region_trace)->default_value(false),"Region lifecycle trace")("qshape-region-event-limit",po::value<uint64_t>(&qshape::config().region_event_limit)->default_value(4096),"Maximum region events per query");
        optional_configs.add_options()("qshape-breakdown",po::value<bool>(&qshape::config().breakdown)->default_value(false),"Owner/consumer timing");
        optional_configs.add_options()("qshape-reuse-stats",po::value<bool>(&qshape::config().reuse_stats)->default_value(false),"Bounded post-publish reuse history");
        optional_configs.add_options()("qshape-retention",po::value<std::string>(&qshape::config().retention)->default_value("none"),"none/bounded/bounded-local/ttl/lru/ttl-lru/frequency");
        optional_configs.add_options()("qshape-frequency-shadow",po::value<bool>(&qshape::config().frequency_shadow)->default_value(false),"diagnostic exact frequency reference");
        optional_configs.add_options()("qshape-frequency-mode",po::value<std::string>(&qshape::config().frequency_mode)->default_value("exact"),"exact/cms");
        optional_configs.add_options()("qshape-frequency-budget",po::value<uint64_t>(&qshape::config().frequency_budget)->default_value(1048576),"total sketch counter bytes");
        optional_configs.add_options()("qshape-frequency-depth",po::value<uint64_t>(&qshape::config().frequency_depth)->default_value(4),"sketch depth 1-8");
        optional_configs.add_options()("qshape-ready-budget",po::value<uint64_t>(&qshape::config().ready_budget)->default_value(16777216),"READY payload byte budget");
        optional_configs.add_options()("qshape-ready-ttl-us",po::value<uint64_t>(&qshape::config().ready_ttl_us)->default_value(5000),"fixed publication TTL in microseconds")("qshape-ready-stats",po::value<bool>(&qshape::config().ready_stats)->default_value(false),"READY reuse diagnostics");
        // Merge required and optional parameters
        desc.add(required_configs).add(optional_configs);

        po::variables_map vm;
        po::store(po::parse_command_line(argc, argv, desc), vm);
        if (vm.count("help"))
        {
            std::cout << desc;
            return 0;
        }
        po::notify(vm);
        const auto& rc=qshape::config();
        if(rc.region_trace&&(!rc.enabled||rc.sharing!="inflight"||!rc.region_event_limit||Lvec.size()!=1))throw std::runtime_error("region trace requires enabled, inflight, single L and positive event limit");
        if(rc.retention!="none"&&rc.retention!="bounded"&&rc.retention!="bounded-local"&&rc.retention!="ttl"&&rc.retention!="lru"&&rc.retention!="ttl-lru"&&rc.retention!="frequency")throw std::runtime_error("invalid retention");
        if(!rc.ready_ttl_us)throw std::runtime_error("TTL must be positive");
        if(rc.frequency_shadow&&(!rc.enabled||rc.retention!="frequency"||rc.frequency_mode!="cms"))throw std::runtime_error("shadow requires enabled CMS frequency retention");
        if(rc.frequency_mode!="exact"&&rc.frequency_mode!="cms")throw std::runtime_error("invalid frequency mode");
        if(rc.frequency_mode=="cms"&&(rc.retention!="frequency"||!rc.frequency_depth||rc.frequency_depth>8||rc.frequency_budget/64/4<rc.frequency_depth))throw std::runtime_error("invalid CMS configuration");
        if(rc.retention!="none"&&(!rc.enabled||!rc.ready_budget||rc.ready_budget>UINT64_MAX-rc.inflight_budget||rc.reuse_stats||Lvec.size()!=1))throw std::runtime_error("retention requires qshape-enable, positive budget, single L and reuse history off");
        if((qshape::config().breakdown||qshape::config().reuse_stats)&&!qshape::config().enabled)throw std::runtime_error("diagnostics require qshape-enable");
        if(qshape::config().hash_policy!="legacy"&&qshape::config().hash_policy!="mixed")throw std::runtime_error("invalid hash policy");
        if(qshape::config().shard_stats&&!qshape::config().enabled)throw std::runtime_error("shard stats requires qshape-enable");
        if(qshape::config().sharing!="off"&&qshape::config().sharing!="inflight")throw std::runtime_error("invalid sharing");
        if(qshape::config().sharing!="off"&&!qshape::config().enabled)throw std::runtime_error("sharing requires qshape-enable");
        if(qshape::scheduler_config().policy!="reorder"&&qshape::scheduler_config().policy!="group-aware")throw std::runtime_error("invalid scheduler");
        if(!qshape::scheduler_config().lookahead)throw std::runtime_error("invalid scheduler lookahead");
        if(qshape::scheduler_config().policy!="reorder"&&!qshape::config().enabled)throw std::runtime_error("scheduler requires qshape-enable");
        const auto& gc=qshape::grouping_config();
        if(gc.policy!="original" && gc.policy!="random" && gc.policy!="similarity" && gc.policy!="oracle" && gc.policy!="bplg" && gc.policy!="nearest-entry") throw std::runtime_error("invalid grouping policy");
        if(!gc.group_size || !gc.candidate_pool || !gc.prefix_width || (gc.policy=="similarity" && gc.candidate_pool<gc.group_size-1)) throw std::runtime_error("invalid grouping size/pool/prefix width");
        if(gc.policy!="original" && !qshape::config().enabled) throw std::runtime_error("grouping requires qshape-enable");
        if(gc.policy=="oracle" && gc.oracle_file.empty()) throw std::runtime_error("oracle requires permutation file");
        if(qshape::config().trace && !qshape::config().enabled) throw std::runtime_error("trace requires qshape-enable");
        if(qshape::config().beam_trace && (!qshape::config().enabled || !qshape::config().beam_prefix_limit || Lvec.size()!=1)) throw std::runtime_error("beam trace requires QShape, positive prefix limit, and single L");
#ifdef _WINDOWS
        if(qshape::config().enabled) throw std::runtime_error("QShape P0 is Linux only");
#endif
        if (vm["use_reorder_data"].as<bool>())
            use_reorder_data = true;
    }
    catch (const std::exception &ex)
    {
        std::cerr << ex.what() << '\n';
        return -1;
    }

    diskann::Metric metric;
    if (dist_fn == std::string("mips"))
    {
        metric = diskann::Metric::INNER_PRODUCT;
    }
    else if (dist_fn == std::string("l2"))
    {
        metric = diskann::Metric::L2;
    }
    else if (dist_fn == std::string("cosine"))
    {
        metric = diskann::Metric::COSINE;
    }
    else
    {
        std::cout << "Unsupported distance function. Currently only L2/ Inner "
                     "Product/Cosine are supported."
                  << std::endl;
        return -1;
    }

    if ((data_type != std::string("float")) && (metric == diskann::Metric::INNER_PRODUCT))
    {
        std::cout << "Currently support only floating point data for Inner Product." << std::endl;
        return -1;
    }

    if (use_reorder_data && data_type != std::string("float"))
    {
        std::cout << "Error: Reorder data for reordering currently only "
                     "supported for float data type."
                  << std::endl;
        return -1;
    }

    if (filter_label != "" && query_filters_file != "")
    {
        std::cerr << "Only one of filter_label and query_filters_file should be provided" << std::endl;
        return -1;
    }

    std::vector<std::string> query_filters;
    if (filter_label != "")
    {
        query_filters.push_back(filter_label);
    }
    else if (query_filters_file != "")
    {
        query_filters = read_file_to_vector_of_strings(query_filters_file);
    }

    try
    {
        if (!query_filters.empty() && label_type == "ushort")
        {
            if (data_type == std::string("float"))
                return search_disk_index<float, uint16_t>(
                    metric, index_path_prefix, result_path_prefix, query_file, gt_file, num_threads, K, W,
                    num_nodes_to_cache, search_io_limit, Lvec, fail_if_recall_below, query_filters, use_reorder_data);
            else if (data_type == std::string("int8"))
                return search_disk_index<int8_t, uint16_t>(
                    metric, index_path_prefix, result_path_prefix, query_file, gt_file, num_threads, K, W,
                    num_nodes_to_cache, search_io_limit, Lvec, fail_if_recall_below, query_filters, use_reorder_data);
            else if (data_type == std::string("uint8"))
                return search_disk_index<uint8_t, uint16_t>(
                    metric, index_path_prefix, result_path_prefix, query_file, gt_file, num_threads, K, W,
                    num_nodes_to_cache, search_io_limit, Lvec, fail_if_recall_below, query_filters, use_reorder_data);
            else
            {
                std::cerr << "Unsupported data type. Use float or int8 or uint8" << std::endl;
                return -1;
            }
        }
        else
        {
            if (data_type == std::string("float"))
                return search_disk_index<float>(metric, index_path_prefix, result_path_prefix, query_file, gt_file,
                                                num_threads, K, W, num_nodes_to_cache, search_io_limit, Lvec,
                                                fail_if_recall_below, query_filters, use_reorder_data);
            else if (data_type == std::string("int8"))
                return search_disk_index<int8_t>(metric, index_path_prefix, result_path_prefix, query_file, gt_file,
                                                 num_threads, K, W, num_nodes_to_cache, search_io_limit, Lvec,
                                                 fail_if_recall_below, query_filters, use_reorder_data);
            else if (data_type == std::string("uint8"))
                return search_disk_index<uint8_t>(metric, index_path_prefix, result_path_prefix, query_file, gt_file,
                                                  num_threads, K, W, num_nodes_to_cache, search_io_limit, Lvec,
                                                  fail_if_recall_below, query_filters, use_reorder_data);
            else
            {
                std::cerr << "Unsupported data type. Use float or int8 or uint8" << std::endl;
                return -1;
            }
        }
    }
    catch (const std::exception &e)
    {
        std::cout << std::string(e.what()) << std::endl;
        diskann::cerr << "Index search failed." << std::endl;
        return -1;
    }
}