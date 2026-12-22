#include <iostream>
#include <fstream>
#include <filesystem>
#include <string>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <iomanip>

#include "utils.h"
#include "pq.h"
#include "pq_common.h"

#include <omp.h>
#include "mkl.h"

namespace fs = std::filesystem;

struct BinHeader
{
    uint32_t n;
    uint32_t d;
};

BinHeader read_header(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);

    BinHeader h{};

    if (!in.read(reinterpret_cast<char *>(&h), sizeof(h)))
        throw std::runtime_error("Invalid header: " + path);

    if (h.n == 0 || h.d == 0)
        throw std::runtime_error("Invalid dimensions: " + path);

    return h;
}

void validate_float_bin(const std::string &path)
{
    const auto h = read_header(path);

    const uint64_t expected =
        8ULL + uint64_t(h.n) * h.d * sizeof(float);

    if (fs::file_size(path) != expected)
        throw std::runtime_error("Invalid file size: " + path);
}

float read_original_norm(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);

    uint32_t n = 0, d = 0;
    float norm = 0;

    in.read(reinterpret_cast<char *>(&n), sizeof(n));
    in.read(reinterpret_cast<char *>(&d), sizeof(d));
    in.read(reinterpret_cast<char *>(&norm), sizeof(norm));

    if (!in || n != 1 || d != 1 ||
        !std::isfinite(norm) || norm <= 0)
        throw std::runtime_error("Invalid norm file");

    return norm;
}

int main(int argc, char **argv)
{
    try
    {
        if (argc < 2)
            throw std::runtime_error(
                "Expected prepare or quantize mode");

        const std::string mode = argv[1];

        if (mode == "prepare")
        {
            if (argc != 5)
                throw std::runtime_error(
                    "prepare <base> <output> <original_norm>");

            const std::string base = argv[2];
            const std::string output = argv[3];
            const std::string norm_file = argv[4];

            if (fs::exists(output))
                throw std::runtime_error(
                    "Output already exists: " + output);

            validate_float_bin(base);

            const auto original = read_header(base);
            const float expected_norm =
                read_original_norm(norm_file);

            const std::string temporary = output + ".partial";

            if (fs::exists(temporary))
                throw std::runtime_error(
                    "Temporary output already exists");

            const float actual_norm =
                diskann::prepare_base_for_inner_products<float>(
                    base, temporary);

            std::cout << std::setprecision(12)
                      << "Original norm: " << expected_norm
                      << "\nGenerated norm: " << actual_norm
                      << std::endl;

            // Require the same FP32 norm as the original index.
            if (std::memcmp(
                    &actual_norm,
                    &expected_norm,
                    sizeof(float)) != 0)
                throw std::runtime_error(
                    "MIPS norm mismatch");

            validate_float_bin(temporary);

            const auto prepared = read_header(temporary);

            if (prepared.n != original.n ||
                prepared.d != original.d + 1)
                throw std::runtime_error(
                    "Unexpected transformed dimensions");

            fs::rename(temporary, output);

            std::cout << "[PASS] MIPS preparation completed"
                      << std::endl;

            return 0;
        }

        if (mode == "quantize")
        {
            if (argc != 6)
                throw std::runtime_error(
                    "quantize <prepared_base> <prefix>"
                    " <pq_bytes> <threads>");

            const std::string base = argv[2];
            const std::string prefix = argv[3];

            const size_t chunks = std::stoul(argv[4]);
            const int threads = std::stoi(argv[5]);

            validate_float_bin(base);

            const auto h = read_header(base);

            if (chunks == 0 ||
                chunks > MAX_PQ_CHUNKS ||
                chunks > h.d ||
                threads <= 0)
                throw std::runtime_error(
                    "Invalid PQ configuration");

            const std::string pivots =
                prefix + "_pq_pivots.bin";

            const std::string codes =
                prefix + "_pq_compressed.bin";

            if (fs::exists(pivots) || fs::exists(codes))
                throw std::runtime_error(
                    "PQ output already exists");

            omp_set_num_threads(threads);
            mkl_set_num_threads(threads);

            const double sampling_rate = std::min(
                1.0,
                double(MAX_PQ_TRAINING_SET_SIZE) /
                double(h.n));

            std::cout << "Points: " << h.n
                      << "\nDimensions: " << h.d
                      << "\nPQ bytes: " << chunks
                      << "\nSampling rate: " << sampling_rate
                      << "\nThreads: " << threads
                      << "\nMetric: INNER_PRODUCT"
                      << "\nOPQ: disabled"
                      << std::endl;

            diskann::generate_quantized_data<float>(
                base,
                pivots,
                codes,
                diskann::Metric::INNER_PRODUCT,
                sampling_rate,
                chunks,
                false,
                "");

            const auto pq = read_header(codes);

            const uint64_t expected =
                8ULL + uint64_t(h.n) * chunks;

            if (pq.n != h.n ||
                pq.d != chunks ||
                fs::file_size(codes) != expected)
                throw std::runtime_error(
                    "Generated PQ codes failed validation");

            if (!fs::exists(pivots) ||
                fs::file_size(pivots) == 0)
                throw std::runtime_error(
                    "Missing PQ pivots");

            std::cout << "[PASS] PQ generation completed"
                      << std::endl;

            return 0;
        }

        throw std::runtime_error("Unknown mode");
    }
    catch (const std::exception &e)
    {
        std::cerr << "[ERROR] " << e.what() << std::endl;
        return 1;
    }
}
