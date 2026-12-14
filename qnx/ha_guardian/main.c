#include "safereflex.h"
#include "rt_utils.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

typedef struct {
    const char *name;
    const char *bin_path;
    const char *wait_dev;
    int32_t     prio;
    pid_t       pid;
    uint32_t    alive;
    uint32_t    respawns;
    uint32_t    last_recovery_us;
} managed_proc_t;

typedef struct {
    pthread_mutex_t lock;
    managed_proc_t  procs[4]; /* 0=sensor_rm, 1=actuator_rm, 2=reflex_core, 3=ai_planner */
    uint64_t        boot_ms;
    char            bin_dir[256];
} guardian_state_t;

static guardian_state_t g_guard;
static int g_chid = -1;
static int g_pulse_coid = -1;

static int wait_for_path(const char *path, int timeout_ms) {
    if (!path) return 0;
    for (int i = 0; i < timeout_ms; ++i) {
        struct stat st;
        if (stat(path, &st) == 0) {
            return 0;
        }
        usleep(1000);
    }
    return -1;
}

static pid_t spawn_service(const char *dir, const char *bin_name) {
    char fullpath[512];
    snprintf(fullpath, sizeof(fullpath), "%s/%s", dir, bin_name);
    char *argv[] = { (char *)bin_name, NULL };
    pid_t pid = -1;
    int rc = posix_spawn(&pid, fullpath, NULL, NULL, argv, environ);
    if (rc != 0) {
        fprintf(stderr, "[ha_guardian] posix_spawn(%s) failed: %s\n",
                fullpath, strerror(rc));
        return -1;
    }
    return pid;
}

static void check_and_recover_children(void) {
    int status = 0;
    pid_t dead_pid;
    while ((dead_pid = waitpid(-1, &status, WNOHANG)) > 0) {
        uint64_t t0 = ClockCycles();
        int idx = -1;
        char dir_copy[256];

        pthread_mutex_lock(&g_guard.lock);
        snprintf(dir_copy, sizeof(dir_copy), "%s", g_guard.bin_dir);
        for (int i = 0; i < 4; ++i) {
            if (g_guard.procs[i].pid == dead_pid) {
                idx = i;
                g_guard.procs[i].alive = 0;
                break;
            }
        }
        pthread_mutex_unlock(&g_guard.lock);

        if (idx >= 0) {
            const char *name = g_guard.procs[idx].name;
            const char *bin_name = g_guard.procs[idx].bin_path;
            const char *wait_dev = g_guard.procs[idx].wait_dev;

            pid_t new_pid = spawn_service(dir_copy, bin_name);
            if (new_pid > 0 && wait_dev != NULL) {
                wait_for_path(wait_dev, 200);
            }
            uint64_t t1 = ClockCycles();
            uint32_t rec_us = sr_cycles_to_us(t1 - t0);

            pthread_mutex_lock(&g_guard.lock);
            g_guard.procs[idx].pid = new_pid;
            g_guard.procs[idx].alive = (new_pid > 0) ? 1u : 0u;
            g_guard.procs[idx].respawns++;
            g_guard.procs[idx].last_recovery_us = rec_us;
            pthread_mutex_unlock(&g_guard.lock);

            printf("[ha_guardian] RECOVERED %s: dead_pid=%d -> new_pid=%d in %u us\n",
                   name, dead_pid, new_pid, rec_us);
            fflush(stdout);
        }
    }
}

static void sigchld_handler(int signo) {
    (void)signo;
    if (g_pulse_coid >= 0) {
        MsgSendPulse(g_pulse_coid, 60, SR_PULSE_PROC_DEATH, 0);
    }
}

int main(int argc, char **argv) {
    memset(&g_guard, 0, sizeof(g_guard));
    pthread_mutex_init(&g_guard.lock, NULL);
    g_guard.boot_ms = sr_now_ms();

    if (argc > 1) {
        snprintf(g_guard.bin_dir, sizeof(g_guard.bin_dir), "%s", argv[1]);
    } else {
        snprintf(g_guard.bin_dir, sizeof(g_guard.bin_dir), "/data/home/qnxuser/safereflex");
    }

    sr_set_thread_sched(SCHED_FIFO, 60);

    g_guard.procs[0] = (managed_proc_t){ "sensor_rm",   "sensor_rm",   SR_DEV_FORCE, 45, -1, 0, 0, 0 };
    g_guard.procs[1] = (managed_proc_t){ "actuator_rm", "actuator_rm", SR_DEV_SERVO, 46, -1, 0, 0, 0 };
    g_guard.procs[2] = (managed_proc_t){ "reflex_core", "reflex_core", NULL,         55, -1, 0, 0, 0 };
    g_guard.procs[3] = (managed_proc_t){ "ai_planner",  "ai_planner",  NULL,         10, -1, 0, 0, 0 };

    name_attach_t *attach = name_attach(NULL, SR_SVC_GUARDIAN, 0);
    if (!attach) {
        perror("ha_guardian: name_attach");
        return EXIT_FAILURE;
    }
    g_chid = attach->chid;
    g_pulse_coid = ConnectAttach(0, 0, g_chid, _NTO_SIDE_CHANNEL, 0);

    /* Hook both SIGCHLD and QNX PROCMGR_EVENT_PROCESS_DEATH for <1ms death wakeup */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigchld_handler;
    sigaction(SIGCHLD, &sa, NULL);

    struct sigevent death_ev;
    SIGEV_PULSE_INIT(&death_ev, g_pulse_coid, 60, SR_PULSE_PROC_DEATH, 0);
    procmgr_event_notify(PROCMGR_EVENT_PROCESS_DEATH, &death_ev);

    /* Fallback 20ms heartbeat pulse so nothing can stall recovery */
    struct sigevent hb_ev;
    SIGEV_PULSE_INIT(&hb_ev, g_pulse_coid, 50, SR_PULSE_HEARTBEAT, 0);
    timer_t hb_timer;
    timer_create(CLOCK_MONOTONIC, &hb_ev, &hb_timer);
    struct itimerspec its = { {0, 20000000L}, {0, 20000000L} };
    timer_settime(hb_timer, 0, &its, NULL);

    /* Boot ordered pipeline */
    for (int i = 0; i < 4; ++i) {
        pid_t p = spawn_service(g_guard.bin_dir, g_guard.procs[i].bin_path);
        g_guard.procs[i].pid = p;
        g_guard.procs[i].alive = (p > 0) ? 1u : 0u;
        if (g_guard.procs[i].wait_dev) {
            wait_for_path(g_guard.procs[i].wait_dev, 500);
        } else {
            usleep(30000);
        }
        printf("[ha_guardian] spawned %-12s PID=%d prio=%d\n",
               g_guard.procs[i].name, p, g_guard.procs[i].prio);
    }
    fflush(stdout);

    union {
        struct _pulse  pulse;
        sr_msg_hdr_t   hdr;
        sr_crash_req_t crash;
    } msg;

    while (1) {
        rcvid_t rcvid = MsgReceive(g_chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            if (errno == EINTR) {
                check_and_recover_children();
                continue;
            }
            perror("ha_guardian: MsgReceive");
            break;
        }
        if (rcvid == 0) {
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            } else if (msg.pulse.code == SR_PULSE_PROC_DEATH ||
                       msg.pulse.code == SR_PULSE_HEARTBEAT) {
                check_and_recover_children();
            }
            continue;
        }

        switch (msg.hdr.type) {
            case SR_MSG_GUARDIAN_STATUS: {
                sr_guardian_status_t out;
                memset(&out, 0, sizeof(out));
                out.hdr.type = SR_MSG_GUARDIAN_STATUS;
                pthread_mutex_lock(&g_guard.lock);
                out.sensor_rm = (sr_proc_info_t){
                    g_guard.procs[0].pid, g_guard.procs[0].alive,
                    g_guard.procs[0].respawns, g_guard.procs[0].last_recovery_us,
                    g_guard.procs[0].prio
                };
                out.actuator_rm = (sr_proc_info_t){
                    g_guard.procs[1].pid, g_guard.procs[1].alive,
                    g_guard.procs[1].respawns, g_guard.procs[1].last_recovery_us,
                    g_guard.procs[1].prio
                };
                out.reflex_core = (sr_proc_info_t){
                    g_guard.procs[2].pid, g_guard.procs[2].alive,
                    g_guard.procs[2].respawns, g_guard.procs[2].last_recovery_us,
                    g_guard.procs[2].prio
                };
                out.ai_planner = (sr_proc_info_t){
                    g_guard.procs[3].pid, g_guard.procs[3].alive,
                    g_guard.procs[3].respawns, g_guard.procs[3].last_recovery_us,
                    g_guard.procs[3].prio
                };
                out.uptime_ms = sr_now_ms() - g_guard.boot_ms;
                pthread_mutex_unlock(&g_guard.lock);
                MsgReply(rcvid, EOK, &out, sizeof(out));
                break;
            }
            case SR_MSG_INJECT_CRASH: {
                int idx = -1;
                if (msg.crash.target == SR_TARGET_SENSOR_RM) idx = 0;
                else if (msg.crash.target == SR_TARGET_AI_PLANNER) idx = 3;
                else if (msg.crash.target == SR_TARGET_ACTUATOR_RM) idx = 1;

                if (idx >= 0) {
                    pthread_mutex_lock(&g_guard.lock);
                    pid_t target_pid = g_guard.procs[idx].pid;
                    const char *tname = g_guard.procs[idx].name;
                    pthread_mutex_unlock(&g_guard.lock);

                    if (target_pid > 0) {
                        printf("[ha_guardian] INJECTING SIGKILL on %s (PID=%d)\n", tname, target_pid);
                        fflush(stdout);
                        kill(target_pid, SIGKILL);
                    }
                    MsgReply(rcvid, EOK, NULL, 0);
                } else {
                    MsgError(rcvid, EINVAL);
                }
                break;
            }
            default:
                MsgError(rcvid, ENOSYS);
                break;
        }
    }

    name_detach(attach, 0);
    return EXIT_SUCCESS;
}
