#ifndef CO2_H_
#define CO2_H_

#include <optional>
#include <string>

namespace greenbench {

/**
 * @brief Entrée d'estimation carbone pour un intervalle de mesure.
 */
struct carbon_input
{
    /** Énergie consommée sur l'intervalle, en kWh. */
    double energy_kwh{ 0.0 };
    /** Code pays (FR, DE, US). */
    std::string country_code;
    /**
     * @brief Intensité carbone explicite a utiliser, en gCO2e/kWh.
     *
     * Si renseignée, cette valeur a priorité sur la table par pays.
     */
    std::optional<double> intensity_override_g_per_kw;
};

/**
 * @brief Résultat d'estimation carbone pour un intervalle.
 */
struct carbon_result
{
    /** Intensité appliquée en gCO2e/kWh. */
    double intensity_g_per_kwh{ 0.0 };
    /** Emissions estimées sur l'intervalle, en grammes CO2e. */
    double co2_g{ 0.0 };
    /** Origine de l'intensité: override, country_fallback ou global_fallback.
     */
    std::string intensity_source;
};

/**
 * @brief Estimateur de CO2 à partir d'énergie et d'intensité carbone.
 */
class carbon_estimator
{
  public:
    /**
     * @brief Calcule les émissions CO2 associées a une consommation électrique.
     * @param input Paramètres d'entrée (énergie, pays, override optionnel).
     * @return Estimation complète (intensité appliquée, co2, source).
     * @throws std::invalid_argument si une valeur numérique est négative.
     */
    carbon_result estimate(const carbon_input& input) const;

    /**
     * @brief Retourne l'intensiée carbone par defaut d'un pays.
     * @param country_code Code pays
     * @return Intensite en gCO2e/kWh, ou std::nullopt si pays inconnu.
     */
    static std::optional<double> default_intensity_for_country(
      const std::string& country_code);
};

} // namespace greenbench

#endif /* CO2_H_ */
