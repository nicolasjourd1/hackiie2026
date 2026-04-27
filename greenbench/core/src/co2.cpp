#include "greenbench/core/co2.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <unordered_map>

namespace {

/**
 * @brief Normalise un code pays en majuscules.
 * @param code Code pays libre.
 * @return Code converti en uppercase ASCII.
 */
std::string
upper2(std::string code)
{
    std::transform(code.begin(), code.end(), code.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return code;
}

const std::unordered_map<std::string, double> COUNTRY_INTENSITY = {
    { "FR", 55.0 },  { "SE", 20.0 },  { "NO", 25.0 },  { "GB", 180.0 },
    { "DE", 350.0 }, { "ES", 160.0 }, { "IT", 290.0 }, { "US", 380.0 },
    { "CA", 120.0 }, { "PL", 650.0 }, { "IN", 700.0 }
};

} // namespace

namespace greenbench {

/**
 * @brief Recherche l'intensité carbone de référence pour un pays donné.
 */
std::optional<double>
carbon_estimator::default_intensity_for_country(const std::string& country_code)
{
    const auto normalized = upper2(country_code);
    const auto it = COUNTRY_INTENSITY.find(normalized);
    if (it == COUNTRY_INTENSITY.end()) {
        return std::nullopt;
    }
    return it->second;
}

/**
 * @brief Estime l'émission carbone d'un échantillon d'énergie.
 */
carbon_result
carbon_estimator::estimate(const carbon_input& input) const
{
    if (input.energy_kwh < 0.0) {
        throw std::invalid_argument("energy_kwh must be >= 0");
    }

    carbon_result out;

    if (input.intensity_override_g_per_kw.has_value()) {
        if (input.intensity_override_g_per_kw.value() < 0.0) {
            throw std::invalid_argument(
              "intensity_override_g_per_kwh must be >= 0");
        }
        out.intensity_g_per_kwh = input.intensity_override_g_per_kw.value();
        out.intensity_source = "override";
    } else {
        const auto fallback = default_intensity_for_country(input.country_code);
        out.intensity_g_per_kwh = fallback.value_or(400.0);
        out.intensity_source =
          fallback.has_value() ? "country_fallback" : "global_fallback";
    }

    out.co2_g = input.energy_kwh * out.intensity_g_per_kwh;
    return out;
}

} // namespace greenbench