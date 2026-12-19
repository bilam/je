/**
 * @file core_count.h
 * @brief Cross-platform, affinity- and container-aware CPU core topology & pinning.
 */

#ifndef CORE_COUNT_H
#define CORE_COUNT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    unsigned int logical;
    unsigned int physical;
    unsigned int p_cores;
    unsigned int e_cores;
    double cgroup_quota;
    unsigned int recommended;
    bool affinity_available;
} core_count_t;

/**
 * @brief Query CPU core counts, hybrid topology, cgroup quotas, and affinity status.
 */
core_count_t get_core_count(void);

/**
 * @brief Pin the calling thread to the N-th active logical processor (0-indexed)
 *        within the process's current allowed affinity mask.
 *
 * Guarded by `affinity_available`: safely returns `false` on platforms without
 * hard thread affinity (macOS, iOS, OpenBSD, WebAssembly) or if `logical_idx`
 * is out of range (`>= get_core_count().logical`).
 *
 * @param logical_idx Zero-based index among currently allowed logical CPUs.
 * @return `true` if the thread affinity mask was updated, `false` otherwise.
 */
bool pin_thread_to_core(unsigned int logical_idx);

/**
 * @brief Restrict the calling thread's affinity mask to Performance cores (P-cores)
 *        within the process's currently allowed CPU set.
 *
 * Guarded by `affinity_available`: safely returns `false` on platforms without
 * hard thread affinity. On homogeneous CPUs where all active cores share the
 * same performance tier, pins to all active cores and returns `true`.
 *
 * @return `true` if the thread affinity mask was updated, `false` otherwise.
 */
bool pin_thread_to_p_cores(void);

#ifdef __cplusplus
}
#endif

#endif /* CORE_COUNT_H */

