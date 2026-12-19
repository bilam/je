/**
 * @file core_count.c
 * @brief Implementation of cross-platform CPU core topology and thread pinning.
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
 * 1. WINDOWS (32/64-bit x86 & ARM64, Multi-Group + EfficiencyClass + Pinning)
 * ========================================================================= */
#if defined(_WIN32)
#include <windows.h>

core_count_t get_core_count(void) {
    core_count_t count = {0, 0, 0, 0, -1.0, 1, false};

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

    GROUP_AFFINITY thread_ga;
    ZeroMemory(&thread_ga, sizeof(thread_ga));
    BOOL has_thread_ga = GetThreadGroupAffinity(GetCurrentThread(), &thread_ga);
    if (has_thread_ga) {
        count.affinity_available = true;
    }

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

bool pin_thread_to_core(unsigned int logical_idx) {
    core_count_t info = get_core_count();
    if (!info.affinity_available || logical_idx >= info.logical) return false;

    GROUP_AFFINITY thread_ga;
    ZeroMemory(&thread_ga, sizeof(thread_ga));
    if (!GetThreadGroupAffinity(GetCurrentThread(), &thread_ga)) return false;

    unsigned int seen = 0;
    unsigned int max_bits = (unsigned int)(sizeof(KAFFINITY) * 8);
    for (unsigned int bit = 0; bit < max_bits; bit++) {
        KAFFINITY bit_mask = ((KAFFINITY)1) << bit;
        if (thread_ga.Mask & bit_mask) {
            if (seen == logical_idx) {
                GROUP_AFFINITY target;
                ZeroMemory(&target, sizeof(target));
                target.Group = thread_ga.Group;
                target.Mask = bit_mask;
                return SetThreadGroupAffinity(GetCurrentThread(), &target, NULL) != 0;
            }
            seen++;
        }
    }
    return false;
}

bool pin_thread_to_p_cores(void) {
    core_count_t info = get_core_count();
    if (!info.affinity_available) return false;

    GROUP_AFFINITY thread_ga;
    ZeroMemory(&thread_ga, sizeof(thread_ga));
    if (!GetThreadGroupAffinity(GetCurrentThread(), &thread_ga)) return false;

    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len);
    if (len == 0) return false;

    BYTE *buf = (BYTE *)malloc(len);
    if (!buf || !GetLogicalProcessorInformationEx(RelationProcessorCore,
                                                 (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf,
                                                 &len)) {
        free(buf);
        return false;
    }

    BYTE max_eff_class = 0;
    DWORD offset = 0;
    while (offset < len) {
        PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX item =
            (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + offset);
        if (item->Relationship == RelationProcessorCore) {
            for (WORD g = 0; g < item->Processor.GroupCount; g++) {
                if (item->Processor.GroupMask[g].Group == thread_ga.Group &&
                    (item->Processor.GroupMask[g].Mask & thread_ga.Mask) != 0) {
                    if (item->Processor.EfficiencyClass > max_eff_class) {
                        max_eff_class = item->Processor.EfficiencyClass;
                    }
                }
            }
        }
        offset += item->Size;
    }

    KAFFINITY p_mask = 0;
    offset = 0;
    while (offset < len) {
        PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX item =
            (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + offset);
        if (item->Relationship == RelationProcessorCore &&
            item->Processor.EfficiencyClass == max_eff_class) {
            for (WORD g = 0; g < item->Processor.GroupCount; g++) {
                if (item->Processor.GroupMask[g].Group == thread_ga.Group) {
                    p_mask |= (item->Processor.GroupMask[g].Mask & thread_ga.Mask);
                }
            }
        }
        offset += item->Size;
    }

    free(buf);
    if (p_mask == 0) return false;

    GROUP_AFFINITY target;
    ZeroMemory(&target, sizeof(target));
    target.Group = thread_ga.Group;
    target.Mask = p_mask;
    return SetThreadGroupAffinity(GetCurrentThread(), &target, NULL) != 0;
}

/* =========================================================================
 * 2. LINUX, RASPBERRY PI & ANDROID (Dynamic CPU_ALLOC + sysfs + cgroup + Pinning)
 * ========================================================================= */
#elif defined(__linux__) || defined(__ANDROID__)
#include <sched.h>
#include <unistd.h>

static int read_int_file(const char *path, int *out) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int ok = (fscanf(f, "%d", out) == 1);
    fclose(f);
    return ok;
}

static int read_cpu_perf_metric(int cpu) {
    char path[128];
    int val = 0;
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", cpu);
    if (read_int_file(path, &val) && val > 0) return val;

    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
    if (read_int_file(path, &val) && val > 0) return val;

    return 0;
}

static double get_linux_cgroup_quota(unsigned int *ceil_out) {
    *ceil_out = 0;

    char cgroup_rel[512] = {0};
    FILE *proc_cg = fopen("/proc/self/cgroup", "r");
    if (proc_cg) {
        char line[512];
        while (fgets(line, sizeof(line), proc_cg)) {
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

bool pin_thread_to_core(unsigned int logical_idx) {
    core_count_t info = get_core_count();
    if (!info.affinity_available || logical_idx >= info.logical) return false;

    int max_cpus = 0;
    cpu_set_t *allowed = get_dynamic_affinity(&max_cpus);
    if (!allowed) return false;

    size_t setsize = CPU_ALLOC_SIZE(max_cpus);
    cpu_set_t *target = CPU_ALLOC(max_cpus);
    if (!target) {
        CPU_FREE(allowed);
        return false;
    }
    CPU_ZERO_S(setsize, target);

    unsigned int seen = 0;
    bool found = false;
    for (int cpu = 0; cpu < max_cpus; cpu++) {
        if (CPU_ISSET_S(cpu, setsize, allowed)) {
            if (seen == logical_idx) {
                CPU_SET_S(cpu, setsize, target);
                found = true;
                break;
            }
            seen++;
        }
    }

    bool ok = false;
    if (found) {
        ok = (sched_setaffinity(0, setsize, target) == 0);
    }

    CPU_FREE(target);
    CPU_FREE(allowed);
    return ok;
}

bool pin_thread_to_p_cores(void) {
    core_count_t info = get_core_count();
    if (!info.affinity_available) return false;

    int max_cpus = 0;
    cpu_set_t *allowed = get_dynamic_affinity(&max_cpus);
    if (!allowed) return false;

    size_t setsize = CPU_ALLOC_SIZE(max_cpus);
    int max_cap = 0;
    for (int cpu = 0; cpu < max_cpus; cpu++) {
        if (!CPU_ISSET_S(cpu, setsize, allowed)) continue;
        int val = read_cpu_perf_metric(cpu);
        if (val > max_cap) max_cap = val;
    }

    cpu_set_t *target = CPU_ALLOC(max_cpus);
    if (!target) {
        CPU_FREE(allowed);
        return false;
    }
    CPU_ZERO_S(setsize, target);

    int count = 0;
    for (int cpu = 0; cpu < max_cpus; cpu++) {
        if (!CPU_ISSET_S(cpu, setsize, allowed)) continue;
        int val = read_cpu_perf_metric(cpu);
        if (max_cap == 0 || val == max_cap) {
            CPU_SET_S(cpu, setsize, target);
            count++;
        }
    }

    bool ok = false;
    if (count > 0) {
        ok = (sched_setaffinity(0, setsize, target) == 0);
    }

    CPU_FREE(target);
    CPU_FREE(allowed);
    return ok;
}

/* =========================================================================
 * 3. macOS, iOS & iOS Simulator (affinity_available = false)
 * ========================================================================= */
#elif defined(__APPLE__)
#include <sys/types.h>
#include <sys/sysctl.h>
#include <unistd.h>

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

bool pin_thread_to_core(unsigned int logical_idx) {
    (void)logical_idx;
    return false;
}

bool pin_thread_to_p_cores(void) {
    return false;
}

/* =========================================================================
 * 4. FREEBSD (cpuset_getaffinity / cpuset_setaffinity)
 * ========================================================================= */
#elif defined(__FreeBSD__)
#include <sys/param.h>
#include <sys/cpuset.h>
#include <sys/sysctl.h>
#include <unistd.h>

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

bool pin_thread_to_core(unsigned int logical_idx) {
    core_count_t info = get_core_count();
    if (!info.affinity_available || logical_idx >= info.logical) return false;

    cpuset_t allowed;
    CPU_ZERO(&allowed);
    if (cpuset_getaffinity(CPU_LEVEL_WHICH, CPU_WHICH_TID, -1, sizeof(allowed), &allowed) != 0) {
        return false;
    }

    unsigned int seen = 0;
    for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
        if (CPU_ISSET(cpu, &allowed)) {
            if (seen == logical_idx) {
                cpuset_t target;
                CPU_ZERO(&target);
                CPU_SET(cpu, &target);
                return cpuset_setaffinity(CPU_LEVEL_WHICH, CPU_WHICH_TID, -1,
                                          sizeof(target), &target) == 0;
            }
            seen++;
        }
    }
    return false;
}

bool pin_thread_to_p_cores(void) {
    core_count_t info = get_core_count();
    if (!info.affinity_available) return false;

    cpuset_t allowed;
    CPU_ZERO(&allowed);
    if (cpuset_getaffinity(CPU_LEVEL_WHICH, CPU_WHICH_TID, -1, sizeof(allowed), &allowed) != 0) {
        return false;
    }
    return cpuset_setaffinity(CPU_LEVEL_WHICH, CPU_WHICH_TID, -1,
                              sizeof(allowed), &allowed) == 0;
}

/* =========================================================================
 * 5. OPENBSD (affinity_available = false)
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

bool pin_thread_to_core(unsigned int logical_idx) {
    (void)logical_idx;
    return false;
}

bool pin_thread_to_p_cores(void) {
    return false;
}

/* =========================================================================
 * 6. WEBASSEMBLY — EMSCRIPTEN (affinity_available = false)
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
    core_count_t count = {c, c, c, 0, -1.0, c, false};
    return count;
}

bool pin_thread_to_core(unsigned int logical_idx) {
    (void)logical_idx;
    return false;
}

bool pin_thread_to_p_cores(void) {
    return false;
}

/* =========================================================================
 * 7. WEBASSEMBLY — STANDALONE WASI (affinity_available = false)
 * ========================================================================= */
#elif defined(__wasi__)

core_count_t get_core_count(void) {
    core_count_t count = {1, 1, 1, 0, -1.0, 1, false};
    return count;
}

bool pin_thread_to_core(unsigned int logical_idx) {
    (void)logical_idx;
    return false;
}

bool pin_thread_to_p_cores(void) {
    return false;
}

/* =========================================================================
 * 8. GENERIC POSIX FALLBACK (affinity_available = false)
 * ========================================================================= */
#else
#include <unistd.h>

core_count_t get_core_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    unsigned int c = n > 0 ? (unsigned int)n : 1;
    core_count_t count = {c, c, c, 0, -1.0, c, false};
    return count;
}

bool pin_thread_to_core(unsigned int logical_idx) {
    (void)logical_idx;
    return false;
}

bool pin_thread_to_p_cores(void) {
    return false;
}
#endif
