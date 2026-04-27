#include "greenbench/core/co2.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
namespace {

/*
TODO: séparer les helpers du main parce que le main est en obésité morbide
*/

/**
 * @brief Ligne d'échantillon total (niveau machine) extraite d'un JSONL.
 */
struct sample_row
{
    std::string ts;
    double sample_kwh{ 0.0 };
    double co2_g{ 0.0 };
    double intensity_g_per_kwh{ 0.0 };
    std::string source;
    long long epoch_s{ 0 };
};

/**
 * @brief Ligne d'échantillon par processus extraite d'un JSONL.
 */
struct proc_sample_row
{
    std::string ts;
    int pid{ 0 };
    std::string process;
    double cpu_share{ 0.0 };
    double sample_kwh{ 0.0 };
    double co2_g{ 0.0 };
    double intensity_g_per_kwh{ 0.0 };
    std::string source;
    long long epoch_s{ 0 };
};

/**
 * @brief Statistiques de parsing pour diagnostiquer un JSONL.
 */
struct parse_report
{
    std::size_t lines_total{ 0 };
    std::size_t lines_empty{ 0 };
    std::size_t lines_missing_fields{ 0 };
    std::size_t lines_bad_timestamp{ 0 };
    std::size_t lines_valid{ 0 };
    std::vector<std::string> invalid_examples;
};

/**
 * @brief Agrégat de consommation/émissions pour un groupe de processus.
 */
struct proc_agg
{
    std::string key;
    std::string process_name;
    std::string category;
    int pid{ 0 };
    std::size_t samples{ 0 };
    double total_kwh{ 0.0 };
    double total_co2_g{ 0.0 };
    double total_cpu_share{ 0.0 };
    double max_cpu_share{ 0.0 };
};

/**
 * @brief Ajoute un exemple de ligne invalide
 */
void
add_invalid_example(parse_report* report,
                    std::size_t line_no,
                    const std::string& reason,
                    const std::string& line)
{
    if (report == nullptr || report->invalid_examples.size() >= 3) {
        return;
    }

    std::string preview = line;
    if (preview.size() > 120) {
        preview = preview.substr(0, 120) + "...";
    }

    std::ostringstream oss;
    oss << "line=" << line_no << " reason=" << reason << " raw=" << preview;
    report->invalid_examples.push_back(oss.str());
}

/**
 * @brief Affiche l'aide des modes et options de greenbench-cli.
 */
void
print_usage()
{
    std::cout
      << "Mode 1 (estimate):\n"
      << "  greenbench-cli --kwh <value> --country <FR|DE|...> "
         "[--intensity <g_per_kwh>]\n"
      << "  Example: greenbench-cli --kwh 0.35 --country FR\n\n"
      << "Mode 2 (stats total from daemon JSONL):\n"
      << "  greenbench-cli --stats --input <path.jsonl> [--window-s "
         "<seconds>] [--sort energy|co2] [--format table|csv|json] "
         "[--top-total <n>] [--verbose-parse] [--show-parse]\n"
      << "  Example: greenbench-cli --stats --input data/samples.jsonl "
         "--window-s 3600 --sort co2 --verbose-parse\n\n"
      << "Mode 3 (stats per process):\n"
      << "  greenbench-cli --stats-proc --input-proc <path.jsonl> [--window-s "
         "<seconds>] [--group-by process|pid] [--sort energy|co2|cpu] [--top "
         "<n>] [--format table|csv|json] [--units raw|human] [--min-cpu-share "
         "<0..1>] [--min-kwh <value>] [--verbose-parse] [--show-parse]\n"
      << "  Example: greenbench-cli --stats-proc --input-proc "
         "data/process_samples.jsonl --window-s 3600 --group-by "
         "process --sort co2 --top 10\n";
}

/**
 * @brief Extrait une valeur chaine JSON.
 */
std::optional<std::string>
extract_json_string(const std::string& line, const std::string& key)
{
    const std::string pattern = "\"" + key + "\":\"";
    const auto begin = line.find(pattern);
    if (begin == std::string::npos) {
        return std::nullopt;
    }
    const auto start = begin + pattern.size();
    const auto end = line.find('"', start);
    if (end == std::string::npos) {
        return std::nullopt;
    }
    return line.substr(start, end - start);
}

/**
 * @brief Extrait un nombre JSON.
 */
std::optional<double>
extract_json_number(const std::string& line, const std::string& key)
{
    const std::string pattern = "\"" + key + "\":";
    const auto begin = line.find(pattern);
    if (begin == std::string::npos) {
        return std::nullopt;
    }

    const auto start = begin + pattern.size();
    auto end = start;
    while (end < line.size()) {
        const char c = line[end];
        const bool allowed = (c >= '0' && c <= '9') || c == '.' || c == '-' ||
                             c == '+' || c == 'e' || c == 'E';
        if (!allowed) {
            break;
        }
        ++end;
    }

    if (end == start) {
        return std::nullopt;
    }

    try {
        return std::stod(line.substr(start, end - start));
    } catch (...) {
        return std::nullopt;
    }
}

/**
 * @brief Convertit un timestamp (ISO-8601 UTC pour être super méga précis de la
 * mort) en secondes epoch.
 * @return Epoch en secondes, ou 0 si format invalide.
 */
long long
parse_iso8601_utc_epoch_s(const std::string& s)
{
    if (s.size() != 20 || s[4] != '-' || s[7] != '-' || s[10] != 'T' ||
        s[13] != ':' || s[16] != ':' || s[19] != 'Z') {
        return 0;
    }

    std::tm tm{};
    tm.tm_year = std::atoi(s.substr(0, 4).c_str()) - 1900;
    tm.tm_mon = std::atoi(s.substr(5, 2).c_str()) - 1;
    tm.tm_mday = std::atoi(s.substr(8, 2).c_str());
    tm.tm_hour = std::atoi(s.substr(11, 2).c_str());
    tm.tm_min = std::atoi(s.substr(14, 2).c_str());
    tm.tm_sec = std::atoi(s.substr(17, 2).c_str());
    tm.tm_isdst = 0;

    // timegm interprète explicitement la structure en UTC.
    return static_cast<long long>(timegm(&tm));
}

/**
 * @brief Charge les échantillons machine depuis un fichier JSONL.
 */
std::vector<sample_row>
load_samples_jsonl(const std::string& input_path, parse_report* report)
{
    std::ifstream in(input_path);
    if (!in) {
        throw std::runtime_error("cannot open input file: " + input_path);
    }

    std::vector<sample_row> rows;
    std::string line;
    std::size_t line_no = 0;
    while (std::getline(in, line)) {
        line_no += 1;

        if (report != nullptr) {
            report->lines_total += 1;
        }

        if (line.empty()) {
            if (report != nullptr) {
                report->lines_empty += 1;
            }
            continue;
        }

        const auto ts = extract_json_string(line, "ts");
        const auto sample_kwh = extract_json_number(line, "sample_kwh");
        const auto co2_g = extract_json_number(line, "co2_g");
        const auto intensity = extract_json_number(line, "intensity_g_per_kwh");
        const auto source = extract_json_string(line, "source");

        if (!ts.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(report, line_no, "missing ts", line);
            }
            continue;
        }

        if (!sample_kwh.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(
                  report, line_no, "missing sample_kwh", line);
            }
            continue;
        }

        if (!co2_g.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(report, line_no, "missing co2_g", line);
            }
            continue;
        }

        if (!intensity.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(
                  report, line_no, "missing intensity_g_per_kwh", line);
            }
            continue;
        }

        if (!source.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(report, line_no, "missing source", line);
            }
            continue;
        }

        sample_row row;
        row.ts = ts.value();
        row.sample_kwh = sample_kwh.value();
        row.co2_g = co2_g.value();
        row.intensity_g_per_kwh = intensity.value();
        row.source = source.value();
        row.epoch_s = parse_iso8601_utc_epoch_s(row.ts);

        if (row.epoch_s == 0 && report != nullptr) {
            report->lines_bad_timestamp += 1;
            add_invalid_example(report, line_no, "bad timestamp format", line);
        }

        rows.push_back(row);
        if (report != nullptr) {
            report->lines_valid += 1;
        }
    }

    return rows;
}

/**
 * @brief Charge les échantillons par processus depuis un fichier JSONL.
 */
std::vector<proc_sample_row>
load_proc_samples_jsonl(const std::string& input_path, parse_report* report)
{
    std::ifstream in(input_path);
    if (!in) {
        throw std::runtime_error("cannot open input file: " + input_path);
    }

    std::vector<proc_sample_row> rows;
    std::string line;
    std::size_t line_no = 0;

    while (std::getline(in, line)) {
        line_no += 1;

        if (report != nullptr) {
            report->lines_total += 1;
        }

        if (line.empty()) {
            if (report != nullptr) {
                report->lines_empty += 1;
            }
            continue;
        }

        const auto ts = extract_json_string(line, "ts");
        const auto pid_num = extract_json_number(line, "pid");
        const auto process = extract_json_string(line, "process");
        const auto cpu_share = extract_json_number(line, "cpu_share");
        const auto sample_kwh = extract_json_number(line, "sample_kwh");
        const auto co2_g = extract_json_number(line, "co2_g");
        const auto intensity = extract_json_number(line, "intensity_g_per_kwh");
        const auto source = extract_json_string(line, "source");

        if (!ts.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(report, line_no, "missing ts", line);
            }
            continue;
        }
        if (!pid_num.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(report, line_no, "missing pid", line);
            }
            continue;
        }
        if (!process.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(report, line_no, "missing process", line);
            }
            continue;
        }
        if (!cpu_share.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(report, line_no, "missing cpu_share", line);
            }
            continue;
        }
        if (!sample_kwh.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(
                  report, line_no, "missing sample_kwh", line);
            }
            continue;
        }
        if (!co2_g.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(report, line_no, "missing co2_g", line);
            }
            continue;
        }
        if (!intensity.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(
                  report, line_no, "missing intensity_g_per_kwh", line);
            }
            continue;
        }
        if (!source.has_value()) {
            if (report != nullptr) {
                report->lines_missing_fields += 1;
                add_invalid_example(report, line_no, "missing source", line);
            }
            continue;
        }

        proc_sample_row row;
        row.ts = ts.value();
        row.pid = static_cast<int>(pid_num.value());
        row.process = process.value();
        row.cpu_share = cpu_share.value();
        row.sample_kwh = sample_kwh.value();
        row.co2_g = co2_g.value();
        row.intensity_g_per_kwh = intensity.value();
        row.source = source.value();
        row.epoch_s = parse_iso8601_utc_epoch_s(row.ts);

        if (row.epoch_s == 0 && report != nullptr) {
            report->lines_bad_timestamp += 1;
            add_invalid_example(report, line_no, "bad timestamp format", line);
        }

        rows.push_back(row);
        if (report != nullptr) {
            report->lines_valid += 1;
        }
    }

    return rows;
}

/**
 * @brief Affiche un résumé de parsing et, optionnellement, des exemples.
 */
void
print_parse_report(const parse_report& report, bool verbose_parse)
{
    std::cout << "parse_total_lines=" << report.lines_total << "\n";
    std::cout << "parse_valid_lines=" << report.lines_valid << "\n";
    std::cout << "parse_empty_lines=" << report.lines_empty << "\n";
    std::cout << "parse_missing_fields=" << report.lines_missing_fields << "\n";
    std::cout << "parse_bad_timestamp=" << report.lines_bad_timestamp << "\n";

    if (verbose_parse && !report.invalid_examples.empty()) {
        std::cout << "parse_invalid_examples=" << report.invalid_examples.size()
                  << "\n";
        for (const auto& ex : report.invalid_examples) {
            std::cout << "  " << ex << "\n";
        }
    }
}

/**
 * @brief Formate un flottant avec précision fixe.
 */
std::string
fmt_fixed(double v, int precision)
{
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(precision) << v;
    return oss.str();
}

/**
 * @brief Formate une énergie en mode brut (kWh) ou humain (mWh).
 */
std::string
fmt_energy(double kwh, const std::string& units_mode)
{
    if (units_mode == "human") {
        const double mwh = kwh * 1000.0;
        return fmt_fixed(mwh, 3) + " mWh";
    }
    return fmt_fixed(kwh, 9) + " kWh";
}

/**
 * @brief Formate une masse CO2 en mode brut (g) ou humain (mg).
 */
std::string
fmt_co2(double co2_g, const std::string& units_mode)
{
    if (units_mode == "human") {
        const double mg = co2_g * 1000.0;
        return fmt_fixed(mg, 3) + " mg";
    }
    return fmt_fixed(co2_g, 9) + " g";
}

/**
 * @brief Formate une part CPU [0..1] en pourcentage.
 */
std::string
fmt_cpu_share(double share)
{
    const double pct = share * 100;
    return fmt_fixed(pct, 2) + "%";
}

/**
 * @brief Échappe les caractères spéciaux.
 */
std::string
json_escape(const std::string& s)
{
    std::ostringstream oss;
    for (const char c : s) {
        switch (c) {
            case '\"':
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
 * @brief Timestamp UTC (ISO-8601 très précisément..........).
 */
std::string
now_iso8601_utc_cli()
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
 * @brief met en MINUSCULES ^^^^^^
 */
std::string
to_lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

/* ça dépend de votre sytème :peepoSad: :'( */
/**
 * @brief Classifie grossièrement un nom de processus.
 */
std::string
infer_process_category(const std::string& process_name)
{
    const std::string p = to_lower(process_name);

    if (p.find("code") != std::string::npos ||
        p.find("cpptools") != std::string::npos) {
        return "dev";
    }
    if (p.find("firefox") != std::string::npos ||
        p.find("chrome") != std::string::npos ||
        p.find("webextensions") != std::string::npos) {
        return "browser";
    }
    if (p.find("discord") != std::string::npos ||
        p.find("slack") != std::string::npos) {
        return "communication";
    }
    if (p.find("hyprland") != std::string::npos ||
        p.find("gnome") != std::string::npos ||
        p.find("kwin") != std::string::npos) {
        return "desktop";
    }
    if (p.find("kworker") != std::string::npos ||
        p.find("irq/") != std::string::npos) {
        return "system";
    }

    return "other";
}

/**
 * @brief Découpe une liste CSV et retourne des tokens en lower case
 */
std::vector<std::string>
split_csv_lower(const std::string& csv)
{
    std::vector<std::string> out;
    std::string cur;

    for (char c : csv) {
        if (c == ',') {
            if (!cur.empty()) {
                out.push_back(to_lower(cur));
                cur.clear();
            }
        } else if (c != ' ' && c != '\t') {
            cur.push_back(c);
        }
    }

    if (!cur.empty()) {
        out.push_back(to_lower(cur));
    }

    return out;
}

/**
 * @brief Teste l'appartenance d'une chaine dans une liste (insensible casse).
 */
bool
contains_str(const std::vector<std::string>& values, const std::string& needle)
{
    const std::string n = to_lower(needle);
    for (const auto& v : values) {
        if (v == n) {
            return true;
        }
    }
    return false;
}

/**
 * @brief Exécute le mode stats global sur les échantillons machine.
 */
void
run_stats_mode(const std::string& input_path,
               long long window_s,
               const std::string& sort_key,
               bool verbose_parse,
               bool show_parse,
               const std::string& output_format,
               int top_total)
{
    parse_report report;
    auto rows = load_samples_jsonl(input_path, &report);

    if (show_parse) {
        print_parse_report(report, verbose_parse);
    }

    if (rows.empty()) {
        std::cout << "No valid samples found in " << input_path << "\n";
        return;
    }

    long long max_epoch = 0;
    for (const auto& r : rows) {
        if (r.epoch_s > max_epoch) {
            max_epoch = r.epoch_s;
        }
    }

    if (window_s > 0 && max_epoch > 0) {
        const long long min_epoch = max_epoch - window_s;
        // Garde uniquement la fenetre recente [max-window, max].
        rows.erase(std::remove_if(rows.begin(),
                                  rows.end(),
                                  [min_epoch](const sample_row& r) {
                                      return r.epoch_s > 0 &&
                                             r.epoch_s < min_epoch;
                                  }),
                   rows.end());
    }

    if (rows.empty()) {
        std::cout << "No samples after applying time window.\n";
        return;
    }

    if (sort_key == "co2") {
        std::sort(rows.begin(),
                  rows.end(),
                  [](const sample_row& a, const sample_row& b) {
                      return a.co2_g > b.co2_g;
                  });
    } else {
        std::sort(rows.begin(),
                  rows.end(),
                  [](const sample_row& a, const sample_row& b) {
                      return a.sample_kwh > b.sample_kwh;
                  });
    }

    double total_kwh = 0.0;
    double total_co2_g = 0.0;
    double total_intensity = 0.0;

    for (const auto& r : rows) {
        total_kwh += r.sample_kwh;
        total_co2_g += r.co2_g;
        total_intensity += r.intensity_g_per_kwh;
    }

    const double avg_intensity =
      total_intensity / static_cast<double>(rows.size());

    if (output_format == "table") {
        std::cout << "stats_count=" << rows.size() << "\n";
        std::cout << "stats_total_kwh=" << total_kwh << "\n";
        std::cout << "stats_total_co2_g=" << total_co2_g << "\n";
        std::cout << "stats_avg_intensity_g_per_kwh=" << avg_intensity << "\n";
        std::cout << "stats_sorted_by="
                  << (sort_key == "co2" ? "co2" : "energy") << "\n\n";
    }

    const std::size_t top_n =
      std::min<std::size_t>(static_cast<std::size_t>(top_total), rows.size());

    if (output_format == "csv") {
        std::cout << "rank,ts,sample_kwh,co2_g,intensity_g_per_kwh,source\n";
        for (std::size_t i = 0; i < top_n; ++i) {
            const auto& r = rows[i];
            std::cout << (i + 1) << "," << r.ts << "," << r.sample_kwh << ","
                      << r.co2_g << "," << r.intensity_g_per_kwh << ","
                      << r.source << "\n";
        }
    } else if (output_format == "json") {
        const std::string generated_at = now_iso8601_utc_cli();

        std::cout << "{\n";
        std::cout << "  \"schema_version\": \"1.1\",\n";
        std::cout << "  \"generated_at\": \"" << generated_at << "\",\n";
        std::cout << "  \"kind\": \"total_stats\",\n";
        std::cout << "  \"metadata\": {\n";
        std::cout << "    \"window_s\": " << window_s << ",\n";
        std::cout << "    \"sort_by\": \"" << json_escape(sort_key) << "\",\n";
        std::cout << "    \"group_by\": \"none\",\n";
        std::cout << "    \"top\": " << top_total << "\n";
        std::cout << "  },\n";
        std::cout << "  \"summary\": {\n";
        std::cout << "    \"items\": " << top_n << ",\n";
        std::cout << "    \"total_kwh\": " << total_kwh << ",\n";
        std::cout << "    \"total_co2_g\": " << total_co2_g << ",\n";
        std::cout << "    \"avg_intensity_g_per_kwh\": " << avg_intensity
                  << "\n";
        std::cout << "  },\n";
        std::cout << "  \"rows\": [\n";
        for (std::size_t i = 0; i < top_n; ++i) {
            const auto& r = rows[i];
            std::cout << "    {\"rank\":" << (i + 1) << ",\"ts\":\""
                      << json_escape(r.ts) << "\""
                      << ",\"sample_kwh\":" << r.sample_kwh
                      << ",\"co2_g\":" << r.co2_g
                      << ",\"intensity_g_per_kwh\":" << r.intensity_g_per_kwh
                      << ",\"source\":\"" << json_escape(r.source) << "\""
                      << "}";
            if (i + 1 < top_n) {
                std::cout << ",";
            }
            std::cout << "\n";
        }
        std::cout << "  ]\n";
        std::cout << "}\n";
    } else {
        std::cout << "top_samples=" << top_n << "\n";
        for (std::size_t i = 0; i < top_n; ++i) {
            const auto& r = rows[i];
            std::cout << "#" << (i + 1) << " ts=" << r.ts
                      << " sample_kwh=" << r.sample_kwh << " co2_g=" << r.co2_g
                      << " intensity=" << r.intensity_g_per_kwh
                      << " source=" << r.source << "\n";
        }
    }
}

/**
 * @brief Exécute le mode stats par processus avec filtres et regroupements.
 */
void
run_proc_stats_mode(const std::string& input_path,
                    long long window_s,
                    const std::string& sort_key,
                    const std::string& group_by,
                    int top_n,
                    bool verbose_parse,
                    const std::string& output_format,
                    const std::string& units_mode,
                    bool show_parse,
                    double min_cpu_share,
                    double min_kwh,
                    const std::vector<std::string>& include_categories,
                    const std::vector<std::string>& exclude_categories,
                    bool exclude_system,
                    int min_samples)
{
    parse_report report;
    auto rows = load_proc_samples_jsonl(input_path, &report);

    if (show_parse) {
        print_parse_report(report, verbose_parse);
    }

    if (rows.empty()) {
        std::cout << "No valid process samples found in " << input_path << "\n";
        return;
    }

    long long max_epoch = 0;
    for (const auto& r : rows) {
        if (r.epoch_s > max_epoch) {
            max_epoch = r.epoch_s;
        }
    }

    if (window_s > 0 && max_epoch > 0) {
        const long long min_epoch = max_epoch - window_s;
        // Fenêtre glissante appliquée sur les lignes parsées valides.
        rows.erase(std::remove_if(rows.begin(),
                                  rows.end(),
                                  [min_epoch](const proc_sample_row& r) {
                                      return r.epoch_s > 0 &&
                                             r.epoch_s < min_epoch;
                                  }),
                   rows.end());
    }

    if (rows.empty()) {
        std::cout << "No process samples after applying time window.\n";
        return;
    }

    std::unordered_map<std::string, proc_agg> map;

    for (const auto& r : rows) {
        if (r.sample_kwh < min_kwh) {
            continue;
        }
        if (r.cpu_share < min_cpu_share) {
            continue;
        }

        const std::string key =
          (group_by == "pid") ? std::to_string(r.pid) : r.process;

        auto& agg = map[key];
        if (agg.key.empty()) {
            agg.key = key;
            agg.process_name = r.process;
            agg.category = infer_process_category(r.process);
            agg.pid = r.pid;
        }

        agg.samples += 1;
        agg.total_kwh += r.sample_kwh;
        agg.total_co2_g += r.co2_g;
        agg.total_cpu_share += r.cpu_share;

        if (r.cpu_share > agg.max_cpu_share) {
            agg.max_cpu_share = r.cpu_share;
        }
    }

    std::vector<proc_agg> aggs;
    aggs.reserve(map.size());
    for (const auto& [_, v] : map) {
        aggs.push_back(v);
    }

    aggs.erase(std::remove_if(
                 aggs.begin(),
                 aggs.end(),
                 [&](const proc_agg& a) {
                     const std::string category =
                       infer_process_category(a.process_name);

                     if (exclude_system && category == "system") {
                         return true;
                     }

                     if (!include_categories.empty() &&
                         !contains_str(include_categories, category)) {
                         return true;
                     }

                     if (!exclude_categories.empty() &&
                         contains_str(exclude_categories, category)) {
                         return true;
                     }

                     if (a.samples < static_cast<std::size_t>(min_samples)) {
                         return true;
                     }

                     return false;
                 }),
               aggs.end());

    if (aggs.empty()) {
        std::cout << "No process groups left after filters.\n";
        return;
    }

    if (sort_key == "co2") {
        std::sort(
          aggs.begin(), aggs.end(), [](const proc_agg& a, const proc_agg& b) {
              return a.total_co2_g > b.total_co2_g;
          });
    } else if (sort_key == "cpu") {
        std::sort(
          aggs.begin(), aggs.end(), [](const proc_agg& a, const proc_agg& b) {
              return a.total_cpu_share > b.total_cpu_share;
          });
    } else {
        std::sort(
          aggs.begin(), aggs.end(), [](const proc_agg& a, const proc_agg& b) {
              return a.total_kwh > b.total_kwh;
          });
    }

    double total_kwh = 0.0;
    double total_co2 = 0.0;
    for (const auto& a : aggs) {
        total_kwh += a.total_kwh;
        total_co2 += a.total_co2_g;
    }

    if (output_format == "table") {
        std::cout << "proc_stats_groups=" << aggs.size() << "\n";
        std::cout << "proc_stats_total_kwh=" << total_kwh << "\n";
        std::cout << "proc_stats_total_co2_g=" << total_co2 << "\n";
        std::cout << "proc_stats_group_by=" << group_by << "\n";
        std::cout << "proc_stats_sorted_by=" << sort_key << "\n\n";
    }

    const std::size_t n =
      std::min<std::size_t>(static_cast<std::size_t>(top_n), aggs.size());

    if (output_format == "csv") {
        std::cout << "rank,group_key,process,category,pid,samples,total_kwh,"
                     "total_co2_g,avg_cpu_share,max_cpu_share\n";
        for (std::size_t i = 0; i < n; ++i) {
            const auto& a = aggs[i];
            const double avg_cpu =
              (a.samples > 0)
                ? (a.total_cpu_share / static_cast<double>(a.samples))
                : 0.0;
            const std::string group_key =
              (group_by == "pid") ? std::to_string(a.pid) : a.process_name;

            std::cout << (i + 1) << "," << group_key << "," << a.process_name
                      << "," << a.category << "," << a.pid << "," << a.samples
                      << "," << a.total_kwh << "," << a.total_co2_g << ","
                      << avg_cpu << "," << a.max_cpu_share << "\n";
        }
    } else if (output_format == "json") {
        const std::string generated_at = now_iso8601_utc_cli();

        std::cout << "{\n";
        std::cout << "  \"schema_version\": \"1.1\",\n";
        std::cout << "  \"generated_at\": \"" << generated_at << "\",\n";
        std::cout << "  \"kind\": \"proc_stats\",\n";
        std::cout << "  \"metadata\": {\n";
        std::cout << "    \"window_s\": " << window_s << ",\n";
        std::cout << "    \"sort_by\": \"" << json_escape(sort_key) << "\",\n";
        std::cout << "    \"group_by\": \"" << json_escape(group_by) << "\",\n";
        std::cout << "    \"top\": " << top_n << ",\n";
        std::cout << "    \"min_cpu_share\": " << min_cpu_share << ",\n";
        std::cout << "    \"min_kwh\": " << min_kwh << ",\n";
        std::cout << "    \"exclude_system\": "
                  << (exclude_system ? "true" : "false") << ",\n";
        std::cout << "    \"min_samples\": " << min_samples << ",\n";
        std::cout << "    \"include_categories\": [";
        for (std::size_t i = 0; i < include_categories.size(); ++i) {
            std::cout << "\"" << json_escape(include_categories[i]) << "\"";
            if (i + 1 < include_categories.size()) {
                std::cout << ",";
            }
        }
        std::cout << "],\n";
        std::cout << "    \"exclude_categories\": [";
        for (std::size_t i = 0; i < exclude_categories.size(); ++i) {
            std::cout << "\"" << json_escape(exclude_categories[i]) << "\"";
            if (i + 1 < exclude_categories.size()) {
                std::cout << ",";
            }
        }
        std::cout << "]\n";
        std::cout << "  },\n";
        std::cout << "  \"summary\": {\n";
        std::cout << "    \"items\": " << n << ",\n";
        std::cout << "    \"total_kwh\": " << total_kwh << ",\n";
        std::cout << "    \"total_co2_g\": " << total_co2 << ",\n";
        std::cout << "    \"avg_intensity_g_per_kwh\": 0\n";
        std::cout << "  },\n";
        std::cout << "  \"rows\": [\n";

        for (std::size_t i = 0; i < n; ++i) {
            const auto& a = aggs[i];
            const double avg_cpu =
              (a.samples > 0)
                ? (a.total_cpu_share / static_cast<double>(a.samples))
                : 0.0;
            const std::string group_key =
              (group_by == "pid") ? std::to_string(a.pid) : a.process_name;

            std::cout << "    {\"rank\":" << (i + 1) << ",\"group_key\":\""
                      << json_escape(group_key) << "\""
                      << ",\"process\":\"" << json_escape(a.process_name)
                      << "\""
                      << ",\"category\":\"" << json_escape(a.category) << "\""
                      << ",\"pid\":" << a.pid << ",\"samples\":" << a.samples
                      << ",\"total_kwh\":" << a.total_kwh
                      << ",\"total_co2_g\":" << a.total_co2_g
                      << ",\"avg_cpu_share\":" << avg_cpu
                      << ",\"max_cpu_share\":" << a.max_cpu_share << "}";

            if (i + 1 < n) {
                std::cout << ",";
            }
            std::cout << "\n";
        }
        std::cout << "  ]\n";
        std::cout << "}\n";
    } else {
        std::cout << "top_process_groups=" << n << "\n";
        for (std::size_t i = 0; i < n; ++i) {
            const auto& a = aggs[i];
            const double avg_cpu =
              (a.samples > 0)
                ? (a.total_cpu_share / static_cast<double>(a.samples))
                : 0.0;

            const std::string category = infer_process_category(a.process_name);

            if (group_by == "pid") {
                std::cout << "#" << (i + 1) << " pid=" << a.pid
                          << " category=" << category
                          << " process=" << a.process_name
                          << " samples=" << a.samples << " total_energy="
                          << fmt_energy(a.total_kwh, units_mode)
                          << " total_co2=" << fmt_co2(a.total_co2_g, units_mode)
                          << " avg_cpu_share=" << fmt_cpu_share(avg_cpu)
                          << "\n";
            } else {
                std::cout << "#" << (i + 1) << " process=" << a.process_name
                          << " category=" << category
                          << " samples=" << a.samples << " total_energy="
                          << fmt_energy(a.total_kwh, units_mode)
                          << " total_co2=" << fmt_co2(a.total_co2_g, units_mode)
                          << " avg_cpu_share=" << fmt_cpu_share(avg_cpu)
                          << "\n";
            }
        }
    }
}

} // namespace

/**
 * @brief Point d'entrée de greenbench-cli.
 */
int
main(int argc, char** argv)
{
    bool stats_mode = false;
    bool stats_proc_mode = false;

    std::string input_path = "data/samples.jsonl";
    std::string input_proc_path = "data/process_samples.jsonl";

    long long window_s = 0;
    std::string sort_key = "energy";
    std::string group_by = "process";
    int top_n = 10;
    bool verbose_parse = false;

    double kwh = -1.0;
    std::string country = "FR";
    std::optional<double> intensity_override;

    std::string output_format = "table";
    std::string units_mode = "human";
    bool show_parse = false;

    int top_total = 10;
    double min_cpu_share = 0.0;
    double min_kwh = 0.0;
    std::string include_categories_csv;
    std::string exclude_categories_csv;
    bool exclude_system = false;
    int min_samples = 1;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];

        if (arg == "--stats") {
            stats_mode = true;
        } else if (arg == "--stats-proc") {
            stats_proc_mode = true;
        } else if (arg == "--input" && i + 1 < argc) {
            input_path = argv[++i];
        } else if (arg == "--input-proc" && i + 1 < argc) {
            input_proc_path = argv[++i];
        } else if (arg == "--window-s" && i + 1 < argc) {
            window_s = std::atoll(argv[++i]);
        } else if (arg == "--sort" && i + 1 < argc) {
            sort_key = argv[++i];
        } else if (arg == "--group-by" && i + 1 < argc) {
            group_by = argv[++i];
        } else if (arg == "--top" && i + 1 < argc) {
            top_n = std::atoi(argv[++i]);
        } else if (arg == "--verbose-parse") {
            verbose_parse = true;
        } else if (arg == "--kwh" && i + 1 < argc) {
            kwh = std::atof(argv[++i]);
        } else if (arg == "--country" && i + 1 < argc) {
            country = argv[++i];
        } else if (arg == "--intensity" && i + 1 < argc) {
            intensity_override = std::atof(argv[++i]);
        } else if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        } else if (arg == "--format" && i + 1 < argc) {
            output_format = argv[++i];
        } else if (arg == "--units" && i + 1 < argc) {
            units_mode = argv[++i];
        } else if (arg == "--show-parse") {
            show_parse = true;
        } else if (arg == "--top-total" && i + 1 < argc) {
            top_total = std::atoi(argv[++i]);
        } else if (arg == "--min-cpu-share" && i + 1 < argc) {
            min_cpu_share = std::atof(argv[++i]);
        } else if (arg == "--min-kwh" && i + 1 < argc) {
            min_kwh = std::atof(argv[++i]);
        } else if (arg == "--include-categories" && i + 1 < argc) {
            include_categories_csv = argv[++i];
        } else if (arg == "--exclude-categories" && i + 1 < argc) {
            exclude_categories_csv = argv[++i];
        } else if (arg == "--exclude-system") {
            exclude_system = true;
        } else if (arg == "--min-samples" && i + 1 < argc) {
            min_samples = std::atoi(argv[++i]);
        }

        else {
            std::cerr << "Unknown or incomplete argument: " << arg << "\n";
            print_usage();
            return 1;
        }
    }

    if (top_total <= 0) {
        std::cerr << "--top-total must be > 0.\n";
        return 1;
    }
    if (!std::isfinite(min_cpu_share) || min_cpu_share < 0.0 ||
        min_cpu_share > 1.0) {
        std::cerr << "--min-cpu-share must be between 0 and 1.\n";
        return 1;
    }
    if (!std::isfinite(min_kwh) || min_kwh < 0.0) {
        std::cerr << "--min-kwh must be >= 0.\n";
        return 1;
    }
    if (min_samples <= 0) {
        std::cerr << "--min-samples must be > 0.\n";
        return 1;
    }

    const auto include_categories = split_csv_lower(include_categories_csv);
    const auto exclude_categories = split_csv_lower(exclude_categories_csv);

    if (verbose_parse) {
        show_parse = true;
    }

    if (stats_mode && stats_proc_mode) {
        std::cerr << "Use either --stats or --stats-proc, not both.\n";
        return 1;
    }

    if (stats_proc_mode) {
        if (group_by != "process" && group_by != "pid") {
            std::cerr << "Invalid --group-by value. Use process or pid.\n";
            return 1;
        }
        if (sort_key != "energy" && sort_key != "co2" && sort_key != "cpu") {
            std::cerr
              << "Invalid --sort for --stats-proc. Use energy, co2 or cpu.\n";
            return 1;
        }
        if (top_n <= 0) {
            std::cerr << "--top must be > 0.\n";
            return 1;
        }
        if (output_format != "table" && output_format != "csv" &&
            output_format != "json") {
            std::cerr << "Invalid --format value. Use table, csv or json.\n";
            return 1;
        }
        if (units_mode != "raw" && units_mode != "human") {
            std::cerr << "Invalid --units value. Use raw or human.\n";
            return 1;
        }
    } else if (stats_mode) {
        if (output_format != "table" && output_format != "csv" &&
            output_format != "json") {
            std::cerr << "Invalid --format value. Use table, csv or json.\n";
            return 1;
        }
        if (sort_key != "energy" && sort_key != "co2") {
            std::cerr << "Invalid --sort for --stats. Use energy or co2.\n";
            return 1;
        }
    } else {
        if (sort_key != "energy" && sort_key != "co2") {
            std::cerr << "Invalid --sort value. Use energy or co2.\n";
            return 1;
        }
    }

    try {
        if (stats_mode) {
            run_stats_mode(input_path,
                           window_s,
                           sort_key,
                           verbose_parse,
                           show_parse,
                           output_format,
                           top_total);
            return 0;
        }

        if (stats_proc_mode) {
            run_proc_stats_mode(input_proc_path,
                                window_s,
                                sort_key,
                                group_by,
                                top_n,
                                verbose_parse,
                                output_format,
                                units_mode,
                                show_parse,
                                min_cpu_share,
                                min_kwh,
                                include_categories,
                                exclude_categories,
                                exclude_system,
                                min_samples);
            return 0;
        }

        if (kwh < 0.0) {
            std::cerr << "Missing or invalid --kwh\n";
            print_usage();
            return 1;
        }

        greenbench::carbon_estimator estimator;
        const auto result = estimator.estimate(
          { .energy_kwh = kwh,
            .country_code = country,
            .intensity_override_g_per_kw = intensity_override });

        std::cout << "energy_kwh=" << kwh << "\n";
        std::cout << "intensity_g_per_kwh=" << result.intensity_g_per_kwh
                  << " (" << result.intensity_source << ")\n";
        std::cout << "co2_g=" << result.co2_g << "\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 1;
    }
}