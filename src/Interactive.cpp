// Interactive front end. Manual payments share the loaded accounts. Replays,
// scenarios and generated workloads always start from their own account state.
#include "Cli.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string_view>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "payguard/AuditLogger.h"
#include "payguard/Loaders.h"
#include "payguard/MetricsCollector.h"
#include "payguard/Report.h"
#include "payguard/StringUtil.h"
#include "payguard/SyntheticData.h"
#include "payguard/rules/RuleFactory.h"

namespace payguard::cli {
namespace {

namespace fs = std::filesystem;
using std::cout;
using std::string;
using std::string_view;

struct Terminal {
    bool tty = false;
    bool color = false;
#ifdef _WIN32
    HANDLE handle = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD original = 0;
#endif

    Terminal() {
#ifdef _WIN32
        tty = GetConsoleMode(handle, &original) != 0;
        color = tty && !std::getenv("NO_COLOR") &&
                SetConsoleMode(handle, original | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
#else
        tty = isatty(STDOUT_FILENO);
        const auto term = std::getenv("TERM");
        color = tty && !std::getenv("NO_COLOR") && !(term && string_view(term) == "dumb");
#endif
    }

    ~Terminal() {
#ifdef _WIN32
        if (color) SetConsoleMode(handle, original);
#endif
    }

    const char* blue() const { return color ? "\033[1;94m" : ""; }
    const char* reset() const { return color ? "\033[0m" : ""; }
    const char* tone(Verdict v) const {
        if (!color) return "";
        if (v == Verdict::Approve) return "\033[1;32m";
        return v == Verdict::Flag ? "\033[1;33m" : "\033[1;31m";
    }
};

const Terminal& term() {
    static Terminal terminal;
    return terminal;
}

void heading(string_view title) {
    cout << '\n' << term().blue() << "  " << title << term().reset()
         << "\n  " << string(67, '-') << '\n';
}

string bar(int percent) {
    const auto filled = static_cast<std::size_t>(std::clamp(percent, 0, 100) / 5);
    return "[" + string(filled, '#') + string(20 - filled, '.') + "]";
}

void progress(string_view label, int percent) {
    if (!term().tty && percent != 0 && percent != 100) return;
    cout << (term().tty ? "\r" : "") << "  " << label << "  " << term().blue()
         << bar(percent) << term().reset() << ' ' << std::right << std::setw(3) << percent << '%';
    if (percent == 100 || !term().tty) cout << '\n';
    cout << std::flush;
}

struct EndInput {};
struct Back {};

string ask(string_view prompt) {
    cout << term().blue() << "  " << prompt << " > " << term().reset() << std::flush;
    string line;
    if (!std::getline(std::cin, line)) throw EndInput{};
    const auto value = trim(line);
    if (equalsIgnoreCase(value, "q")) throw Back{};
    return string(value);
}

string field(string_view prompt) {
    for (;;) {
        const auto value = ask(prompt);
        if (!value.empty() && value.size() <= 64 && value.find_first_of("|,") == string::npos &&
            std::none_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; })) {
            return value;
        }
        cout << "  Enter 1-64 characters without commas, pipes or control characters.\n";
    }
}

std::size_t number(string_view prompt, std::size_t fallback, std::size_t maximum) {
    for (;;) {
        const auto value = ask(string(prompt) + " [" + std::to_string(fallback) + "]");
        if (value.empty()) return fallback;
        const auto n = parseInt64(value);
        if (n && *n > 0 && static_cast<std::uint64_t>(*n) <= maximum)
            return static_cast<std::size_t>(*n);
        cout << "  Enter a whole number from 1 to " << maximum << ".\n";
    }
}

std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

fs::path newDirectory(const fs::path& parent, const string& name) {
    fs::create_directories(parent);
    for (unsigned i = 1;; ++i) {
        const auto path = parent / (name + "-" + std::to_string(i));
        if (fs::create_directory(path)) return path;
    }
}

struct Entry {
    Transaction txn;
    Decision decision;
    double latency;
};

void row(const Entry& entry) {
    const auto& t = entry.txn;
    const auto& d = entry.decision;
    cout << "  " << std::left << std::setw(10) << t.id << std::setw(12) << t.cardId
         << std::setw(14) << t.city << std::right << std::setw(11) << formatMoney(t.amount)
         << "  " << term().tone(d.verdict) << std::left << std::setw(9) << toString(d.verdict)
         << term().reset() << std::right << std::setw(4) << d.riskScore;
    if (d.reason != DeclineReason::None) cout << "  " << toString(d.reason);
    for (const auto& reason : d.reasons) cout << "  " << reason;
    cout << '\n';
}

void tableHeader() {
    cout << "  ID        Card        City                  INR  Verdict  Risk  Reasons\n";
}

void explain(const Entry& entry, const std::vector<string>& names, const std::vector<double>& scores,
             bool checkCity, std::optional<Money> before, const Account* account,
             const string& previousCity) {
    const auto& t = entry.txn;
    const auto& d = entry.decision;
    heading("AUTHORIZATION  /  " + t.id);
    cout << "  " << t.cardId << "   Merchant " << t.merchantId << "   INR "
         << formatMoney(t.amount) << "   " << t.city << '\n';
    if (!previousCity.empty()) cout << "  Last trusted location    " << previousCity << '\n';

    // Hard checks stop at the first failure. Never show skipped checks as passed.
    bool stopped = false;
    auto check = [&](DeclineReason error, string_view name) {
        if (stopped) return;
        stopped = d.reason == error;
        cout << "  " << term().tone(stopped ? Verdict::Decline : Verdict::Approve)
             << (stopped ? "[FAIL] " : "[PASS] ") << term().reset() << name << '\n';
    };
    check(DeclineReason::UnknownCard, "Card exists");
    check(DeclineReason::CardBlocked, "Card active");
    check(DeclineReason::InvalidAmount, "Valid amount");
    if (checkCity) check(DeclineReason::UnknownCity, "Known city");
    check(DeclineReason::InsufficientFunds, "Sufficient funds");
    check(DeclineReason::DailyLimitExceeded, "Within daily limit");

    if (stopped) {
        cout << "  Fraud analysis skipped after " << toString(d.reason) << ".\n";
    } else {
        heading("FRAUD ANALYSIS");
        for (std::size_t i = 0; i < scores.size(); ++i) {
            const bool hit = (d.ruleHits & (1u << i)) != 0;
            cout << "  " << term().tone(hit ? Verdict::Flag : Verdict::Approve)
                 << (hit ? "[HIT]  " : "[PASS] ") << term().reset() << std::left
                 << std::setw(24) << names[i] << std::right;
            if (hit) cout << " +" << scores[i];
            cout << '\n';
        }
        cout << "\n  Risk score  " << term().tone(d.verdict) << bar(static_cast<int>(d.riskScore))
             << "  " << d.riskScore << " / 100" << term().reset() << '\n';
    }
    cout << "\n  " << term().tone(d.verdict) << toString(d.verdict) << term().reset();
    if (d.reason != DeclineReason::None) cout << "   " << toString(d.reason);
    if (d.verdict == Verdict::Flag) cout << "   Debited and flagged for review";
    if (before) {
        cout << "\n  Balance     INR " << formatMoney(*before) << " -> INR "
             << formatMoney(account->balance());
        if (!d.approved()) cout << " (unchanged)";
    }
    cout << "\n  Decision    " << entry.latency << " us\n";
}

void showAccounts(AccountStore& accounts) {
    heading("ACCOUNTS  /  INR");
    std::vector<const Account*> cards;
    accounts.forEach([&](const Account& a) { cards.push_back(&a); });
    const auto shown = std::min<std::size_t>(cards.size(), 12);
    std::partial_sort(cards.begin(), cards.begin() + shown, cards.end(),
                      [](auto a, auto b) { return a->cardId() < b->cardId(); });
    cout << "  Card        Status     Home city          Balance       Credit        Daily\n";
    for (std::size_t i = 0; i < shown; ++i) {
        const auto& a = *cards[i];
        const bool active = a.status() == CardStatus::Active;
        cout << "  " << std::left << std::setw(12) << a.cardId()
             << term().tone(active ? Verdict::Approve : Verdict::Decline)
             << std::setw(11) << (active ? "ACTIVE" : "BLOCKED") << term().reset()
             << std::setw(13) << a.homeCity() << std::right << std::setw(15) << formatMoney(a.balance())
             << std::setw(13) << formatMoney(a.creditLimit()) << std::setw(13)
             << formatMoney(a.dailyLimit()) << '\n';
    }
    if (shown < cards.size()) cout << "  Showing the first " << shown << " cards.\n";
    const auto id = ask("Card ID for details [Enter to return]");
    if (id.empty()) return;
    auto* account = accounts.find(id);
    if (!account) {
        cout << "  Unknown card " << id << '\n';
        return;
    }
    auto locked = account->lock();
    const auto spent = locked.spentToday(now());
    const auto& profile = locked.profile();
    heading("CARD  /  " + id);
    cout << "  Status           " << (locked.status() == CardStatus::Active ? "ACTIVE" : "BLOCKED")
         << "    Home " << account->homeCity()
         << "\n  Balance          INR " << formatMoney(locked.balance())
         << "\n  Credit limit     INR " << formatMoney(account->creditLimit())
         << "\n  Available funds  INR " << formatMoney(locked.balance() + account->creditLimit())
         << "\n  Spent today      INR " << formatMoney(spent) << " of " << formatMoney(account->dailyLimit())
         << "\n  Last trusted     " << (profile.hasLastLocation() ? profile.lastCity() : "No purchases yet")
         << '\n';
}

class Session {
public:
    Session(const Options& options, const Config& config, AccountStore& accounts,
            AuthorizationEngine& engine, std::size_t threads, bool checkCity)
        : options_(options), config_(config), accounts_(accounts), engine_(engine),
          threads_(threads), checkCity_(checkCity), initialBalance_(accounts.totalBalance()),
          names_(engine.ruleNames()) {}

    void menu() {
        heading("PAYGUARD    /    Payment authorization & fraud detection");
        cout << "  " << term().tone(Verdict::Approve) << "ONLINE" << term().reset()
             << "    " << accounts_.size() << " accounts    " << names_.size() << " rules    "
             << threads_ << " batch workers    Audit " << (options_.audit ? "on" : "off") << '\n'
             << "  Manual balances last for this session. Demos use separate accounts.\n";
        for (;;) {
            heading("PAYGUARD    /    Main menu");
            cout << "  [1] New payment                  [6] Performance benchmark\n"
                    "  [2] Account details              [7] Fraud alerts\n"
                    "  [3] Simulate fraud               [8] Transaction history\n"
                    "  [4] Run sample transactions      [9] System statistics\n"
                    "  [5] Generate synthetic data      [0] Exit\n\n";
            const auto choice = ask("Choose 0-9");
            if (choice == "0") return;
            try {
                if (choice == "1") payment();
                else if (choice == "2") showAccounts(accounts_);
                else if (choice == "3") simulate();
                else if (choice == "4") batch(false);
                else if (choice == "5") generate(true);
                else if (choice == "6") batch(true);
                else if (choice == "7") history(true);
                else if (choice == "8") history(false);
                else if (choice == "9") statistics();
                else cout << "  Invalid choice. Select 0-9.\n";
            } catch (const Back&) {
                cout << "  Returned to menu.\n";
            } catch (const std::exception& e) {
                cout << '\n' << term().tone(Verdict::Decline) << "  Error: " << e.what()
                     << term().reset() << '\n';
            }
        }
    }

private:
    const fs::path& directory() {
        if (root_.empty()) {
            root_ = newDirectory(options_.outputDir, "session-" + std::to_string(now()));
            cout << "  Session files    " << root_.string() << '\n';
        }
        return root_;
    }

    void authorize(AccountStore& store, AuthorizationEngine& engine, Transaction t, bool demo,
                   bool detail) {
        t.id = (demo ? "D" : "P") + std::to_string(entries_.size() + 1);
        auto* account = store.find(t.cardId);
        std::optional<Money> before;
        string previous;
        if (account) {
            auto lock = account->lock();
            before = lock.balance();
            if (lock.profile().hasLastLocation()) previous = lock.profile().lastCity();
        }

        // Open before allowing a debit. Report the real decision even if a later write fails.
        std::unique_ptr<AuditLogger> audit;
        if (options_.audit) {
            audit = std::make_unique<AuditLogger>((directory() / "audit.log").string(),
                                                  AuditLogger::Mode::Sync);
        }
        std::vector<double> scores;
        const auto start = std::chrono::steady_clock::now();
        auto decision = engine.process(t, &scores);
        const auto elapsed = std::chrono::steady_clock::now() - start;
        const auto us = std::chrono::duration<double, std::micro>(elapsed).count();
        if (!demo && decision.approved()) manualSpend_ += t.amount;
        entries_.push_back({std::move(t), std::move(decision), us});
        const auto& entry = entries_.back();
        if (detail) {
            explain(entry, names_, scores, demo ? config_.engine.declineUnknownCity : checkCity_,
                    before, account, previous);
        } else {
            row(entry);
        }
        if (audit) {
            string line;
            AuditLogger::appendLine(line, entry.txn, entry.decision, us);
            audit->write(std::move(line));
            audit->close();
        }
    }

    void payment() {
        heading("NEW PAYMENT  /  q to cancel");
        Transaction t;
        t.cardId = field("Card ID");
        t.merchantId = field("Merchant ID");
        for (;;) {
            const auto amount = parseMoney(ask("Amount in INR"));
            if (amount && *amount > 0) {
                t.amount = *amount;
                break;
            }
            cout << "  Enter a positive amount with at most two decimal places.\n";
        }
        t.city = field("City");
        t.timestamp = now();
        authorize(accounts_, engine_, std::move(t), false, true);
    }

    void simulate() {
        heading("FRAUD SCENARIOS");
        cout << "  [1] Rapid card testing           [4] Blocklisted merchant\n"
                "  [2] Impossible travel            [5] Round-amount burst\n"
                "  [3] Unusually large payment      [6] Combined attack\n"
                "  [0] Back\n";
        const auto choice = ask("Scenario");
        if (choice == "0") return;
        if (choice.size() != 1 || choice[0] < '1' || choice[0] > '6') {
            cout << "  Select a scenario from 1 to 6.\n";
            return;
        }

        AccountStore sandbox;
        sandbox.add("DEMO", rupees(50000), 0, rupees(50000), "Pune", CardStatus::Active);
        auto cities = std::make_shared<CityTable>();
        cities->add("Pune", {18.5204, 73.8567});
        cities->add("Dubai", {25.2048, 55.2708});
        auto blocked = std::make_shared<std::unordered_set<string>>();
        blocked->insert("M666");
        AuthorizationEngine engine(sandbox, RuleFactory().createAll(config_.rules, {blocked, cities}),
                                   engine_.options(), cities);

        // Time is simulated, including the history used to establish the spending baseline.
        std::vector<Transaction> sequence;
        auto charge = [&](int seconds, int amount, string city = "Pune", string merchant = "M501") {
            sequence.push_back({"", "DEMO", merchant, rupees(amount), city, 1728000000 + seconds});
        };
        heading("SIMULATION  /  DEMO card  /  INR 50000.00");
        switch (choice[0]) {
            case '1':
                cout << "  Six small payments four seconds apart on the same card.\n";
                for (int i = 0; i < 6; ++i) charge(i * 4, 10 + i * 5);
                break;
            case '2':
                cout << "  A Pune purchase followed by a Dubai purchase five minutes later.\n";
                charge(0, 450);
                charge(300, 750, "Dubai");
                break;
            case '3':
                cout << "  Ten purchases near INR 450 establish the baseline. Then INR 6500.\n";
                for (int i = 0; i < 10; ++i) charge(i * 300, 400 + i * 10);
                charge(3000, 6500);
                break;
            case '4':
                cout << "  Merchant M666 is on the demonstration blocklist.\n";
                charge(0, 350, "Pune", "M666");
                break;
            case '5':
                cout << "  Three round payments two minutes apart.\n";
                for (int i = 1; i <= 3; ++i) charge(i * 120, 1000 * i);
                break;
            case '6':
                cout << "  Five Pune payments, then a sixth in Dubai within 50 seconds.\n";
                for (int i = 0; i < 5; ++i) charge(i * 10, 10 * (i + 1));
                charge(50, 75, "Dubai");
                break;
        }
        if (options_.audit) directory();
        if (sequence.size() > 1) tableHeader();
        for (std::size_t i = 0; i < sequence.size(); ++i) {
            authorize(sandbox, engine, std::move(sequence[i]), true, i + 1 == sequence.size());
        }
    }

    void generate(bool customize) {
        SyntheticOptions options;
        if (customize) {
            heading("GENERATE SYNTHETIC DATA  /  Enter accepts defaults, q cancels");
            options.accounts = number("Accounts", options.accounts, 100000);
            options.transactions = number("Transactions", options.transactions, 5000000);
            options.seed = number("Random seed", options.seed, 2147483647);
        }
        options.outDir = newDirectory(directory(), "data").string();
        cout << "  " << withThousands(options.transactions) << " requested payments, "
             << withThousands(options.accounts) << " cards, 2% target fraud, seed " << options.seed << '\n';
        progress("Generating", 0);
        generateData(options, [](int step) { progress("Generating", step * 20); });
        generated_ = options.outDir;
        if (customize) cout << "  Choose 6 to benchmark this dataset.\n";
    }

    void batch(bool benchmark) {
        Options batchOptions = options_;
        batchOptions.interactive = false;
        if (benchmark) {
            heading("PERFORMANCE BENCHMARK  /  Real CSV pipeline");
            if (generated_.empty()) {
                cout << "  A fresh dataset of 1,000,000 payments will be generated first.\n";
            } else {
                cout << "  Using " << generated_.string() << '\n';
            }
            batchOptions.threads = number("Workers", threads_, std::max<std::size_t>(threads_, 128));
            if (generated_.empty()) generate(false);
            batchOptions.dataDir = generated_.string();
            batchOptions.accounts.reset();
            batchOptions.transactions.reset();
            batchOptions.blocklist.reset();
            batchOptions.cities.reset();
            batchOptions.labels.reset();
        } else {
            heading("SAMPLE REPLAY  /  Fresh accounts");
        }
        batchOptions.outputDir = newDirectory(directory(), benchmark ? "benchmark" : "sample").string();
        const auto result = run(batchOptions, [](int percent) { progress("Processing", percent); });
        latest_ = batchOptions.outputDir;
        if (result != 0) cout << "  Warning: the balance check failed.\n";
    }

    void preview(const string& name, std::size_t limit) const {
        if (latest_.empty()) return;
        const auto path = latest_ / name;
        heading("LATEST BATCH  /  " + latest_.filename().string());
        if (!options_.audit && name == "audit.log") {
            cout << "  Batch history disabled by --no-audit.\n";
            return;
        }
        std::ifstream in(path);
        if (!in) throw IoError("cannot open " + path.string());
        string line;
        for (std::size_t i = 0; i < limit && std::getline(in, line); ++i) cout << line << '\n';
        cout << "  Full file    " << path.string() << '\n';
    }

    void history(bool alerts) const {
        heading(alerts ? "FRAUD ALERTS  /  Highest risk first" : "TRANSACTION HISTORY  /  Latest first");
        std::vector<const Entry*> matches;
        for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
            if (!alerts || it->decision.isFraudAlert()) matches.push_back(&*it);
        }
        if (alerts) {
            std::stable_sort(matches.begin(), matches.end(), [](auto a, auto b) {
                return a->decision.riskScore > b->decision.riskScore;
            });
        }
        if (matches.empty()) {
            cout << "  No matching payments or scenarios yet.\n";
        } else {
            cout << "  P = manual payment    D = simulation\n";
            tableHeader();
            for (const auto* e : matches) row(*e);
        }
        if (alerts && !latest_.empty()) cout << "\n  Batch review queue contains flagged payments only.\n";
        preview(alerts ? "alerts.csv" : "audit.log", 32);
    }

    void statistics() const {
        heading("SYSTEM STATISTICS  /  Payments and simulations");
        MetricsCollector metrics(1, names_);
        std::size_t manual = 0;
        for (const auto& e : entries_) {
            metrics.record(0, e.txn, e.decision, e.latency);
            if (e.txn.id.front() == 'P') ++manual;
        }
        const auto m = metrics.summarize();
        const auto balance = accounts_.totalBalance();
        const bool ok = initialBalance_ - manualSpend_ == balance && !accounts_.overdrawnCount();
        cout << "  Manual payments " << manual << "    Simulated payments " << entries_.size() - manual
             << "\n  APPROVE " << m.approved << "    FLAG " << m.flagged << "    DECLINE " << m.declined
             << "\n  Decision latency (us)    p50 " << m.latency.p50 << "    p99 " << m.latency.p99 << '\n';
        for (std::size_t i = 0; i < names_.size(); ++i)
            cout << "  " << std::left << std::setw(24) << names_[i] << std::right << m.ruleHits[i] << '\n';
        cout << "\n  Manual spend    INR " << formatMoney(manualSpend_)
             << "\n  Manual balance check    " << term().tone(ok ? Verdict::Approve : Verdict::Decline)
             << (ok ? "PASSED" : "FAILED") << term().reset() << '\n';
        if (!root_.empty()) cout << "  Session files    " << root_.string() << '\n';
        preview("metrics.txt", 15);
    }

    const Options& options_;
    const Config& config_;
    AccountStore& accounts_;
    AuthorizationEngine& engine_;
    const std::size_t threads_;
    const bool checkCity_;
    const Money initialBalance_;
    const std::vector<string> names_;
    Money manualSpend_ = 0;
    std::vector<Entry> entries_;
    fs::path root_;
    fs::path generated_;
    fs::path latest_;
};

}  // namespace

void showBatchSummary(const RunReport& report) {
    const auto& m = report.metrics;
    heading("BATCH RESULTS  /  " + withThousands(m.total) + " transactions");
    cout << "  " << term().tone(Verdict::Approve) << "APPROVE " << withThousands(m.approved)
         << term().tone(Verdict::Flag) << "    FLAG " << withThousands(m.flagged)
         << term().tone(Verdict::Decline) << "    DECLINE " << withThousands(m.declined)
         << term().reset() << "\n  Workers         " << report.threads
         << "\n  Throughput      " << withThousands(static_cast<std::uint64_t>(report.pipeline.throughput()))
         << " txns/sec\n  Decision time   p50 " << m.latency.p50 << " us    p99 " << m.latency.p99
         << " us\n  Malformed rows  " << report.transactionStats.malformed << '\n';
    if (m.hasLabels) {
        cout << "  Fraud recall    " << formatPercent(m.accuracy.recall())
             << "    Rules only " << formatPercent(m.accuracy.ruleRecall())
             << "\n  False positives " << formatPercent(m.accuracy.falsePositiveRate())
             << "    Precision " << formatPercent(m.accuracy.precision()) << '\n';
    }
    const bool ok = report.balance.passed();
    cout << "  Balance check   " << term().tone(ok ? Verdict::Approve : Verdict::Decline)
         << (ok ? "PASSED" : "FAILED") << term().reset() << '\n';
}

int interactive(const Options& options, const Config& config, AccountStore& accounts,
                AuthorizationEngine& engine, std::size_t threads, bool checkCity) {
    try {
        Session(options, config, accounts, engine, threads, checkCity).menu();
    } catch (const EndInput&) {
        // A closed input stream ends the session, including during a prompt.
    } catch (const Back&) {
        // q at the main menu.
    }
    cout << "\n  Session ended. Input account files were left unchanged.\n";
    return 0;
}

}  // namespace payguard::cli
