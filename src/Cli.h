#pragma once

#include <functional>
#include <optional>
#include <string>

#include "payguard/AuthorizationEngine.h"
#include "payguard/Config.h"
#include "payguard/Report.h"

namespace payguard::cli {

struct Options {
    std::string dataDir = "data";
    std::optional<std::string> accounts;
    std::optional<std::string> transactions;
    std::optional<std::string> blocklist;
    std::optional<std::string> cities;
    std::optional<std::string> labels;
    std::string config = "config/rules.json";
    std::string outputDir = "output";
    std::optional<std::size_t> threads;
    std::size_t consoleAlerts = 10;
    std::size_t topK = 10;
    bool interactive = false;
    bool audit = true;
};

int run(const Options& options, const std::function<void(int)>& progress = {});
void showBatchSummary(const RunReport& report);
int interactive(const Options& options, const Config& config, AccountStore& accounts,
                AuthorizationEngine& engine, std::size_t threads, bool checkCity);

}  // namespace payguard::cli
