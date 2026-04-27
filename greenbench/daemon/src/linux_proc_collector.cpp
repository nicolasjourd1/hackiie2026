#include "greenbench/daemon/linux_proc_collector.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {
/**
 * @brief Vérifie qu'une chaine représente un entier décimal strictement
 * positif.
 */
bool
is_all_digits(const std::string& s)
{
    if (s.empty()) {
        return false;
    }
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

/**
 * @brief Lit un fichier texte complet en mémoire.
 */
std::optional<std::string>
read_file_text(const std::filesystem::path& path)
{
    std::ifstream in(path);
    if (!in) {
        return std::nullopt;
    }
    std::ostringstream oss;
    oss << in.rdbuf();
    return oss.str();
}

/**
 * @brief Deltas CPU globaux lus depuis /proc/stat.
 */
struct cpu_jiffies
{
    /** Somme des compteurs CPU globaux en jiffies depuis le boot. */
    long long total{ 0 };
    /** Temps idle (+ iowait) en jiffies depuis le boot. */
    long long idle{ 0 };
};

/**
 * @brief Lit les jiffies CPU globales depuis /proc/stat.
 */
std::optional<cpu_jiffies>
read_cpu_jiffies()
{
    std::ifstream in("/proc/stat");
    if (!in) {
        return std::nullopt;
    }

    std::string cpu_tag;
    long long user = 0;
    long long nice = 0;
    long long system = 0;
    long long idle = 0;
    long long iowait = 0;
    long long irq = 0;
    long long softirq = 0;
    long long steal = 0;

    in >> cpu_tag >> user >> nice >> system >> idle >> iowait >> irq >>
      softirq >> steal;
    if (!in || cpu_tag != "cpu") {
        return std::nullopt;
    }

    cpu_jiffies out;
    out.total = user + nice + system + idle + iowait + irq + softirq + steal;
    out.idle = idle + iowait;
    return out;
}

/**
 * @brief Lit les temps CPU d'un PID depuis /proc/<pid>/stat.
 */
std::optional<greenbench::daemon::proc_times>
read_proc_times_from_stat(int pid)
{
    const std::filesystem::path stat_path =
      std::filesystem::path("/proc") / std::to_string(pid) / "stat";
    const auto stat_content_opt = read_file_text(stat_path);
    if (!stat_content_opt.has_value()) {
        return std::nullopt;
    }

    const std::string& s = stat_content_opt.value();

    const auto l = s.find('(');
    const auto r = s.rfind(')');
    if (l == std::string::npos || r == std::string::npos || r <= l) {
        return std::nullopt;
    }

    greenbench::daemon::proc_times out;
    out.comm = s.substr(l + 1, r - l - 1);

    if (r + 2 >= s.size()) {
        return std::nullopt;
    }

    std::istringstream tail(s.substr(r + 2));
    std::vector<std::string> tokens;
    std::string tok;

    while (tail >> tok) {
        tokens.push_back(tok);
    }

    if (tokens.size() < 13) {
        return std::nullopt;
    }

    try {
        // Dans /proc/<pid>/stat, utime/stime sont les champs 14/15 (1-based).
        // Ici tokens commence au champ 3, d'où indices 11 et 12.
        out.utime_jiffies = std::stoll(tokens[11]);
        out.stime_jiffies = std::stoll(tokens[12]);
    } catch (...) {
        return std::nullopt;
    }

    return out;
}

} // namespace

namespace greenbench::daemon {

/**
 * @brief Produit un snapshot CPU système + processus.
 */
std::optional<proc_snapshot>
linux_proc_collector::collect() const
{
    const auto cpu_opt = read_cpu_jiffies();
    if (!cpu_opt.has_value()) {
        return std::nullopt;
    }

    proc_snapshot snap;
    snap.total_cpu_jiffies = cpu_opt.value().total;
    snap.idle_cpu_jiffies = cpu_opt.value().idle;

    for (const auto& entry : std::filesystem::directory_iterator("/proc")) {
        if (!entry.is_directory()) {
            continue;
        }

        const std::string pid_str = entry.path().filename().string();
        if (!is_all_digits(pid_str)) {
            continue;
        }

        int pid = 0;
        try {
            pid = std::stoi(pid_str);
        } catch (...) {
            continue;
        }

        const auto proc_opt = read_proc_times_from_stat(pid);
        if (!proc_opt.has_value()) {
            continue;
        }

        snap.by_pid.emplace(pid, proc_opt.value());
    }

    return snap;
}

/**
 * @brief Calcule les deltas CPU par processus entre deux snapshots.
 */
std::vector<proc_delta>
linux_proc_collector::diff(const proc_snapshot& prev, const proc_snapshot& curr)
{
    std::vector<proc_delta> out;

    const long long total_delta =
      curr.total_cpu_jiffies - prev.total_cpu_jiffies;
    if (total_delta <= 0) {
        return out;
    }

    for (const auto& [pid, curr_t] : curr.by_pid) {
        const auto it_prev = prev.by_pid.find(pid);
        if (it_prev == prev.by_pid.end()) {
            continue;
        }

        const long long prev_sum =
          it_prev->second.utime_jiffies + it_prev->second.stime_jiffies;
        const long long curr_sum = curr_t.utime_jiffies + curr_t.stime_jiffies;
        const long long d = curr_sum - prev_sum;
        if (d <= 0) {
            continue;
        }

        proc_delta row;
        row.pid = pid;
        row.comm = curr_t.comm;
        row.delta_jiffies = d;
        // Part CPU = jiffies du processus / jiffies CPU globales intervalle.
        row.cpu_share =
          static_cast<double>(d) / static_cast<double>(total_delta);
        if (row.cpu_share < 0.0) {
            row.cpu_share = 0.0;
        }
        if (row.cpu_share > 1.0) {
            row.cpu_share = 1.0;
        }

        out.push_back(std::move(row));
    }

    std::sort(
      out.begin(), out.end(), [](const proc_delta& a, const proc_delta& b) {
          return a.delta_jiffies > b.delta_jiffies;
      });

    return out;
}

} // namespace greenbench::daemon