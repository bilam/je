/**
 * @file core_count-test.c
 * @brief Command-line demonstration and unit test runner for `core_count`.
 */

#include <stdio.h>
#include "core_count.h"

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
    return 0;
}
