#include "rt_utils.h"
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#include <sys/procmgr.h>

static uint64_t g_cycles_per_sec = 0;

uint64_t sr_cycles_per_sec(void) {
    if (g_cycles_per_sec == 0) {
        g_cycles_per_sec = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
        if (g_cycles_per_sec == 0) {
            g_cycles_per_sec = 1000000000ULL;
        }
    }
    return g_cycles_per_sec;
}

uint64_t sr_cycles_to_ns(uint64_t cycles) {
    uint64_t cps = sr_cycles_per_sec();
    /* Avoid 64-bit overflow for intervals up to several seconds */
    return (cycles / cps) * 1000000000ULL +
           ((cycles % cps) * 1000000000ULL) / cps;
}

uint32_t sr_cycles_to_us(uint64_t cycles) {
    uint64_t cps = sr_cycles_per_sec();
    uint64_t us = (cycles / cps) * 1000000ULL +
                  ((cycles % cps) * 1000000ULL) / cps;
    return (uint32_t)us;
}

uint64_t sr_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

int sr_set_thread_sched(int policy, int priority) {
    struct sched_param sp;
    sp.sched_priority = priority;
    return pthread_setschedparam(pthread_self(), policy, &sp);
}

int sr_drop_untrusted_abilities(void) {
    /*
     * QNX 8.0 least-privilege isolation:
     * Explicitly deny high-privilege microkernel abilities for the
     * untrusted AI / telemetry workload while preserving standard IPC.
     */
    return procmgr_ability(
        0,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_SPAWN,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_FORK,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_REBOOT,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_INTERRUPT,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_IO,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_MEM_PHYS,
        PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_PRIORITY,
        PROCMGR_AID_EOL
    );
}
