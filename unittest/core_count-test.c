/**
 * @file core_count-test.c
 * @brief Self-verifying unit tests and CLI report for `core_count`.
 */

#include <stdio.h>
#include <stdlib.h>
#include "core_count.h"

#define TEST_ASSERT(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        return 1; \
    } \
} while (0)

int main(void) {
    core_count_t cores = get_core_count();

    printf("CPU affinity supported:      %s\n", cores.affinity_available ? "yes" : "no");
    printf("Logical cores:               %u\n", cores.logical);
    printf("Physical cores:              %u\n", cores.physical);
    printf("Performance cores (P-cores): %u\n", cores.p_cores);
    printf("Efficiency cores (E-cores):  %u\n", cores.e_cores);

    if (cores.cgroup_quota > 0.0) {
        printf("Linux/Android cgroup quota:  %.2f\n", cores.cgroup_quota);
    } else {
        printf("Linux/Android cgroup quota:  unlimited / N/A\n");
    }

    printf("Recommended worker threads:  %u\n", cores.recommended);

    /* 1. Verify core topology invariants */
    TEST_ASSERT(cores.logical >= 1, "logical cores must be >= 1");
    TEST_ASSERT(cores.physical >= 1, "physical cores must be >= 1");
    TEST_ASSERT(cores.physical <= cores.logical, "physical cores must be <= logical cores");
    TEST_ASSERT(cores.p_cores + cores.e_cores == cores.physical,
                "p_cores + e_cores must equal physical cores");
    TEST_ASSERT(cores.recommended >= 1, "recommended threads must be >= 1");
    TEST_ASSERT(cores.recommended <= cores.logical,
                "recommended threads must be <= logical cores");

    /* 2. Verify thread pinning helpers guarded by affinity_available */
    TEST_ASSERT(!pin_thread_to_core(999999U),
                "pin_thread_to_core with out-of-range index must fail");

    if (cores.affinity_available) {
        bool p_ok = pin_thread_to_p_cores();
        TEST_ASSERT(p_ok, "pin_thread_to_p_cores must succeed when affinity_available is true");

        core_count_t after_p = get_core_count();
        TEST_ASSERT(after_p.e_cores == 0, "after pinning to P-cores, active e_cores must be 0");
        TEST_ASSERT(after_p.physical >= 1, "after pinning to P-cores, physical must be >= 1");

        bool pin0 = pin_thread_to_core(0);
        TEST_ASSERT(pin0, "pin_thread_to_core(0) must succeed when affinity_available is true");

        core_count_t after_0 = get_core_count();
        TEST_ASSERT(after_0.logical == 1, "after pin_thread_to_core(0), logical must be 1");
        TEST_ASSERT(after_0.physical == 1, "after pin_thread_to_core(0), physical must be 1");
    } else {
        TEST_ASSERT(!pin_thread_to_core(0),
                    "pin_thread_to_core must return false when affinity_available is false");
        TEST_ASSERT(!pin_thread_to_p_cores(),
                    "pin_thread_to_p_cores must return false when affinity_available is false");
    }

    printf("All unit test assertions passed.\n");
    return 0;
}

