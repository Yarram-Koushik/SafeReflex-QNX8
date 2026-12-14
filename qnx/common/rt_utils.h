#ifndef RT_UTILS_H
#define RT_UTILS_H

#include <stdint.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

#ifdef __cplusplus
extern "C" {
#endif

uint64_t sr_cycles_per_sec(void);
uint64_t sr_cycles_to_ns(uint64_t cycles);
uint32_t sr_cycles_to_us(uint64_t cycles);
uint64_t sr_now_ms(void);

/* Configure current thread scheduling policy & priority */
int sr_set_thread_sched(int policy, int priority);

/* Drop privileged process abilities for least-privilege isolation */
int sr_drop_untrusted_abilities(void);

#ifdef __cplusplus
}
#endif

#endif /* RT_UTILS_H */
