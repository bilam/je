/**
 * @file core_count.h
 * @brief Cross-platform, affinity- and container-aware CPU core topology detection.
 *
 * Provides a portable C/C++ interface to query logical processors, physical cores,
 * hybrid Performance (P-core) vs. Efficiency (E-core) counts, Linux/Android cgroup
 * CPU bandwidth quotas, and CPU affinity support across:
 *   - Windows (32/64-bit x86 and ARM64, including >64-core multi-group systems)
 *   - Linux & Raspberry Pi (32-bit armhf, aarch64, x86, x86_64, >1024 cores)
 *   - Android (armeabi-v7a, arm64-v8a, x86, x86_64)
 *   - macOS, iOS & iOS Simulator (Apple Silicon and Intel)
 *   - FreeBSD & OpenBSD (x86_64 and aarch64)
 *   - WebAssembly (wasm32 & wasm64 via Emscripten browser/Node.js and standalone WASI)
 */

#ifndef CORE_COUNT_H
#define CORE_COUNT_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @struct core_count_t
 * @brief Holds detected CPU core counts, container quotas, and affinity capabilities.
 */
typedef struct {
    /**
     * Number of logical processors (hardware threads) available to the calling
     * process/thread after applying OS CPU affinity masks. Always >= 1.
     */
    unsigned int logical;

    /**
     * Number of physical CPU cores available to the calling process/thread
     * after deduplicating SMT / Hyper-Threading sibling threads within the
     * active affinity mask. Always >= 1.
     */
    unsigned int physical;

    /**
     * Number of Performance physical cores (P-cores) within the active affinity
     * mask on hybrid architectures (Apple Silicon, Intel 12th Gen+, ARM big.LITTLE).
     * Equals `physical` on homogeneous CPUs or platforms without topology exposure.
     */
    unsigned int p_cores;

    /**
     * Number of Efficiency physical cores (E-cores) within the active affinity
     * mask on hybrid architectures. Equals `0` on homogeneous CPUs.
     */
    unsigned int e_cores;

    /**
     * Effective fractional CPU bandwidth quota enforced by Linux/Android cgroups
     * (cgroup v2 `cpu.max` or cgroup v1 `cpu.cfs_quota_us / cpu.cfs_period_us`),
     * e.g., `1.5` for a 1.5-CPU container limit.
     * Set to `-1.0` when unlimited or not applicable on the current OS.
     */
    double cgroup_quota;

    /**
     * Recommended number of worker threads to spawn.
     * Computed as `min(logical, ceil(cgroup_quota))` when a positive cgroup quota
     * is active, or `logical` otherwise. Always >= 1.
     */
    unsigned int recommended;

    /**
     * Indicates whether the operating system exposes a user-space CPU affinity
     * mask API AND whether querying the current affinity mask succeeded.
     * - `true`: Windows, Linux, Raspberry Pi, Android, FreeBSD (on success).
     * - `false`: macOS, iOS, OpenBSD, WebAssembly (Emscripten/WASI), or fallback paths.
     */
    bool affinity_available;
} core_count_t;

/**
 * @brief Query CPU core counts, hybrid topology, cgroup quotas, and affinity status.
 *
 * Inspects the current process/thread CPU affinity mask and hardware topology
 * using native OS kernel interfaces without external dependencies or `-lm`.
 *
 * @return A populated `core_count_t` structure. All count fields (`logical`,
 *         `physical`, `recommended`) are guaranteed to be at least `1`.
 */
core_count_t get_core_count(void);

#ifdef __cplusplus
}
#endif

#endif /* CORE_COUNT_H */
