#include "safereflex.h"
#include "rt_utils.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <unistd.h>

static volatile int g_storm_active = 0;
static volatile int g_running = 1;

static void *storm_worker(void *arg) {
    (void)arg;
    /* Normal SCHED_OTHER priority so QNX SCHED_FIFO reflex_core preempts cleanly */
    sr_set_thread_sched(SCHED_OTHER, 10);
    volatile uint32_t acc = 0x12345678u;
    while (g_running) {
        if (g_storm_active) {
            /* Fast integer compute keeps QNX ready queue busy without stalling QEMU FPU */
            for (int i = 0; i < 4000; ++i) {
                acc = acc * 1664525u + 1013904223u;
                acc ^= (acc >> 13);
            }
        } else {
            usleep(25000);
        }
    }
    return NULL;
}

static void *ctrl_listener(void *arg) {
    (void)arg;
    name_attach_t *attach = name_attach(NULL, SR_SVC_AI, 0);
    if (!attach) {
        perror("ai_planner: name_attach");
        return NULL;
    }

    union {
        struct _pulse pulse;
        sr_cmd_msg_t  cmd;
    } msg;

    while (g_running) {
        rcvid_t rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            break;
        }
        if (rcvid == 0) {
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            }
            continue;
        }
        if (msg.cmd.hdr.type == SR_MSG_AI_CTRL && msg.cmd.cmd_type == SR_CMD_AI_STORM) {
            g_storm_active = msg.cmd.arg_u32 ? 1 : 0;
            MsgReply(rcvid, EOK, NULL, 0);
        } else {
            MsgError(rcvid, ENOSYS);
        }
    }
    name_detach(attach, 0);
    return NULL;
}

int main(void) {
    /*
     * QNX 8.0 privilege isolation: drop dangerous root abilities before
     * running untrusted/complex AI inference & stress workloads.
     */
    if (sr_drop_untrusted_abilities() != 0) {
        perror("ai_planner: procmgr_ability warning");
    }

    sr_set_thread_sched(SCHED_OTHER, 10);

    /* Spawn 4 background inference/storm worker threads to saturate SMP cores at prio 10 */
    pthread_t ctrl_tid;
    pthread_t workers[4];
    pthread_create(&ctrl_tid, NULL, ctrl_listener, NULL);
    for (int i = 0; i < 4; ++i) {
        pthread_create(&workers[i], NULL, storm_worker, NULL);
    }

    printf("[ai_planner] PID=%d started (least-privilege isolated, prio=10)\n", getpid());
    fflush(stdout);

    int reflex_coid = -1;
    float prev_force = 0.25f;
    float kalman_force = 0.25f;

    while (g_running) {
        if (reflex_coid < 0) {
            reflex_coid = name_open(SR_SVC_REFLEX, 0);
            if (reflex_coid < 0) {
                usleep(100000);
                continue;
            }
        }

        uint64_t t0 = ClockCycles();

        /* Query current telemetry from reflex_core via native QNX MsgSend */
        sr_msg_hdr_t req = { SR_MSG_GET_TELEMETRY, 0 };
        sr_telemetry_t tel;
        if (MsgSend(reflex_coid, &req, sizeof(req), &tel, sizeof(tel)) == -1) {
            name_close(reflex_coid);
            reflex_coid = -1;
            usleep(100000);
            continue;
        }

        /* Lightweight predictive Kalman + velocity-to-obstacle risk estimator */
        float d_force = tel.force_n - prev_force;
        prev_force = tel.force_n;
        kalman_force = 0.65f * kalman_force + 0.35f * (tel.force_n + d_force * 2.5f);

        float prox_risk = 0.0f;
        if (tel.obstacle_active && tel.proximity_mm >= 0.0f) {
            float norm = (32.0f - tel.proximity_mm) / 24.0f;
            if (norm > 0.0f) prox_risk = norm;
        }
        float force_risk = kalman_force / SR_FORCE_LIMIT_N;
        float risk = 0.55f * prox_risk + 0.45f * force_risk;
        if (risk < 0.0f) risk = 0.0f;
        if (risk > 1.0f) risk = 1.0f;

        /* Simulate variable AI inference compute time (higher during CPU storm) */
        if (g_storm_active) {
            volatile uint32_t x = 0xCAFEBABEu;
            for (int k = 0; k < 25000; ++k) {
                x = x * 1664525u + 1013904223u;
            }
        }

        uint64_t t1 = ClockCycles();
        uint32_t ai_us = sr_cycles_to_us(t1 - t0);

        sr_ai_advisory_t adv;
        memset(&adv, 0, sizeof(adv));
        adv.hdr.type = SR_MSG_AI_ADVISORY;
        adv.target_x = tel.target_x;
        adv.target_y = tel.target_y;
        adv.risk_score = risk;
        adv.predicted_force_n = kalman_force;
        adv.storm_active = (uint32_t)g_storm_active;
        adv.ai_cycles_us = ai_us;

        if (MsgSend(reflex_coid, &adv, sizeof(adv), NULL, 0) == -1) {
            name_close(reflex_coid);
            reflex_coid = -1;
            continue;
        }
        if (risk > 0.78f) {
            MsgSendPulse(reflex_coid, 12, SR_PULSE_AI_ALERT, (long)(risk * 100.0f));
        }

        usleep(33000); /* ~30 Hz AI loop */
    }

    return EXIT_SUCCESS;
}
