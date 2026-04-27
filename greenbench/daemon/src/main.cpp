#include "greenbench/core/co2.hpp"
#include "greenbench/daemon/linux_proc_collector.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

/**
 * @brief Flag d'arrêt.
 */
std::atomic<bool> g_should_stop{ false };

/**
 * @brief Statistiques du daemon, visibles le fichier rollup du daemon.
 */
struct daemon_stats
{
    std::string start_ts;
    std::string last_ts;
    int ticks_written{ 0 };
    int proc_rows_written{ 0 };
    double total_kwh{ 0.0 };
    double total_co2_g{ 0.0 };
    double uptime_s{ 0.0 };
    double last_interval_kwh{ 0.0 };
    double last_interval_co2_g{ 0.0 };
    double last_g_per_s{ 0.0 };
    double avg_g_per_s{ 0.0 };
    double last_cpu_busy_ratio{ 0.0 };
    double last_power_w{ 0.0 };
    std::string last_energy_source{ "fallback_cpu" };
};

/**
 * @brief Estimation de l'énergie sur un intervalle d'échantillonnage.
 */
struct interval_estimate
{
    double kwh{ 0.0 };
    double power_w{ 0.0 };
    std::string source{ "fallback_cpu" };
};

/**
 * @brief Handler de signal pour l'arrêt.
 * @param signal recu
 */
void
handle_signal(int)
{
    g_should_stop.store(true);
}

/**
 * @brief Échappe les caractères spéciaux.
 * @param s Chaine brute.
 * @return Chaine compatible JSON.
 */
std::string
json_escape(const std::string& s)
{
    std::ostringstream oss;
    for (const char c : s) {
        switch (c) {
            case '"':
                oss << "\\\"";
                break;
            case '\\':
                oss << "\\\\";
                break;
            case '\n':
                oss << "\\n";
                break;
            case '\r':
                oss << "\\r";
                break;
            case '\t':
                oss << "\\t";
                break;
            default:
                oss << c;
                break;
        }
    }
    return oss.str();
}

/**
 * @brief Affiche l'aide de greenbench-daemon.
 */
void
print_usage()
{
    std::cout
      << "greenbench-daemon --interval <seconds> --iterations <n> --country "
         "<FR|DE|...>\n"
      << "  [--intensity <g_per_kwh>] [--out-total <path.jsonl>] [--out-proc "
         "<path.jsonl>] [--out-rollup <path.json>] [--top <n>]\n"
      << "  [--continuous] [--fallback-power-w <watt>] "
         "[--fallback-peak-power-w <watt>] [--clear-output]\n"
      << "Example: greenbench-daemon --interval 2 --continuous --country FR "
         "--out-proc data/process_samples.jsonl --out-rollup "
         "data/rollup.json\n";
}

std::string
now_iso8601_utc()
{
    using clock = std::chrono::system_clock;
    const auto now = clock::now();
    const std::time_t t = clock::to_time_t(now);

    std::tm tm_utc{};
    gmtime_r(&t, &tm_utc);

    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

/**
 * @brief Crée les répertoires parents d'un fichier si nécessaire.
 * @param out_path Chemin cible.
 */
void
ensure_parent_dir(const std::string& out_path)
{
    const std::filesystem::path p(out_path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }
}

/**
 * @brief Vide un fichier de sortie existant ou le crée s'il n'existe pas.
 * @param out_path Chemin cible.
 */
void
clear_file(const std::string& out_path)
{
    ensure_parent_dir(out_path);
    std::ofstream out(out_path, std::ios::trunc);
    if (!out) {
        throw std::runtime_error("cannot clear output file: " + out_path);
    }
}

/**
 * @brief Ajoute un échantillon de total au format JSONL.
 */
void
append_total_jsonl(const std::string& out_path,
                   const std::string& timestamp,
                   const std::string& country,
                   const std::string& source,
                   double sample_kwh,
                   double intensity_g_per_kwh,
                   double co2_g,
                   int tick)
{
    ensure_parent_dir(out_path);
    std::ofstream out(out_path, std::ios::app);
    if (!out) {
        throw std::runtime_error("cannot open output file: " + out_path);
    }

    out << "{"
        << "\"ts\":\"" << timestamp << "\","
        << "\"tick\":" << tick << ","
        << "\"country\":\"" << json_escape(country) << "\","
        << "\"sample_kwh\":" << sample_kwh << ","
        << "\"intensity_g_per_kwh\":" << intensity_g_per_kwh << ","
        << "\"co2_g\":" << co2_g << ","
        << "\"source\":\"" << json_escape(source) << "\""
        << "}\n";
}

/**
 * @brief Ajoute un échantillon par processus au format JSONL.
 */
void
append_proc_jsonl(const std::string& out_path,
                  const std::string& timestamp,
                  int tick,
                  const std::string& country,
                  int pid,
                  const std::string& comm,
                  double cpu_share,
                  double sample_kwh,
                  double intensity_g_per_kwh,
                  double co2_g,
                  const std::string& source)
{
    ensure_parent_dir(out_path);
    std::ofstream out(out_path, std::ios::app);
    if (!out) {
        throw std::runtime_error("cannot open output file: " + out_path);
    }

    out << "{"
        << "\"ts\":\"" << timestamp << "\","
        << "\"tick\":" << tick << ","
        << "\"country\":\"" << json_escape(country) << "\","
        << "\"pid\":" << pid << ","
        << "\"process\":\"" << json_escape(comm) << "\","
        << "\"cpu_share\":" << cpu_share << ","
        << "\"sample_kwh\":" << sample_kwh << ","
        << "\"intensity_g_per_kwh\":" << intensity_g_per_kwh << ","
        << "\"co2_g\":" << co2_g << ","
        << "\"source\":\"" << json_escape(source) << "\""
        << "}\n";
}

/**
 * @brief Écrit l'etat agrégé courant au format JSON.
 */
void
write_rollup_json(const std::string& out_path,
                  const daemon_stats& stats,
                  int interval_s,
                  int top_n,
                  const std::string& country,
                  bool continuous,
                  double fallback_power_w)
{
    ensure_parent_dir(out_path);
    std::ofstream out(out_path, std::ios::trunc);
    if (!out) {
        throw std::runtime_error("cannot write rollup file: " + out_path);
    }

    out << "{\n"
        << "  \"schema_version\": \"1.0\",\n"
        << "  \"mode\": \"" << (continuous ? "continuous" : "bounded")
        << "\",\n"
        << "  \"country\": \"" << json_escape(country) << "\",\n"
        << "  \"interval_s\": " << interval_s << ",\n"
        << "  \"top_n\": " << top_n << ",\n"
        << "  \"fallback_power_w\": " << fallback_power_w << ",\n"
        << "  \"start_ts\": \"" << stats.start_ts << "\",\n"
        << "  \"last_ts\": \"" << stats.last_ts << "\",\n"
        << "  \"ticks_written\": " << stats.ticks_written << ",\n"
        << "  \"proc_rows_written\": " << stats.proc_rows_written << ",\n"
        << "  \"total_kwh\": " << stats.total_kwh << ",\n"
        << "  \"total_co2_g\": " << stats.total_co2_g << ",\n"
        << "  \"uptime_s\": " << stats.uptime_s << ",\n"
        << "  \"last_interval_kwh\": " << stats.last_interval_kwh << ",\n"
        << "  \"last_interval_co2_g\": " << stats.last_interval_co2_g << ",\n"
        << "  \"current_g_per_s\": " << stats.last_g_per_s << ",\n"
        << "  \"avg_g_per_s\": " << stats.avg_g_per_s << ",\n"
        << "  \"last_cpu_busy_ratio\": " << stats.last_cpu_busy_ratio << ",\n"
        << "  \"last_power_w\": " << stats.last_power_w << ",\n"
        << "  \"last_energy_source\": \""
        << json_escape(stats.last_energy_source) << "\"\n"
        << "}\n";
}

/**
 * @brief Lit le compteur d'énergie Intel RAPL en microjoules.
 *
 * RAPL expose un compteur cumulatif dans /sys. La différence entre deux
 * lectures donne l'energie consommée sur l'intervalle.
 */
std::optional<long long>
read_rapl_energy_uj()
{
    // Path intel, si pas dispo, fallback
    static const char* PATH = "/sys/class/powercap/intel-rapl:0/energy_uj";
    std::ifstream in(PATH);
    if (!in) {
        return std::nullopt;
    }

    long long v = 0;
    in >> v;
    if (!in) {
        return std::nullopt;
    }

    return v;
}

/**
 * @brief Calcule la part CPU occupée entre deux snapshots /proc.
 *
 * Le terme "jiffies" désigne l'unite de temps noyau Linux utilisée pour
 * comptabiliser le temps CPU cumulé depuis le boot.
 */
double
cpu_busy_ratio(const greenbench::daemon::proc_snapshot& prev,
               const greenbench::daemon::proc_snapshot& curr)
{
    const long long total_delta =
      curr.total_cpu_jiffies - prev.total_cpu_jiffies;
    if (total_delta <= 0) {
        return 0.0;
    }

    const long long idle_delta = curr.idle_cpu_jiffies - prev.idle_cpu_jiffies;
    // busy = 1 - fraction idle sur l'intervalle observe.
    double busy = 1.0 - (static_cast<double>(idle_delta) /
                         static_cast<double>(total_delta));
    if (busy < 0.0) {
        busy = 0.0;
    }
    if (busy > 1.0) {
        busy = 1.0;
    }
    return busy;
}

/**
 * @brief Estime l'énergie de l'intervalle via RAPL, sinon via un modèle CPU.
 *
 * Si RAPL est disponible, la mesure est matérielle. Sinon, on interpole une
 * puissance entre idle (fallback_power_w) et charge (fallback_peak_power_w)
 * avec le ratio d'occupation CPU.
 */
interval_estimate
interval_kwh_from_rapl_or_fallback(std::optional<long long> prev_uj,
                                   std::optional<long long> curr_uj,
                                   int interval_s,
                                   double fallback_power_w,
                                   double fallback_peak_power_w,
                                   double busy_ratio)
{
    if (prev_uj.has_value() && curr_uj.has_value() &&
        curr_uj.value() >= prev_uj.value()) {
        const double delta_j =
          static_cast<double>(curr_uj.value() - prev_uj.value()) / 1'000'000.0;
        interval_estimate out;
        // Conversion physique: J -> kWh, 1 kWh = 3 600 000 J.
        out.kwh = delta_j / 3'600'000.0;
        out.power_w = delta_j / static_cast<double>(interval_s);
        out.source = "rapl";
        return out;
    }

    const double power_span =
      std::max(0.0, fallback_peak_power_w - fallback_power_w);
    const double power_w = fallback_power_w + power_span * busy_ratio;
    const double j = power_w * static_cast<double>(interval_s); // W*s

    interval_estimate out;
    out.kwh = j / 3'600'000.0;
    out.power_w = power_w;
    out.source = "fallback_cpu";
    return out;
}

} // namespace

/**
 * @brief Point d'entrée de greenbench-daemon.
 */
int
main(int argc, char** argv)
{
    int interval_s = 2;
    int iterations = 20;
    bool continuous = false;
    int top_n = 10;
    std::string country = "FR";
    std::string out_total = "data/samples.jsonl";
    std::string out_proc = "data/process_samples.jsonl";
    std::string out_rollup = "data/rollup.json";
    double fallback_power_w = 35.0;
    double fallback_peak_power_w = 95.0;
    bool clear_output = false;
    std::optional<double> intensity_override;

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];

        if (arg == "--interval" && i + 1 < argc) {
            interval_s = std::atoi(argv[++i]);
        } else if (arg == "--iterations" && i + 1 < argc) {
            iterations = std::atoi(argv[++i]);
        } else if (arg == "--continuous") {
            continuous = true;
        } else if (arg == "--top" && i + 1 < argc) {
            top_n = std::atoi(argv[++i]);
        } else if (arg == "--country" && i + 1 < argc) {
            country = argv[++i];
        } else if (arg == "--out-total" && i + 1 < argc) {
            out_total = argv[++i];
        } else if (arg == "--out-proc" && i + 1 < argc) {
            out_proc = argv[++i];
        } else if (arg == "--out-rollup" && i + 1 < argc) {
            out_rollup = argv[++i];
        } else if (arg == "--intensity" && i + 1 < argc) {
            intensity_override = std::atof(argv[++i]);
        } else if (arg == "--fallback-power-w" && i + 1 < argc) {
            fallback_power_w = std::atof(argv[++i]);
        } else if (arg == "--fallback-peak-power-w" && i + 1 < argc) {
            fallback_peak_power_w = std::atof(argv[++i]);
        } else if (arg == "--clear-output") {
            clear_output = true;
        } else if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            print_usage();
            return 1;
        }
    }

    if (interval_s <= 0 || top_n <= 0 || fallback_power_w <= 0.0 ||
        fallback_peak_power_w < fallback_power_w) {
        std::cerr << "interval > 0, top > 0, fallback-power-w > 0 and "
                     "fallback-peak-power-w >= fallback-power-w required\n";
        return 1;
    }

    if (!continuous && iterations <= 1) {
        std::cerr << "iterations > 1 required unless --continuous is used\n";
        return 1;
    }

    try {
        greenbench::carbon_estimator estimator;
        greenbench::daemon::linux_proc_collector collector;

        if (clear_output) {
            clear_file(out_total);
            clear_file(out_proc);
            clear_file(out_rollup);
        }

        auto prev_snap_opt = collector.collect();
        if (!prev_snap_opt.has_value()) {
            std::cerr << "Error: cannot read /proc snapshots\n";
            return 1;
        }

        auto prev_rapl_uj = read_rapl_energy_uj();

        daemon_stats stats;
        stats.start_ts = now_iso8601_utc();
        stats.last_ts = stats.start_ts;

        int tick = 0;

        while (!g_should_stop.load()) {
            if (!continuous && tick >= iterations) {
                break;
            }

            tick += 1;
            std::this_thread::sleep_for(std::chrono::seconds(interval_s));

            if (g_should_stop.load()) {
                break;
            }

            const auto curr_snap_opt = collector.collect();
            if (!curr_snap_opt.has_value()) {
                std::cerr << "tick=" << tick << " warning: /proc read failed\n";
                continue;
            }

            const auto curr_rapl_uj = read_rapl_energy_uj();
            const double busy_ratio =
              cpu_busy_ratio(prev_snap_opt.value(), curr_snap_opt.value());

            const auto interval_est =
              interval_kwh_from_rapl_or_fallback(prev_rapl_uj,
                                                 curr_rapl_uj,
                                                 interval_s,
                                                 fallback_power_w,
                                                 fallback_peak_power_w,
                                                 busy_ratio);
            const double interval_kwh = interval_est.kwh;

            // Trie par delta CPU deja fait dans diff(); on prend ensuite le top
            // N
            const auto deltas = greenbench::daemon::linux_proc_collector::diff(
              prev_snap_opt.value(), curr_snap_opt.value());

            // ligne total (estimation intervalle machine)
            const auto total_result = estimator.estimate(
              { .energy_kwh = interval_kwh,
                .country_code = country,
                .intensity_override_g_per_kw = intensity_override });

            const auto ts = now_iso8601_utc();

            append_total_jsonl(out_total,
                               ts,
                               country,
                               total_result.intensity_source,
                               interval_kwh,
                               total_result.intensity_g_per_kwh,
                               total_result.co2_g,
                               tick);

            const int n = std::min<int>(top_n, static_cast<int>(deltas.size()));
            for (int k = 0; k < n; ++k) {
                const auto& d = deltas[static_cast<std::size_t>(k)];
                // Attribution proportionnelle de l'énergie machine selon
                // cpu_share
                const double proc_kwh = interval_kwh * d.cpu_share;

                const auto proc_result = estimator.estimate(
                  { .energy_kwh = proc_kwh,
                    .country_code = country,
                    .intensity_override_g_per_kw = intensity_override });

                append_proc_jsonl(out_proc,
                                  ts,
                                  tick,
                                  country,
                                  d.pid,
                                  d.comm,
                                  d.cpu_share,
                                  proc_kwh,
                                  proc_result.intensity_g_per_kwh,
                                  proc_result.co2_g,
                                  proc_result.intensity_source);
            }

            stats.last_ts = ts;
            stats.ticks_written += 1;
            stats.proc_rows_written += n;
            stats.total_kwh += interval_kwh;
            stats.total_co2_g += total_result.co2_g;
            stats.uptime_s += static_cast<double>(interval_s);
            stats.last_interval_kwh = interval_kwh;
            stats.last_interval_co2_g = total_result.co2_g;
            stats.last_g_per_s =
              total_result.co2_g / static_cast<double>(interval_s);
            stats.avg_g_per_s = (stats.uptime_s > 0.0)
                                  ? (stats.total_co2_g / stats.uptime_s)
                                  : 0.0;
            stats.last_cpu_busy_ratio = busy_ratio;
            stats.last_power_w = interval_est.power_w;
            stats.last_energy_source = interval_est.source;

            write_rollup_json(out_rollup,
                              stats,
                              interval_s,
                              top_n,
                              country,
                              continuous,
                              fallback_power_w);

            std::cout << "tick=" << tick << " interval_kwh=" << interval_kwh
                      << " top_written=" << n << " out_proc=" << out_proc
                      << " out_rollup=" << out_rollup << "\n";

            prev_snap_opt = curr_snap_opt;
            prev_rapl_uj = curr_rapl_uj;
        }

        std::cout << "daemon stopped ticks_written=" << stats.ticks_written
                  << " total_kwh=" << stats.total_kwh
                  << " total_co2_g=" << stats.total_co2_g << "\n";

        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
}