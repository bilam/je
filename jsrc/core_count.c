/**
 * @file core_count.c
 * @brief Implementation of cross-platform CPU core topology and affinity detection.
 *
 * Platform internals:
 *   1. Windows:
 *      - Uses `GetProcessGroupAffinity` and `GetThreadGroupAffinity` to support
 *        both single-group affinity masks and multi-group (>64 logical core) systems.
 *      - Uses `GetLogicalProcessorInformationEx(RelationProcessorCore)` to deduplicate
 *        SMT threads into physical cores and classify P-cores vs. E-cores via
 *        `Processor.EfficiencyClass`.
 *   2. Linux, Raspberry Pi & Android:
 *      - Uses dynamically sized `CPU_ALLOC` bitsets with `sched_getaffinity` so
 *        systems with >1024 logical cores are handled without `CPU_SETSIZE` limits.
 *      - Deduplicates physical cores via `/sys/devices/system/cpu/cpuN/topology/thread_siblings_list`.
 *      - Classifies P-cores vs. E-cores via `cpu_capacity` (ARM big.LITTLE / Intel hybrid)
 *        with fallback to `cpufreq/cpuinfo_max_freq`.
 *      - Parses cgroup v2 (`/proc/self/cgroup` -> `cpu.max`) and cgroup v1
 *        (`cpu.cfs_quota_us` / `cpu.cfs_period_us`) using integer ceiling math.
 *   3. macOS, iOS & iOS Simulator:
 *      - Queries `hw.activecpu`, `hw.physicalcpu`, `hw.nperflevels`,
 *        `hw.perflevel0.physicalcpu`, and `hw.perflevel1.physicalcpu` via `sysctlbyname`.
 *      - Sets `affinity_available = false` (Apple platforms do not expose hard CPU pinning masks).
 *   4. FreeBSD:
 *      - Queries `cpuset_getaffinity` for the current process (`CPU_WHICH_PID`, `-1`).
 *      - Parses `kern.sched.topology_spec` XML `<group>` `THREAD` masks to count
 *        affinity-filtered physical cores, with fallback to `kern.smp.cores`.
 *   5. OpenBSD:
 *      - Queries `CTL_HW` / `HW_NCPUONLINE` and `HW_SMT` via `sysctl`.
 *      - Sets `affinity_available = false` (OpenBSD lacks a userland affinity API).
 *   6. WebAssembly — Emscripten (wasm32 & wasm64 Browser/Node.js):
 *      - Calls `emscripten_num_logical_cores()` (backed by `navigator.hardwareConcurrency`
 *        in browsers or `os.cpus().length` in Node.js).
 *      - Sets `affinity_available = false`.
 *   7. WebAssembly — Standalone WASI (wasm32-wasip1 / wasm64-wasip1):
 *      - Safely returns `1` without calling unsupported `sysconf(_SC_NPROCESSORS_ONLN)`.
 *      - Sets `affinity_available = false`.
 */

#if (defined(__linux__) || defined(__ANDROID__)) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "core_count.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
/**
 * @brief Count set bits (population count) in a 64-bit unsigned integer.
 *
 * Portable bit-counting helper used across 32-bit and 64-bit Windows builds
 * without relying on compiler-specific intrinsics.
 *
 * @param mask 64-bit bitmask to inspect.
 * @return Number of bits set to 1.
 */
static unsigned int popcount_u64(unsigned long long mask) {
    unsigned int count = 0;
    while (mask) {
        count += (unsigned int)(mask & 1ULL);
        mask >>= 1;
    }
    return count;
}
#endif

/* =========================================================================
 * 1. WINDOWS (32/64-bit x86 & ARM64, >64 cores / Multi-Group + EfficiencyClass)
 * ========================================================================= */
#if defined(_WIN32)
#include <windows.h>

core_count_t get_core_count(void) {
    core_count_t count = {0, 0, 0, 0, -1.0, 1, false};

    /* Step 1: Query processor groups assigned to the current process.
       On Windows 11 / Server 2022+, processes can span multiple groups (>64 cores). */
    WORD group_count = 0;
    GetProcessGroupAffinity(GetCurrentProcess(), &group_count, NULL);

    WORD *groups = NULL;
    if (group_count > 0) {
        groups = (WORD *)malloc(group_count * sizeof(WORD));
        if (groups && GetProcessGroupAffinity(GetCurrentProcess(), &group_count, groups)) {
            count.affinity_available = true;
        } else {
            free(groups);
            groups = NULL;
            group_count = 0;
        }
    }

    /* Query the calling thread's group and bitmask for single-group pinning */
    GROUP_AFFINITY thread_ga;
    ZeroMemory(&thread_ga, sizeof(thread_ga));
    BOOL has_thread_ga = GetThreadGroupAffinity(GetCurrentThread(), &thread_ga);
    if (has_thread_ga) {
        count.affinity_available = true;
    }

    /* Step 2: Retrieve all physical processor cores system-wide */
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len);
    if (len == 0) {
        free(groups);
        DWORD active = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        count.logical = active > 0 ? (unsigned int)active : 1;
        count.physical = count.p_cores = count.recommended = count.logical;
        return count;
    }

    BYTE *buf = (BYTE *)malloc(len);
    if (!buf || !GetLogicalProcessorInformationEx(RelationProcessorCore,
                                                 (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf,
                                                 &len)) {
        free(buf);
        free(groups);
        DWORD active = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        count.logical = active > 0 ? (unsigned int)active : 1;
        count.physical = count.p_cores = count.recommended = count.logical;
        return count;
    }

    /* Pass 1: Determine minimum and maximum EfficiencyClass among active cores.
       On Windows hybrid CPUs, higher EfficiencyClass indicates higher performance. */
    BYTE max_eff_class = 0;
    BYTE min_eff_class = 255;
    DWORD offset = 0;

    while (offset < len) {
        PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX item =
            (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + offset);

        if (item->Relationship == RelationProcessorCore) {
            BOOL active = FALSE;
            for (WORD g = 0; g < item->Processor.GroupCount; g++) {
                WORD grp = item->Processor.GroupMask[g].Group;
                KAFFINITY mask = item->Processor.GroupMask[g].Mask;
                if (group_count == 1 && has_thread_ga && thread_ga.Group == grp) {
                    if (mask & thread_ga.Mask) active = TRUE;
                } else {
                    for (WORD pg = 0; pg < group_count; pg++) {
                        if (groups[pg] == grp && mask != 0) active = TRUE;
                    }
                }
            }
            if (active) {
                if (item->Processor.EfficiencyClass > max_eff_class)
                    max_eff_class = item->Processor.EfficiencyClass;
                if (item->Processor.EfficiencyClass < min_eff_class)
                    min_eff_class = item->Processor.EfficiencyClass;
            }
        }
        offset += item->Size;
    }

    /* Pass 2: Accumulate logical threads, physical cores, P-cores, and E-cores */
    offset = 0;
    while (offset < len) {
        PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX item =
            (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + offset);

        if (item->Relationship == RelationProcessorCore) {
            BOOL core_counted = FALSE;

            for (WORD g = 0; g < item->Processor.GroupCount; g++) {
                WORD grp = item->Processor.GroupMask[g].Group;
                KAFFINITY core_mask = item->Processor.GroupMask[g].Mask;
                KAFFINITY eff_mask = 0;

                if (group_count == 1 && has_thread_ga && thread_ga.Group == grp) {
                    eff_mask = core_mask & thread_ga.Mask;
                } else {
                    for (WORD pg = 0; pg < group_count; pg++) {
                        if (groups[pg] == grp) {
                            eff_mask = core_mask;
                            break;
                        }
                    }
                }

                if (eff_mask != 0) {
                    count.logical += popcount_u64((unsigned long long)eff_mask);
                    if (!core_counted) {
                        count.physical++;
                        if (max_eff_class > min_eff_class &&
                            item->Processor.EfficiencyClass < max_eff_class) {
                            count.e_cores++;
                        } else {
                            count.p_cores++;
                        }
                        core_counted = TRUE;
                    }
                }
            }
        }
        offset += item->Size;
    }

    free(buf);
    free(groups);

    if (count.logical == 0) count.logical = 1;
    if (count.physical == 0) {
        count.physical = count.logical;
        count.p_cores = count.physical;
    }
    count.recommended = count.logical;
    return count;
}

/* =========================================================================
 * 2. LINUX, RASPBERRY PI & ANDROID (Dynamic CPU_ALLOC + sysfs + cgroup v1/v2)
 *    Covers x86, x86_64, armhf, armv7-a, aarch64 / arm64-v8a
 * ========================================================================= */
#elif defined(__linux__) || defined(__ANDROID__)
#include <sched.h>
#include <unistd.h>

/**
 * @brief Read a single signed integer from a sysfs/procfs text file.
 * @return 1 on success, 0 if file cannot be opened or parsed.
 */
static int read_int_file(const char *path, int *out) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int ok = (fscanf(f, "%d", out) == 1);
    fclose(f);
    return ok;
}

/**
 * @brief Read relative compute capacity or max frequency for a given logical CPU.
 *
 * Checks `/sys/devices/system/cpu/cpuN/cpu_capacity` first (exposed by ARM
 * big.LITTLE and modern hybrid kernels), falling back to
 * `/sys/devices/system/cpu/cpuN/cpufreq/cpuinfo_max_freq`.
 *
 * @param cpu Logical CPU index.
 * @return Positive capacity/frequency metric, or 0 if unavailable.
 */
static int read_cpu_perf_metric(int cpu) {
    char path[128];
    int val = 0;
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", cpu);
    if (read_int_file(path, &val) && val > 0) return val;

    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
    if (read_int_file(path, &val) && val > 0) return val;

    return 0;
}

/**
 * @brief Detect active Linux/Android cgroup v2 or cgroup v1 CPU bandwidth limits.
 *
 * @param[out] ceil_out Receives `ceil(quota / period)` via integer math when limited.
 * @return Fractional CPU limit (`quota / period`), or `-1.0` if unlimited/unavailable.
 */
static double get_linux_cgroup_quota(unsigned int *ceil_out) {
    *ceil_out = 0;

    char cgroup_rel[512] = {0};
    FILE *proc_cg = fopen("/proc/self/cgroup", "r");
    if (proc_cg) {
        char line[512];
        while (fgets(line, sizeof(line), proc_cg)) {
            /* cgroup v2 unified hierarchy entry starts with "0::" */
            if (strncmp(line, "0::", 3) == 0) {
                char *p = line + 3;
                p[strcspn(p, "\r\n")] = '\0';
                snprintf(cgroup_rel, sizeof(cgroup_rel), "%s", p);
                break;
            }
        }
        fclose(proc_cg);
    }

    const char *v2_candidates[2] = {NULL, "/sys/fs/cgroup/cpu.max"};
    char specific_v2[600];
    if (cgroup_rel[0] != '\0' && strcmp(cgroup_rel, "/") != 0) {
        snprintf(specific_v2, sizeof(specific_v2), "/sys/fs/cgroup%s/cpu.max", cgroup_rel);
        v2_candidates[0] = specific_v2;
    }

    for (int i = 0; i < 2; i++) {
        if (!v2_candidates[i]) continue;
        FILE *f = fopen(v2_candidates[i], "r");
        if (f) {
            char quota_str[64];
            long long period = 0;
            if (fscanf(f, "%63s %lld", quota_str, &period) == 2) {
                fclose(f);
                if (strcmp(quota_str, "max") != 0 && period > 0) {
                    long long quota = strtoll(quota_str, NULL, 10);
                    if (quota > 0) {
                        long long q_ceil = (quota + period - 1) / period;
                        *ceil_out = q_ceil > 0 ? (unsigned int)q_ceil : 1;
                        return (double)quota / (double)period;
                    }
                }
                return -1.0;
            }
            fclose(f);
        }
    }

    /* Fallback to cgroup v1 CFS bandwidth files */
    long long quota = -1, period = -1;
    FILE *fq = fopen("/sys/fs/cgroup/cpu/cpu.cfs_quota_us", "r");
    FILE *fp = fopen("/sys/fs/cgroup/cpu/cpu.cfs_period_us", "r");
    if (fq && fp) {
        if (fscanf(fq, "%lld", &quota) == 1 && fscanf(fp, "%lld", &period) == 1) {
            fclose(fq);
            fclose(fp);
            if (quota > 0 && period > 0) {
                long long q_ceil = (quota + period - 1) / period;
                *ceil_out = q_ceil > 0 ? (unsigned int)q_ceil : 1;
                return (double)quota / (double)period;
            }
            return -1.0;
        }
    }
    if (fq) fclose(fq);
    if (fp) fclose(fp);

    return -1.0;
}

/**
 * @brief Dynamically allocate and populate a `cpu_set_t` via `sched_getaffinity`.
 *
 * Starts at 1024 CPUs and doubles on `EINVAL` up to 65536 CPUs to support
 * large multi-socket servers without static `CPU_SETSIZE` truncation.
 *
 * @param[out] max_cpus_out Capacity (in CPUs) of the returned `cpu_set_t`.
 * @return Allocated `cpu_set_t*` (caller must free with `CPU_FREE`), or NULL on error.
 */
static cpu_set_t *get_dynamic_affinity(int *max_cpus_out) {
    int ncpus = 1024;
    while (ncpus <= 65536) {
        size_t setsize = CPU_ALLOC_SIZE(ncpus);
        cpu_set_t *set = CPU_ALLOC(ncpus);
        if (!set) return NULL;

        CPU_ZERO_S(setsize, set);
        if (sched_getaffinity(0, setsize, set) == 0) {
            *max_cpus_out = ncpus;
            return set;
        }

        CPU_FREE(set);
        if (errno != EINVAL) {
            return NULL;
        }
        ncpus *= 2;
    }
    return NULL;
}

core_count_t get_core_count(void) {
    core_count_t count = {0, 0, 0, 0, -1.0, 1, false};
    int max_cpus = 0;
    cpu_set_t *allowed = get_dynamic_affinity(&max_cpus);

    if (!allowed) {
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        count.logical = n > 0 ? (unsigned int)n : 1;
        count.physical = count.p_cores = count.recommended = count.logical;
        return count;
    }

    count.affinity_available = true;
    size_t setsize = CPU_ALLOC_SIZE(max_cpus);
    count.logical = (unsigned int)CPU_COUNT_S(setsize, allowed);

    /* Pass 1: Find min/max capacity or max_freq across allowed CPUs */
    int max_cap = 0, min_cap = 0x7fffffff;
    int has_cap = 0;

    for (int cpu = 0; cpu < max_cpus; cpu++) {
        if (!CPU_ISSET_S(cpu, setsize, allowed)) continue;
        int val = read_cpu_perf_metric(cpu);
        if (val > 0) {
            has_cap = 1;
            if (val > max_cap) max_cap = val;
            if (val < min_cap) min_cap = val;
        }
    }

    /* Pass 2: Deduplicate SMT siblings via sysfs and classify P-cores vs. E-cores */
    cpu_set_t *accounted = CPU_ALLOC(max_cpus);
    if (accounted) {
        CPU_ZERO_S(setsize, accounted);

        for (int cpu = 0; cpu < max_cpus; cpu++) {
            if (!CPU_ISSET_S(cpu, setsize, allowed) || CPU_ISSET_S(cpu, setsize, accounted)) {
                continue;
            }

            count.physical++;
            CPU_SET_S(cpu, setsize, accounted);

            int val = read_cpu_perf_metric(cpu);
            if (has_cap && max_cap > min_cap && val > 0 && val < max_cap) {
                count.e_cores++;
            } else {
                count.p_cores++;
            }

            /* Parse comma-separated list/ranges in thread_siblings_list (e.g., "0,4" or "0-1") */
            char sib_path[128];
            snprintf(sib_path, sizeof(sib_path),
                     "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", cpu);
            FILE *f = fopen(sib_path, "r");
            if (f) {
                char line[256];
                if (fgets(line, sizeof(line), f)) {
                    char *tok = strtok(line, ",\n");
                    while (tok) {
                        int s = 0, e = 0;
                        if (sscanf(tok, "%d-%d", &s, &e) == 2) {
                            for (int i = s; i <= e && i < max_cpus; i++) {
                                if (i >= 0) CPU_SET_S(i, setsize, accounted);
                            }
                        } else if (sscanf(tok, "%d", &s) == 1) {
                            if (s >= 0 && s < max_cpus) CPU_SET_S(s, setsize, accounted);
                        }
                        tok = strtok(NULL, ",\n");
                    }
                }
                fclose(f);
            }
        }
        CPU_FREE(accounted);
    }

    CPU_FREE(allowed);

    if (count.physical == 0) {
        count.physical = count.p_cores = count.logical;
    }

    unsigned int quota_ceil = 0;
    count.cgroup_quota = get_linux_cgroup_quota(&quota_ceil);
    count.recommended = count.logical;

    if (count.cgroup_quota > 0.0 && quota_ceil > 0 && quota_ceil < count.recommended) {
        count.recommended = quota_ceil;
    }

    return count;
}

/* =========================================================================
 * 3. macOS, iOS & iOS Simulator (Intel & Apple Silicon perflevel0 / perflevel1)
 *    Note: Apple OSes do not expose hard CPU pinning masks (affinity_available = false)
 * ========================================================================= */
#elif defined(__APPLE__)
#include <sys/types.h>
#include <sys/sysctl.h>
#include <unistd.h>

/**
 * @brief Query an unsigned integer sysctl key by name on macOS / iOS.
 */
static unsigned int get_sysctl_uint(const char *name) {
    int val = 0;
    size_t sz = sizeof(val);
    if (sysctlbyname(name, &val, &sz, NULL, 0) == 0 && val > 0) {
        return (unsigned int)val;
    }
    return 0;
}

core_count_t get_core_count(void) {
    core_count_t count = {0, 0, 0, 0, -1.0, 1, false};

    count.logical = get_sysctl_uint("hw.activecpu");
    if (count.logical == 0) {
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        count.logical = n > 0 ? (unsigned int)n : 1;
    }

    count.physical = get_sysctl_uint("hw.physicalcpu");
    if (count.physical == 0) count.physical = count.logical;

    /* Apple Silicon (Mac & iPhone/iPad) exposes perflevel0 (P-cores) and perflevel1 (E-cores) */
    unsigned int perf_levels = get_sysctl_uint("hw.nperflevels");
    if (perf_levels >= 2) {
        count.p_cores = get_sysctl_uint("hw.perflevel0.physicalcpu");
        count.e_cores = get_sysctl_uint("hw.perflevel1.physicalcpu");
    }

    if (count.p_cores == 0 && count.e_cores == 0) {
        count.p_cores = count.physical;
        count.e_cores = 0;
    }

    count.recommended = count.logical;
    return count;
}

/* =========================================================================
 * 4. FREEBSD (cpuset_getaffinity + kern.sched.topology_spec)
 * ========================================================================= */
#elif defined(__FreeBSD__)
#include <sys/param.h>
#include <sys/cpuset.h>
#include <sys/sysctl.h>
#include <unistd.h>

/**
 * @brief Parse `kern.sched.topology_spec` XML to count affinity-active physical cores.
 *
 * FreeBSD represents SMT sibling threads inside `<group>` blocks tagged with
 * `name="THREAD"` and hex CPU bitmasks inside `<cpu ...>...</cpu>`.
 *
 * @param allowed Process affinity `cpuset_t`.
 * @return Number of physical cores with at least one thread in `allowed`, or 0 on error.
 */
static unsigned int count_freebsd_physical_cores(const cpuset_t *allowed) {
    size_t len = 0;
    if (sysctlbyname("kern.sched.topology_spec", NULL, &len, NULL, 0) != 0 || len == 0) return 0;

    char *xml = (char *)malloc(len + 1);
    if (!xml) return 0;
    if (sysctlbyname("kern.sched.topology_spec", xml, &len, NULL, 0) != 0) {
        free(xml);
        return 0;
    }
    xml[len] = '\0';

    unsigned int physical = 0;
    const char *p = xml;

    while ((p = strstr(p, "<group")) != NULL) {
        const char *end_group = strstr(p, "</group>");
        if (!end_group) break;

        const char *thread_flag = strstr(p, "name=\"THREAD\"");
        if (thread_flag && thread_flag < end_group) {
            const char *cpu_tag = strstr(p, "<cpu");
            if (cpu_tag && cpu_tag < end_group) {
                const char *gt = strchr(cpu_tag, '>');
                if (gt && gt < end_group) {
                    char mask_buf[256];
                    size_t mlen = (size_t)(end_group - (gt + 1));
                    if (mlen >= sizeof(mask_buf)) mlen = sizeof(mask_buf) - 1;
                    memcpy(mask_buf, gt + 1, mlen);
                    mask_buf[mlen] = '\0';

                    int active = 0, word_idx = 0;
                    char *tok = strtok(mask_buf, ", \t\r\n<");
                    while (tok) {
                        unsigned long long val = strtoull(tok, NULL, 16);
                        for (int bit = 0; bit < 64; bit++) {
                            if (val & (1ULL << bit)) {
                                int cpu_id = word_idx * 64 + bit;
                                if (cpu_id < CPU_SETSIZE && CPU_ISSET(cpu_id, allowed)) active = 1;
                            }
                        }
                        word_idx++;
                        tok = strtok(NULL, ", \t\r\n<");
                    }
                    if (active) physical++;
                }
            }
            p = end_group + 8;
        } else {
            p += 6;
        }
    }

    free(xml);
    return physical;
}

core_count_t get_core_count(void) {
    core_count_t count = {0, 0, 0, 0, -1.0, 1, false};
    cpuset_t allowed;
    CPU_ZERO(&allowed);

    if (cpuset_getaffinity(CPU_LEVEL_WHICH, CPU_WHICH_PID, -1, sizeof(allowed), &allowed) == 0) {
        count.affinity_available = true;
        count.logical = (unsigned int)CPU_COUNT(&allowed);
        count.physical = count_freebsd_physical_cores(&allowed);
    } else {
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        count.logical = n > 0 ? (unsigned int)n : 1;
    }

    if (count.physical == 0) {
        int cores = 0;
        size_t sz = sizeof(cores);
        if (sysctlbyname("kern.smp.cores", &cores, &sz, NULL, 0) == 0 && cores > 0) {
            count.physical = (unsigned int)cores < count.logical ? (unsigned int)cores : count.logical;
        } else {
            count.physical = count.logical;
        }
    }

    count.p_cores = count.physical;
    count.e_cores = 0;
    count.recommended = count.logical;
    return count;
}

/* =========================================================================
 * 5. OPENBSD
 *    Note: OpenBSD does not support userland CPU affinity masks (affinity_available = false)
 * ========================================================================= */
#elif defined(__OpenBSD__)
#include <sys/types.h>
#include <sys/sysctl.h>
#include <unistd.h>

core_count_t get_core_count(void) {
    core_count_t count = {0, 0, 0, 0, -1.0, 1, false};
    int mib[2] = { CTL_HW, HW_NCPUONLINE };
    int val = 0;
    size_t sz = sizeof(val);

    if (sysctl(mib, 2, &val, &sz, NULL, 0) == 0 && val > 0) {
        count.logical = (unsigned int)val;
    } else {
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        count.logical = n > 0 ? (unsigned int)n : 1;
    }

    /* OpenBSD disables SMT by default (hw.smt=0); halve logical count only if hw.smt=1 */
    int smt = 0;
    int smt_mib[2] = { CTL_HW, HW_SMT };
    sz = sizeof(smt);
    if (sysctl(smt_mib, 2, &smt, &sz, NULL, 0) == 0 && smt == 1) {
        count.physical = count.logical >= 2 ? count.logical / 2 : 1;
    } else {
        count.physical = count.logical;
    }

    count.p_cores = count.physical;
    count.e_cores = 0;
    count.recommended = count.logical;
    return count;
}

/* =========================================================================
 * 6. WEBASSEMBLY — EMSCRIPTEN (wasm32 & wasm64 Browser/Node.js)
 *    Uses emscripten_num_logical_cores() -> navigator.hardwareConcurrency
 * ========================================================================= */
#elif defined(__EMSCRIPTEN__)
#include <emscripten/threading.h>
#include <unistd.h>

core_count_t get_core_count(void) {
    int n = emscripten_num_logical_cores();
    if (n <= 0) {
        long sc = sysconf(_SC_NPROCESSORS_ONLN);
        n = sc > 0 ? (int)sc : 1;
    }
    unsigned int c = (unsigned int)n;
    /* Web browsers & Node.js Wasm workers do not expose physical/SMT topology or CPU pinning */
    core_count_t count = {c, c, c, 0, -1.0, c, false};
    return count;
}

/* =========================================================================
 * 7. WEBASSEMBLY — STANDALONE WASI (wasm32-wasip1 / wasm64-wasip1)
 * ========================================================================= */
#elif defined(__wasi__)

core_count_t get_core_count(void) {
    /* Standard WASI does not expose host core count or CPU affinity APIs */
    core_count_t count = {1, 1, 1, 0, -1.0, 1, false};
    return count;
}

/* =========================================================================
 * 8. GENERIC POSIX FALLBACK
 * ========================================================================= */
#else
#include <unistd.h>

core_count_t get_core_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned int c = n > 0 ? (unsigned int)n : 1;
    core_count_t count = {c, c, c, 0, -1.0, c, false};
    return count;
}
#endif
