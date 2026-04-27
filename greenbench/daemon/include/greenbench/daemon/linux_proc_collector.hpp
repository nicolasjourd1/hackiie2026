#ifndef LINUX_PROC_COLLECTOR_H_
#define LINUX_PROC_COLLECTOR_H_

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace greenbench::daemon {

/**
 * @brief Unité de temps CPU du noyau Linux.
 *
 * Un jiffy est un "tick" d'horloge noyau utilisé pour comptabiliser
 * le temps CPU cumulé des coeurs et des processus.
 */

/**
 * @brief Temps CPU cumulés d'un processus Linux (fichier /proc/<pid>/stat).
 */
struct proc_times
{
    /** Nom de commande du processus. */
    std::string comm;
    /** Temps utilisateur cumulé en jiffies. */
    long long utime_jiffies{ 0 };
    /** Temps noyau cumulé en jiffies. */
    long long stime_jiffies{ 0 };
};

/**
 * @brief Capture instantanée de l'état CPU systeme + processus.
 */
struct proc_snapshot
{
    /** Somme des jiffies CPU globales depuis le boot. */
    long long total_cpu_jiffies{ 0 };
    /** Somme des jiffies idle (+ iowait) depuis le boot. */
    long long idle_cpu_jiffies{ 0 };
    /** Index des processus observables, clés par PID. */
    std::unordered_map<int, proc_times> by_pid;
};

/**
 * @brief Delta CPU calculé pour un processus entre deux snapshots.
 */
struct proc_delta
{
    /** Identifiant du processus. */
    int pid{ 0 };
    /** Nom de commande du processus. */
    std::string comm;
    /** Variation de jiffies sur l'intervalle. */
    long long delta_jiffies{ 0 };
    /** Part CPU normalisée sur l'intervalle, comprise entre 0 et 1. */
    double cpu_share{ 0.0 }; // entre 0 et 1
};

/**
 * @brief Collecteur Linux basé sur /proc pour estimer l'activite CPU par PID.
 */
class linux_proc_collector
{

  public:
    /**
     * @brief Lit un snapshot global CPU + processus depuis /proc.
     * @return Snapshot complet, ou std::nullopt en cas d'échec de lecture.
     */
    std::optional<proc_snapshot> collect() const;

    /**
     * @brief Compare deux snapshots et calcule les deltas par processus.
     * @param prev Snapshot precedent.
     * @param curr Snapshot courant.
     * @return Liste triée par delta_jiffies décroissant.
     */
    static std::vector<proc_delta> diff(const proc_snapshot& prev,
                                        const proc_snapshot& curr);
};

} // namespace greenbench::daemon

#endif /* LINUX_PROC_COLLECTOR_H_ */
