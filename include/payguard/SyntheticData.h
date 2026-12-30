#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace payguard {

struct SyntheticOptions {
    std::size_t accounts = 10'000;
    std::size_t transactions = 1'000'000;
    double fraudRate = 0.02;
    int days = 30;
    std::uint64_t seed = 42;
    std::size_t malformed = 0;
    std::string outDir = "data/generated";
    std::int64_t start = 1'728'000'000;  // 2024-10-04 UTC
};

// Reports completed phases (1-5) when an interactive progress callback is supplied.
void generateData(const SyntheticOptions& options, std::function<void(int)> progress = {});

}  // namespace payguard
