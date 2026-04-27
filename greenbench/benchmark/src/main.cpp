#include "greenbench/core/co2.hpp"
#include "greenbench/daemon/linux_proc_collector.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <sys/utsname.h>
#include <unistd.h>

namespace {

/**
 * @brief Options CLI du benchmark.
 */
struct benchmark_options
{
    std::string workload{ "mixed" };
    int duration_s{ 8 };
    int threads{ 0 };
    int sample_interval_ms{ 500 };
    std::string country{ "FR" };
    std::optional<double> intensity_override;
    double fallback_power_w{ 35.0 };
    double fallback_peak_power_w{ 120.0 };
    int prime_limit{ 25000 };
    int matrix_size{ 96 };
    int sort_size{ 120000 };
    std::string label{ "local-run" };
    std::string output_path{ "data/benchmarks/sources/benchmark-local.json" };
};

/**
 * @brief Point d'échantillonnage durant un benchmark.
 */
struct sample_point
{
    int index{ 0 };
    double elapsed_s{ 0.0 };
    double cpu_busy_ratio{ 0.0 };
    double interval_power_w{ 0.0 };
    double interval_energy_kwh{ 0.0 };
};

/**
 * @brief Informations matérielles de la machine benchmarkée.
 */
struct hardware_info
{
    std::string hostname;
    std::string kernel;
    std::string cpu_model;
    int logical_cores{ 0 };
    double memory_gib{ 0.0 };
};

/**
 * @brief Résultats agrégés d'un run.
 */
struct workload_stats
{
    std::string workload;
    int threads{ 0 };
    double duration_s{ 0.0 };
    int sample_count{ 0 };
    unsigned long long total_iterations{ 0 };
    double synthetic_score{ 0.0 };
    double energy_kwh{ 0.0 };
    double co2_g{ 0.0 };
    double intensity_g_per_kwh{ 0.0 };
    std::string intensity_source;
    double avg_cpu_busy_ratio{ 0.0 };
    double avg_power_w{ 0.0 };
    double efficiency_score{ 0.0 };
    double normalized_score{ 0.0 };
    std::vector<sample_point> samples;
};

/**
 * @brief Affiche l'aide du benchmark.
 */
void
print_usage()
{
    std::cout
      << "greenbench-benchmark [options]\n"
      << "  --workload prime|matrix|sort|mixed|all\n"
      << "  --duration-s <seconds>\n"
      << "  --threads <n>\n"
      << "  --sample-interval-ms <ms>\n"
      << "  --country <FR|DE|...>\n"
      << "  [--intensity <g_per_kwh>]\n"
      << "  [--fallback-power-w <w>] [--fallback-peak-power-w <w>]\n"
      << "  [--prime-limit <n>] [--matrix-size <n>] [--sort-size <n>]\n"
      << "  [--label <name>] [--output <path.json>]\n"
      << "Example:\n"
      << "  greenbench-benchmark --workload mixed --duration-s 12 --threads 8 "
         "--country FR --label devbox-a --output "
         "data/benchmarks/sources/devbox-a-mixed.json\n";
}

void
ensure_parent_dir(const std::string& out_path)
{
    const std::filesystem::path p(out_path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }
}

/**
 * @brief Échappe les caractères spéciaux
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
 * @brief Retourne l'horodatage courant UTC (au format ISO-8601 toujours :D).
 */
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
 * @brief Normalise un nom de workload vers une valeur supportée.
 */
std::string
workload_id(const std::string& workload)
{
    if (workload == "prime") {
        return "prime";
    }
    if (workload == "matrix") {
        return "matrix";
    }
    if (workload == "sort") {
        return "sort";
    }
    if (workload == "mixed") {
        return "mixed";
    }
    return "mixed";
}

/**
 * @brief Division protégée qui retourne 0 si le dénominateur est nul/négatif.
 */
double
safe_div(double a, double b)
{
    if (b <= 0.0) {
        return 0.0;
    }
    return a / b;
}

/** @brief Détecte le hostname de la machine locale. */
std::string
detect_hostname();
/** @brief Détecte la version noyau de la machine locale. */
std::string
detect_kernel();

/**
 * @brief Ramène un score d'éfficacité brut dans une échelle [0, 100[.
 */
double
normalized_efficiency_score(const std::string& workload, double efficiency)
{
    static const std::map<std::string, double> baseline = {
        { "prime", 1'000'000.0 },
        { "matrix", 5'000'000.0 },
        { "sort", 1'000'000.0 },
        { "mixed", 500'000.0 },
    };

    const auto it = baseline.find(workload);
    const double ref = (it == baseline.end()) ? 1'000'000.0 : it->second;
    // Borne dans [0, 100), 50 autour de la référence.
    return 100.0 * safe_div(efficiency, efficiency + ref);
}

/**
 * @brief Estime la charge CPU globale via deltas de jiffies /proc.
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
    // 1 - ratio idle => ratio de temps effectivement occupé.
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
 * @brief Extrait le modèle CPU principal depuis /proc/cpuinfo.
 */
std::string
read_first_cpu_model()
{
    std::ifstream in("/proc/cpuinfo");
    if (!in) {
        return "unknown";
    }

    std::string line;
    while (std::getline(in, line)) {
        const std::string key = "model name";
        if (line.rfind(key, 0) == 0) {
            const auto pos = line.find(':');
            if (pos != std::string::npos && pos + 1 < line.size()) {
                std::string model = line.substr(pos + 1);
                while (!model.empty() &&
                       (model.front() == ' ' || model.front() == '\t')) {
                    model.erase(model.begin());
                }
                return model;
            }
        }
    }

    return "unknown";
}

/**
 * @brief Lit la RAM totale (KiB) depuis /proc/meminfo.
 */
unsigned long long
read_mem_total_kib()
{
    std::ifstream in("/proc/meminfo");
    if (!in) {
        return 0;
    }

    std::string key;
    unsigned long long value = 0;
    std::string unit;
    while (in >> key >> value >> unit) {
        if (key == "MemTotal:") {
            return value;
        }
    }

    return 0;
}

/**
 * @brief Construit un résumé matériel de la machine locale.
 */
hardware_info
collect_hardware()
{
    const unsigned long long mem_kib = read_mem_total_kib();
    hardware_info hw;
    hw.hostname = detect_hostname();
    hw.kernel = detect_kernel();
    hw.cpu_model = read_first_cpu_model();
    hw.logical_cores = static_cast<int>(std::thread::hardware_concurrency());
    hw.memory_gib = static_cast<double>(mem_kib) / (1024.0 * 1024.0);
    return hw;
}

/**
 * @brief Retourne le hostname système ou "unknown" en cas d'échec.
 */
std::string
detect_hostname()
{
    char host[256]{};
    if (gethostname(host, sizeof(host) - 1) == 0) {
        host[sizeof(host) - 1] = '\0';
        return std::string(host);
    }
    return "unknown";
}

/**
 * @brief Retourne le couple système + release noyau (uname).
 */
std::string
detect_kernel()
{
    struct utsname info{};
    if (uname(&info) == 0) {
        return std::string(info.sysname) + " " + info.release;
    }
    return "unknown";
}

/**
 * @brief Workload CPU: somme des nombres premiers jusqu'a une borne.
 */
unsigned long long
workload_prime(int limit)
{
    if (limit < 3) {
        return 0;
    }

    unsigned long long prime_sum = 0;
    for (int n = 2; n <= limit; ++n) {
        bool is_prime = true;
        const int max_d = static_cast<int>(std::sqrt(static_cast<double>(n)));
        for (int d = 2; d <= max_d; ++d) {
            if (n % d == 0) {
                is_prime = false;
                break;
            }
        }
        if (is_prime) {
            prime_sum += static_cast<unsigned long long>(n);
        }
    }

    return prime_sum;
}

/**
 * @brief Workload numérique: multiplication de matrices denses n x n.
 */
double
workload_matrix(int n)
{
    if (n < 8) {
        n = 8;
    }

    std::vector<double> a(static_cast<std::size_t>(n) *
                          static_cast<std::size_t>(n));
    std::vector<double> b(static_cast<std::size_t>(n) *
                          static_cast<std::size_t>(n));
    std::vector<double> c(
      static_cast<std::size_t>(n) * static_cast<std::size_t>(n), 0.0);

    for (int i = 0; i < n * n; ++i) {
        a[static_cast<std::size_t>(i)] =
          static_cast<double>((i % 17) + 1) * 0.1;
        b[static_cast<std::size_t>(i)] =
          static_cast<double>((i % 13) + 1) * 0.2;
    }

    for (int i = 0; i < n; ++i) {
        for (int k = 0; k < n; ++k) {
            const double aik =
              a[static_cast<std::size_t>(i) * static_cast<std::size_t>(n) +
                static_cast<std::size_t>(k)];
            for (int j = 0; j < n; ++j) {
                c[static_cast<std::size_t>(i) * static_cast<std::size_t>(n) +
                  static_cast<std::size_t>(j)] +=
                  aik *
                  b[static_cast<std::size_t>(k) * static_cast<std::size_t>(n) +
                    static_cast<std::size_t>(j)];
            }
        }
    }

    double checksum = 0.0;
    for (double v : c) {
        checksum += v;
    }
    return checksum;
}

/**
 * @brief Workload memoire/CPU: tri d'un grand tableau pseudo-aléatoire.
 */
unsigned long long
workload_sort(int n)
{
    if (n < 1000) {
        n = 1000;
    }

    std::vector<unsigned int> values(static_cast<std::size_t>(n));
    std::mt19937 rng(42);
    std::uniform_int_distribution<unsigned int> dist(1, 2'000'000'000U);

    for (int i = 0; i < n; ++i) {
        values[static_cast<std::size_t>(i)] = dist(rng);
    }

    std::sort(values.begin(), values.end());

    unsigned long long checksum = 0;
    const int stride = std::max(1, n / 1024);
    for (int i = 0; i < n; i += stride) {
        checksum += values[static_cast<std::size_t>(i)];
    }
    return checksum;
}

/**
 * @brief Boucle de travail d'un thread benchmark jusqu'au signal d'arrêt.
 */
void
run_worker_loop(const benchmark_options& opt,
                std::atomic<bool>* stop,
                workload_stats* out_stats,
                int worker_id)
{
    unsigned long long iterations = 0;
    double score = 0.0;

    const std::string mode = opt.workload;

    while (!stop->load(std::memory_order_relaxed)) {
        if (mode == "prime") {
            score +=
              static_cast<double>(workload_prime(opt.prime_limit + worker_id));
        } else if (mode == "matrix") {
            score += workload_matrix(opt.matrix_size);
        } else if (mode == "sort") {
            score += static_cast<double>(workload_sort(opt.sort_size));
        } else {
            const unsigned int idx =
              static_cast<unsigned int>(iterations % 3ULL);
            if (idx == 0U) {
                score += static_cast<double>(
                  workload_prime(opt.prime_limit + (worker_id % 3)));
            } else if (idx == 1U) {
                score += workload_matrix(opt.matrix_size);
            } else {
                score += static_cast<double>(workload_sort(opt.sort_size));
            }
        }

        iterations += 1ULL;
    }

    out_stats->total_iterations = iterations;
    out_stats->synthetic_score = score;
}

/**
 * @brief Résolveur du nombre de threads (option CLI ou concurrence matérielle).
 */
int
resolve_threads(int requested)
{
    if (requested > 0) {
        return requested;
    }

    const unsigned int hw = std::thread::hardware_concurrency();
    if (hw == 0U) {
        return 2;
    }
    return static_cast<int>(hw);
}

/**
 * @brief Exécute un workload unique et calcule energie/CO2 associés.
 */
workload_stats
run_single_workload(const benchmark_options& opt,
                    const std::string& workload_name,
                    const greenbench::carbon_estimator& estimator,
                    const greenbench::daemon::linux_proc_collector& collector)
{
    benchmark_options local = opt;
    local.workload = workload_name;
    local.threads = resolve_threads(opt.threads);

    const auto start_wall = std::chrono::steady_clock::now();
    const auto end_deadline =
      start_wall + std::chrono::seconds(local.duration_s);

    std::atomic<bool> should_stop{ false };
    std::vector<std::thread> workers;
    std::vector<workload_stats> worker_stats(
      static_cast<std::size_t>(local.threads));

    workers.reserve(static_cast<std::size_t>(local.threads));
    for (int i = 0; i < local.threads; ++i) {
        workers.emplace_back(run_worker_loop,
                             std::cref(local),
                             &should_stop,
                             &worker_stats[static_cast<std::size_t>(i)],
                             i);
    }

    auto prev = collector.collect();
    if (!prev.has_value()) {
        throw std::runtime_error("Failed to read /proc stats before benchmark");
    }

    std::vector<sample_point> samples;
    double total_energy_kwh = 0.0;
    double busy_ratio_acc = 0.0;
    double power_acc = 0.0;
    int sample_idx = 0;

    while (std::chrono::steady_clock::now() < end_deadline) {
        std::this_thread::sleep_for(
          std::chrono::milliseconds(local.sample_interval_ms));
        const auto curr = collector.collect();
        if (!curr.has_value()) {
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        const double elapsed_s =
          std::chrono::duration<double>(now - start_wall).count();
        const double dt_s =
          static_cast<double>(local.sample_interval_ms) / 1000.0;

        const double busy = cpu_busy_ratio(prev.value(), curr.value());
        const double power_span =
          std::max(0.0, local.fallback_peak_power_w - local.fallback_power_w);
        const double power_w = local.fallback_power_w + power_span * busy;
        const double interval_kwh = (power_w * dt_s) / 3'600'000.0;

        total_energy_kwh += interval_kwh;
        busy_ratio_acc += busy;
        power_acc += power_w;
        sample_idx += 1;

        sample_point sp;
        sp.index = sample_idx;
        sp.elapsed_s = elapsed_s;
        sp.cpu_busy_ratio = busy;
        sp.interval_power_w = power_w;
        sp.interval_energy_kwh = interval_kwh;
        samples.push_back(sp);

        prev = curr;
    }

    should_stop.store(true);
    for (auto& t : workers) {
        if (t.joinable()) {
            t.join();
        }
    }

    const auto end_wall = std::chrono::steady_clock::now();
    const double actual_duration_s =
      std::chrono::duration<double>(end_wall - start_wall).count();

    unsigned long long total_iterations = 0;
    double synthetic_score = 0.0;
    for (const auto& s : worker_stats) {
        total_iterations += s.total_iterations;
        synthetic_score += s.synthetic_score;
    }

    const greenbench::carbon_input ci{ total_energy_kwh,
                                       local.country,
                                       local.intensity_override };
    const greenbench::carbon_result cr = estimator.estimate(ci);

    const double avg_busy =
      sample_idx > 0 ? (busy_ratio_acc / static_cast<double>(sample_idx)) : 0.0;
    const double avg_power =
      sample_idx > 0 ? (power_acc / static_cast<double>(sample_idx)) : 0.0;

    workload_stats out;
    out.workload = workload_name;
    out.threads = local.threads;
    out.duration_s = actual_duration_s;
    out.sample_count = sample_idx;
    out.total_iterations = total_iterations;
    out.synthetic_score = synthetic_score;
    out.energy_kwh = total_energy_kwh;
    out.co2_g = cr.co2_g;
    out.intensity_g_per_kwh = cr.intensity_g_per_kwh;
    out.intensity_source = cr.intensity_source;
    out.avg_cpu_busy_ratio = avg_busy;
    out.avg_power_w = avg_power;
    const double it_per_s =
      safe_div(static_cast<double>(total_iterations), actual_duration_s);
    out.efficiency_score = safe_div(it_per_s, std::max(cr.co2_g, 1e-9));
    out.normalized_score =
      normalized_efficiency_score(workload_name, out.efficiency_score);
    out.samples = std::move(samples);
    return out;
}

/**
 * @brief Écrit la trace temporelle des échantillons dans un tableau JSON.
 */
void
write_samples_array(std::ostream& out, const std::vector<sample_point>& samples)
{
    out << "[\n";
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const sample_point& sp = samples[i];
        out << "      {"
            << "\"index\":" << sp.index << ","
            << "\"elapsed_s\":" << std::fixed << std::setprecision(4)
            << sp.elapsed_s << ","
            << "\"cpu_busy_ratio\":" << std::setprecision(6)
            << sp.cpu_busy_ratio << ","
            << "\"interval_power_w\":" << sp.interval_power_w << ","
            << "\"interval_energy_kwh\":" << std::setprecision(8)
            << sp.interval_energy_kwh << "}";
        if (i + 1 < samples.size()) {
            out << ",";
        }
        out << "\n";
    }
    out << "    ]";
}

/**
 * @brief Écrit l'en-tête commun des rapports JSON.
 */
void
write_common_header(std::ostream& out,
                    const benchmark_options& opt,
                    const hardware_info& hw,
                    const std::string& kind)
{
    out << "{\n";
    out << "  \"schema_version\": \"1.1\",\n";
    out << "  \"kind\": \"" << kind << "\",\n";
    out << "  \"created_at\": \"" << now_iso8601_utc() << "\",\n";
    out << "  \"label\": \"" << json_escape(opt.label) << "\",\n";

    out << "  \"config\": {\n";
    out << "    \"workload\": \"" << json_escape(opt.workload) << "\",\n";
    out << "    \"threads\": " << resolve_threads(opt.threads) << ",\n";
    out << "    \"duration_s\": " << opt.duration_s << ",\n";
    out << "    \"sample_interval_ms\": " << opt.sample_interval_ms << ",\n";
    out << "    \"country\": \"" << json_escape(opt.country) << "\",\n";
    if (opt.intensity_override.has_value()) {
        out << "    \"intensity_override_g_per_kwh\": "
            << opt.intensity_override.value() << ",\n";
    } else {
        out << "    \"intensity_override_g_per_kwh\": null,\n";
    }
    out << "    \"fallback_power_w\": " << opt.fallback_power_w << ",\n";
    out << "    \"fallback_peak_power_w\": " << opt.fallback_peak_power_w
        << ",\n";
    out << "    \"prime_limit\": " << opt.prime_limit << ",\n";
    out << "    \"matrix_size\": " << opt.matrix_size << ",\n";
    out << "    \"sort_size\": " << opt.sort_size << "\n";
    out << "  },\n";

    out << "  \"hardware\": {\n";
    out << "    \"hostname\": \"" << json_escape(hw.hostname) << "\",\n";
    out << "    \"kernel\": \"" << json_escape(hw.kernel) << "\",\n";
    out << "    \"cpu_model\": \"" << json_escape(hw.cpu_model) << "\",\n";
    out << "    \"logical_cores\": " << hw.logical_cores << ",\n";
    out << "    \"memory_gib\": " << std::fixed << std::setprecision(2)
        << hw.memory_gib << "\n";
    out << "  },\n";
}

/**
 * @brief Écrit un rapport JSON pour un workload unique.
 */
void
write_single_report(const benchmark_options& opt,
                    const hardware_info& hw,
                    const workload_stats& run)
{
    ensure_parent_dir(opt.output_path);
    std::ofstream out(opt.output_path, std::ios::trunc);
    if (!out) {
        throw std::runtime_error("Cannot open output file: " + opt.output_path);
    }

    write_common_header(out, opt, hw, "benchmark_result");

    out << "  \"result\": {\n";
    out << "    \"duration_s\": " << std::fixed << std::setprecision(4)
        << run.duration_s << ",\n";
    out << "    \"samples\": " << run.sample_count << ",\n";
    out << "    \"total_iterations\": " << run.total_iterations << ",\n";
    out << "    \"synthetic_score\": " << std::fixed << std::setprecision(4)
        << run.synthetic_score << ",\n";
    out << "    \"energy_kwh\": " << std::setprecision(8) << run.energy_kwh
        << ",\n";
    out << "    \"co2_g\": " << std::setprecision(6) << run.co2_g << ",\n";
    out << "    \"intensity_g_per_kwh\": " << run.intensity_g_per_kwh << ",\n";
    out << "    \"intensity_source\": \"" << json_escape(run.intensity_source)
        << "\",\n";
    out << "    \"avg_cpu_busy_ratio\": " << run.avg_cpu_busy_ratio << ",\n";
    out << "    \"avg_power_w\": " << run.avg_power_w << ",\n";
    out << "    \"efficiency_score\": " << run.efficiency_score << ",\n";
    out << "    \"normalized_score\": " << run.normalized_score << "\n";
    out << "  },\n";

    out << "  \"samples\": ";
    write_samples_array(out, run.samples);
    out << "\n";
    out << "}\n";
}

/**
 * @brief Écrit un rapport JSON agrégé sur plusieurs workloads.
 */
void
write_machine_report(const benchmark_options& opt,
                     const hardware_info& hw,
                     const std::vector<workload_stats>& runs)
{
    ensure_parent_dir(opt.output_path);
    std::ofstream out(opt.output_path, std::ios::trunc);
    if (!out) {
        throw std::runtime_error("Cannot open output file: " + opt.output_path);
    }

    double total_kwh = 0.0;
    double total_co2 = 0.0;
    double mean_norm = 0.0;
    double geo_eff = 1.0;
    int geo_n = 0;

    for (const auto& r : runs) {
        total_kwh += r.energy_kwh;
        total_co2 += r.co2_g;
        mean_norm += r.normalized_score;
        if (r.efficiency_score > 0.0) {
            geo_eff *= r.efficiency_score;
            geo_n += 1;
        }
    }

    if (!runs.empty()) {
        mean_norm /= static_cast<double>(runs.size());
    }

    const double aggregate_efficiency =
      geo_n > 0 ? std::pow(geo_eff, 1.0 / static_cast<double>(geo_n)) : 0.0;

    write_common_header(out, opt, hw, "benchmark_machine_report");

    out << "  \"result\": {\n";
    out << "    \"workloads_count\": " << runs.size() << ",\n";
    out << "    \"energy_kwh\": " << std::setprecision(8) << total_kwh << ",\n";
    out << "    \"co2_g\": " << std::setprecision(6) << total_co2 << ",\n";
    out << "    \"efficiency_score\": " << aggregate_efficiency << ",\n";
    out << "    \"normalized_score\": " << mean_norm << "\n";
    out << "  },\n";

    out << "  \"workloads\": [\n";
    for (std::size_t i = 0; i < runs.size(); ++i) {
        const auto& r = runs[i];
        out << "    {\n";
        out << "      \"workload\": \"" << json_escape(r.workload) << "\",\n";
        out << "      \"threads\": " << r.threads << ",\n";
        out << "      \"duration_s\": " << std::fixed << std::setprecision(4)
            << r.duration_s << ",\n";
        out << "      \"samples\": " << r.sample_count << ",\n";
        out << "      \"total_iterations\": " << r.total_iterations << ",\n";
        out << "      \"synthetic_score\": " << std::fixed
            << std::setprecision(4) << r.synthetic_score << ",\n";
        out << "      \"energy_kwh\": " << std::setprecision(8) << r.energy_kwh
            << ",\n";
        out << "      \"co2_g\": " << std::setprecision(6) << r.co2_g << ",\n";
        out << "      \"avg_cpu_busy_ratio\": " << r.avg_cpu_busy_ratio
            << ",\n";
        out << "      \"avg_power_w\": " << r.avg_power_w << ",\n";
        out << "      \"efficiency_score\": " << r.efficiency_score << ",\n";
        out << "      \"normalized_score\": " << r.normalized_score << ",\n";
        out << "      \"samples_trace\": ";
        write_samples_array(out, r.samples);
        out << "\n    }";
        if (i + 1 < runs.size()) {
            out << ",";
        }
        out << "\n";
    }
    out << "  ]\n";
    out << "}\n";
}

/**
 * @brief Parse les arguments CLI et valide les bornes numériques.
 */
benchmark_options
parse_args(int argc, char** argv)
{
    benchmark_options opt;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];

        if (arg == "--workload" && i + 1 < argc) {
            opt.workload = argv[++i];
        } else if (arg == "--duration-s" && i + 1 < argc) {
            opt.duration_s = std::atoi(argv[++i]);
        } else if (arg == "--threads" && i + 1 < argc) {
            opt.threads = std::atoi(argv[++i]);
        } else if (arg == "--sample-interval-ms" && i + 1 < argc) {
            opt.sample_interval_ms = std::atoi(argv[++i]);
        } else if (arg == "--country" && i + 1 < argc) {
            opt.country = argv[++i];
        } else if (arg == "--intensity" && i + 1 < argc) {
            opt.intensity_override = std::atof(argv[++i]);
        } else if (arg == "--fallback-power-w" && i + 1 < argc) {
            opt.fallback_power_w = std::atof(argv[++i]);
        } else if (arg == "--fallback-peak-power-w" && i + 1 < argc) {
            opt.fallback_peak_power_w = std::atof(argv[++i]);
        } else if (arg == "--prime-limit" && i + 1 < argc) {
            opt.prime_limit = std::atoi(argv[++i]);
        } else if (arg == "--matrix-size" && i + 1 < argc) {
            opt.matrix_size = std::atoi(argv[++i]);
        } else if (arg == "--sort-size" && i + 1 < argc) {
            opt.sort_size = std::atoi(argv[++i]);
        } else if (arg == "--label" && i + 1 < argc) {
            opt.label = argv[++i];
        } else if (arg == "--output" && i + 1 < argc) {
            opt.output_path = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            print_usage();
            std::exit(0);
        } else {
            throw std::runtime_error("Unknown or incomplete argument: " + arg);
        }
    }

    if (opt.workload != "prime" && opt.workload != "matrix" &&
        opt.workload != "sort" && opt.workload != "mixed" &&
        opt.workload != "all") {
        throw std::runtime_error(
          "--workload must be prime|matrix|sort|mixed|all");
    }

    if (opt.duration_s <= 0 || opt.sample_interval_ms < 100 ||
        opt.fallback_power_w <= 0.0 ||
        opt.fallback_peak_power_w < opt.fallback_power_w) {
        throw std::runtime_error(
          "Invalid numeric args: duration>0, sample-interval-ms>=100, "
          "fallback-power-w>0, fallback-peak-power-w>=fallback-power-w");
    }

    return opt;
}

} // namespace

/**
 * @brief Point d'entrée de greenbench-benchmark.
 */
int
main(int argc, char** argv)
{
    try {
        benchmark_options opt = parse_args(argc, argv);
        opt.threads = resolve_threads(opt.threads);

        greenbench::carbon_estimator estimator;
        greenbench::daemon::linux_proc_collector collector;
        const hardware_info hw = collect_hardware();

        if (opt.workload == "all") {
            std::vector<workload_stats> runs;
            for (const std::string& mode : { std::string("prime"),
                                             std::string("matrix"),
                                             std::string("sort"),
                                             std::string("mixed") }) {
                runs.push_back(
                  run_single_workload(opt, mode, estimator, collector));
            }

            write_machine_report(opt, hw, runs);

            double total_kwh = 0.0;
            double total_co2 = 0.0;
            double mean_norm = 0.0;
            for (const auto& r : runs) {
                total_kwh += r.energy_kwh;
                total_co2 += r.co2_g;
                mean_norm += r.normalized_score;
            }
            if (!runs.empty()) {
                mean_norm /= static_cast<double>(runs.size());
            }

            std::cout << "{"
                      << "\"status\":\"ok\","
                      << "\"kind\":\"benchmark_machine_report\","
                      << "\"output\":\"" << json_escape(opt.output_path)
                      << "\","
                      << "\"workload\":\"all\","
                      << "\"workloads_count\":4,"
                      << "\"energy_kwh\":" << std::setprecision(8) << total_kwh
                      << ","
                      << "\"co2_g\":" << std::setprecision(6) << total_co2
                      << ","
                      << "\"normalized_score\":" << std::setprecision(6)
                      << mean_norm << "}" << std::endl;
        } else {
            const std::string mode = workload_id(opt.workload);
            const workload_stats run =
              run_single_workload(opt, mode, estimator, collector);
            write_single_report(opt, hw, run);

            std::cout << "{"
                      << "\"status\":\"ok\","
                      << "\"kind\":\"benchmark_result\","
                      << "\"output\":\"" << json_escape(opt.output_path)
                      << "\","
                      << "\"workload\":\"" << json_escape(mode) << "\","
                      << "\"duration_s\":" << std::fixed << std::setprecision(4)
                      << run.duration_s << ","
                      << "\"energy_kwh\":" << std::setprecision(8)
                      << run.energy_kwh << ","
                      << "\"co2_g\":" << std::setprecision(6) << run.co2_g
                      << ","
                      << "\"normalized_score\":" << std::setprecision(6)
                      << run.normalized_score << "}" << std::endl;
        }

        return 0;
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << "\n";
        print_usage();
        return 1;
    }
}
