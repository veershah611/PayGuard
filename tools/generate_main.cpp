// Command-line front end for the shared synthetic workload generator.
#include <iostream>
#include <string>

#include "payguard/StringUtil.h"
#include "payguard/SyntheticData.h"

namespace {

void usage() {
    std::cout << R"(Usage: generate_data [options]
  --accounts N       number of cards                       [10000]
  --transactions M   approximate number of transactions    [1000000]
  --fraud-rate F     fraction of transactions that are fraud [0.02]
  --days D           length of the simulated period        [30]
  --malformed K      malformed rows to inject              [0]
  --seed S           random seed                           [42]
  --out DIR          output directory                      [data/generated]
)";
}

}  // namespace

int main(int argc, char** argv) {
    payguard::SyntheticOptions o;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            usage();
            return 0;
        }
        if (i + 1 >= argc) {
            std::cerr << "error: " << arg << " needs a value\n";
            return 2;
        }
        const std::string value = argv[++i];
        const auto integer = payguard::parseInt64(value);
        const auto real = payguard::parseDouble(value);
        if (arg == "--out") {
            o.outDir = value;
        } else if (arg == "--fraud-rate" && real && *real >= 0.0 && *real < 1.0) {
            o.fraudRate = *real;
        } else if (integer && *integer >= 0 && arg == "--accounts" && *integer > 0) {
            o.accounts = static_cast<std::size_t>(*integer);
        } else if (integer && *integer > 0 && arg == "--transactions") {
            o.transactions = static_cast<std::size_t>(*integer);
        } else if (integer && *integer >= 4 && arg == "--days") {
            o.days = static_cast<int>(*integer);
        } else if (integer && *integer >= 0 && arg == "--malformed") {
            o.malformed = static_cast<std::size_t>(*integer);
        } else if (integer && arg == "--seed") {
            o.seed = static_cast<std::uint64_t>(*integer);
        } else {
            std::cerr << "error: bad option or value: " << arg << ' ' << value << '\n';
            usage();
            return 2;
        }
    }
    if (o.accounts > 9'999'999) {
        std::cerr << "error: at most 9,999,999 accounts\n";
        return 2;
    }
    try {
        payguard::generateData(o);
    } catch (const std::exception& e) {
        std::cerr << "fatal: " << e.what() << '\n';
        return 1;
    }
    return 0;
}
