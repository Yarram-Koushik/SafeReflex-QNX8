#include "safereflex.h"
#include "rt_utils.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <time.h>
#include <unistd.h>

#define ARM_L1_MM 120.0f
#define ARM_L2_MM 100.0f
#define RING_SAMPLES 256

typedef struct {
    pthread_mutex_t lock;
    sr_telemetry_t  snap;

    /* Shared control state modified by IPC server thread */
    uint32_t        rt_requested;
    uint32_t        auto_patrol;
    float           manual_target_x;
    float           manual_target_y;
    uint32_t        obstacle_active;
    float           obstacle_x;
    float           obstacle_y;
    float           obstacle_r;
    float           extra_force_n;
    uint32_t        reset_stats_req;

    /* AI advisory input */
    sr_ai_advisory_t ai;
    uint32_t         ai_alerts;

    /* Ring buffer for rolling p50/p99 jitter */
    uint32_t        jitter_ring[RING_SAMPLES];
    uint32_t        jitter_ring_idx;
    uint32_t        jitter_ring_count;
} reflex_shared_t;

static reflex_shared_t g_shared;
static int g_rt_chid = -1;

static int cmp_u32(const void *a, const void *b) {
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    return (va > vb) - (va < vb);
}

static void inverse_kinematics(float tx, float ty, float *t1, float *t2) {
    float r = sqrtf(tx * tx + ty * ty);
    float r_min = fabsf(ARM_L1_MM - ARM_L2_MM) + 12.0f;
    float r_max = (ARM_L1_MM + ARM_L2_MM) - 10.0f;
    if (r < r_min && r > 0.001f) {
        tx = tx * (r_min / r);
        ty = ty * (r_min / r);
        r = r_min;
    } else if (r > r_max && r > 0.001f) {
        tx = tx * (r_max / r);
        ty = ty * (r_max / r);
        r = r_max;
    }
    float cos_t2 = (tx * tx + ty * ty - ARM_L1_MM * ARM_L1_MM - ARM_L2_MM * ARM_L2_MM) /
                   (2.0f * ARM_L1_MM * ARM_L2_MM);
    if (cos_t2 > 1.0f) cos_t2 = 1.0f;
    if (cos_t2 < -1.0f) cos_t2 = -1.0f;
    float q2 = acosf(cos_t2); /* elbow-down configuration */
    float k1 = ARM_L1_MM + ARM_L2_MM * cosf(q2);
    float k2 = ARM_L2_MM * sinf(q2);
    float q1 = atan2f(ty, tx) - atan2f(k2, k1);
    *t1 = q1;
    *t2 = q2;
}

static int jitter_bin_index(uint32_t jitter_us) {
    /* Bins: <25, <50, <100, <150, <250, <500, <1000, <2000, <5000, <10000, <20000, >=20000 */
    static const uint32_t edges[SR_JITTER_BINS - 1] = {
        25, 50, 100, 150, 250, 500, 1000, 2000, 5000, 10000, 20000
    };
    for (int i = 0; i < SR_JITTER_BINS - 1; ++i) {
        if (jitter_us < edges[i]) return i;
    }
    return SR_JITTER_BINS - 1;
}

static void *rt_safety_thread(void *arg) {
    (void)arg;
    uint32_t cur_rt = 1;
    sr_set_thread_sched(SCHED_FIFO, 55);

    g_rt_chid = ChannelCreate(0);
    if (g_rt_chid == -1) {
        perror("reflex_core: ChannelCreate");
        return NULL;
    }

    int self_coid = ConnectAttach(0, 0, g_rt_chid, _NTO_SIDE_CHANNEL, 0);
    if (self_coid == -1) {
        perror("reflex_core: ConnectAttach");
        return NULL;
    }

    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, self_coid, 55, SR_PULSE_RT_TICK, 0);

    timer_t timer_id;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer_id) == -1) {
        perror("reflex_core: timer_create");
        return NULL;
    }

    struct itimerspec its;
    its.it_value.tv_sec = 0;
    its.it_value.tv_nsec = SR_LOOP_PERIOD_US * 1000L;
    its.it_interval.tv_sec = 0;
    its.it_interval.tv_nsec = SR_LOOP_PERIOD_US * 1000L;
    timer_settime(timer_id, 0, &its, NULL);

    int force_fd = -1;
    int servo_fd = -1;
    uint64_t boot_ms = sr_now_ms();
    struct timespec prev_ts = {0, 0};
    uint64_t total_cycles = 0;
    uint64_t missed_deadlines = 0;
    uint64_t safe_overrides = 0;
    uint64_t pulse_count = 0;
    uint64_t ipc_msg_count = 0;
    uint32_t max_jitter_us = 0;
    uint32_t hist[SR_JITTER_BINS] = {0};

    float last_tip_x = 120.0f;
    float last_tip_y = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float patrol_phase = 0.0f;
    uint64_t last_sensor_retry_ms = 0;

    struct _pulse pulse;
    while (1) {
        rcvid_t rcvid = MsgReceive(g_rt_chid, &pulse, sizeof(pulse), NULL);
        if (rcvid != 0) {
            /* Unexpected non-pulse message */
            if (rcvid > 0) MsgError(rcvid, ENOSYS);
            continue;
        }
        if (pulse.code == SR_PULSE_AI_ALERT) {
            pulse_count++;
            pthread_mutex_lock(&g_shared.lock);
            g_shared.ai_alerts++;
            pthread_mutex_unlock(&g_shared.lock);
            continue;
        }
        if (pulse.code != SR_PULSE_RT_TICK) {
            continue;
        }

        pulse_count++;
        uint64_t tick_start = ClockCycles();
        struct timespec now_ts;
        clock_gettime(CLOCK_MONOTONIC, &now_ts);

        /* Snapshot control state */
        pthread_mutex_lock(&g_shared.lock);
        uint32_t req_rt = g_shared.rt_requested;
        uint32_t auto_patrol = g_shared.auto_patrol;
        float target_x = g_shared.manual_target_x;
        float target_y = g_shared.manual_target_y;
        uint32_t obs_active = g_shared.obstacle_active;
        float obs_x = g_shared.obstacle_x;
        float obs_y = g_shared.obstacle_y;
        float obs_r = g_shared.obstacle_r;
        float extra_force = g_shared.extra_force_n;
        uint32_t do_reset = g_shared.reset_stats_req;
        g_shared.reset_stats_req = 0;
        sr_ai_advisory_t ai_in = g_shared.ai;
        uint32_t ai_alerts = g_shared.ai_alerts;
        pthread_mutex_unlock(&g_shared.lock);

        if (do_reset) {
            total_cycles = 0;
            missed_deadlines = 0;
            safe_overrides = 0;
            ipc_msg_count = 0;
            pulse_count = 1;
            max_jitter_us = 0;
            prev_ts.tv_sec = 0;
            prev_ts.tv_nsec = 0;
            memset(hist, 0, sizeof(hist));
            ai_alerts = 0;
            pthread_mutex_lock(&g_shared.lock);
            g_shared.ai_alerts = 0;
            g_shared.jitter_ring_idx = 0;
            g_shared.jitter_ring_count = 0;
            pthread_mutex_unlock(&g_shared.lock);
        }

        uint32_t jitter_us = 0;
        if (prev_ts.tv_sec != 0 || prev_ts.tv_nsec != 0) {
            int64_t dns = (int64_t)(now_ts.tv_sec - prev_ts.tv_sec) * 1000000000LL +
                          (int64_t)(now_ts.tv_nsec - prev_ts.tv_nsec);
            uint32_t delta_us = (dns > 0) ? (uint32_t)(dns / 1000LL) : 0u;
            jitter_us = (delta_us > SR_LOOP_PERIOD_US)
                            ? (delta_us - SR_LOOP_PERIOD_US)
                            : (SR_LOOP_PERIOD_US - delta_us);
        }
        prev_ts = now_ts;
        total_cycles++;

        /* Live A/B RT scheduling switch (updates both thread & pulse priority) */
        if (req_rt != cur_rt) {
            cur_rt = req_rt;
            int new_prio = cur_rt ? 55 : 10;
            sr_set_thread_sched(cur_rt ? SCHED_FIFO : SCHED_OTHER, new_prio);
            timer_delete(timer_id);
            SIGEV_PULSE_INIT(&ev, self_coid, new_prio, SR_PULSE_RT_TICK, 0);
            if (timer_create(CLOCK_MONOTONIC, &ev, &timer_id) == 0) {
                timer_settime(timer_id, 0, &its, NULL);
            }
        }

        /* Auto-patrol figure-8 surgical path near obstacle boundary */
        if (auto_patrol) {
            patrol_phase += 0.018f;
            target_x = 138.0f + 42.0f * cosf(patrol_phase);
            target_y = 18.0f + 46.0f * sinf(patrol_phase * 2.0f) * 0.65f;
        }

        /* Lazy open / auto-reconnect to /dev/sr_servo and /dev/sr_force */
        uint64_t now_ms = sr_now_ms();
        if (servo_fd < 0) {
            servo_fd = open(SR_DEV_SERVO, O_RDWR);
        }
        if (force_fd < 0 && (now_ms - last_sensor_retry_ms >= 2)) {
            last_sensor_retry_ms = now_ms;
            force_fd = open(SR_DEV_FORCE, O_RDWR);
        }

        /* Step & read /dev/sr_force via QNX Resource Manager IPC */
        sr_sensor_frame_t sensor;
        memset(&sensor, 0, sizeof(sensor));
        int sensor_ok = 0;
        if (force_fd >= 0) {
            sr_scene_input_t scene;
            scene.tip_x = last_tip_x;
            scene.tip_y = last_tip_y;
            scene.vx = vx;
            scene.vy = vy;
            scene.obstacle_active = obs_active;
            scene.obstacle_x = obs_x;
            scene.obstacle_y = obs_y;
            scene.obstacle_r = obs_r;
            scene.extra_force_n = extra_force;

            if (devctl(force_fd, DCMD_SR_STEP_SCENE, &scene, sizeof(scene), NULL) == 0 &&
                devctl(force_fd, DCMD_SR_GET_SENSOR, &sensor, sizeof(sensor), NULL) == 0) {
                sensor_ok = 1;
                ipc_msg_count += 2;
            } else {
                /* sensor_rm crashed or died — isolate fault immediately! */
                close(force_fd);
                force_fd = -1;
            }
        }

        /* Deterministic safety law */
        sr_safety_mode_t mode = SR_MODE_AUTONOMOUS;
        uint32_t override = 0;
        float cmd_x = target_x;
        float cmd_y = target_y;
        float vel_scale = 1.0f;

        if (!sensor_ok) {
            mode = SR_MODE_SAFE_HOLD;
            override = 1;
            safe_overrides++;
            vel_scale = 0.0f;
        } else if (sensor.force_n >= SR_FORCE_LIMIT_N ||
                   (obs_active && sensor.proximity_mm < SR_SAFE_PROX_MM)) {
            mode = (sensor.force_n >= SR_FORCE_LIMIT_N) ? SR_MODE_RETRACT : SR_MODE_FORCE_CLAMP;
            override = 1;
            safe_overrides++;

            /* Compute instant safe retract vector away from obstacle center */
            float dx = last_tip_x - obs_x;
            float dy = last_tip_y - obs_y;
            float d = sqrtf(dx * dx + dy * dy);
            if (d < 0.001f) { dx = -1.0f; dy = 0.0f; d = 1.0f; }
            float safe_rad = obs_r + SR_SAFE_PROX_MM + 10.0f;
            cmd_x = obs_x + (dx / d) * safe_rad;
            cmd_y = obs_y + (dy / d) * safe_rad;
            vel_scale = 1.65f;
        } else if (ai_in.risk_score > 0.72f) {
            /* Proactive AI advisory damping before hitting hard force wall */
            vel_scale = 0.45f;
        }

        float cmd_t1 = 0.0f, cmd_t2 = 0.0f;
        inverse_kinematics(cmd_x, cmd_y, &cmd_t1, &cmd_t2);

        sr_servo_state_t servo_state;
        memset(&servo_state, 0, sizeof(servo_state));
        int servo_ok = 0;
        if (servo_fd >= 0) {
            sr_servo_cmd_t scmd;
            scmd.seq = total_cycles;
            scmd.cmd_theta1 = cmd_t1;
            scmd.cmd_theta2 = cmd_t2;
            scmd.cmd_vel_scale = vel_scale;
            scmd.safety_override = override;
            scmd.mode = (uint32_t)mode;

            if (devctl(servo_fd, DCMD_SR_CMD_SERVO, &scmd, sizeof(scmd), NULL) == 0 &&
                devctl(servo_fd, DCMD_SR_GET_SERVO, &servo_state, sizeof(servo_state), NULL) == 0) {
                servo_ok = 1;
                ipc_msg_count += 2;
                vx = (servo_state.tip_x - last_tip_x) * 100.0f;
                vy = (servo_state.tip_y - last_tip_y) * 100.0f;
                last_tip_x = servo_state.tip_x;
                last_tip_y = servo_state.tip_y;
            } else {
                close(servo_fd);
                servo_fd = -1;
            }
        }

        uint64_t tick_end = ClockCycles();
        uint32_t exec_us = sr_cycles_to_us(tick_end - tick_start);

        if (jitter_us > SR_JITTER_DEADLINE_US || exec_us > SR_LOOP_PERIOD_US) {
            missed_deadlines++;
        }
        if (jitter_us > max_jitter_us) {
            max_jitter_us = jitter_us;
        }
        hist[jitter_bin_index(jitter_us)]++;

        /* Update shared snapshot cleanly */
        pthread_mutex_lock(&g_shared.lock);
        g_shared.jitter_ring[g_shared.jitter_ring_idx] = jitter_us;
        g_shared.jitter_ring_idx = (g_shared.jitter_ring_idx + 1) % RING_SAMPLES;
        if (g_shared.jitter_ring_count < RING_SAMPLES) {
            g_shared.jitter_ring_count++;
        }

        uint32_t p50 = jitter_us, p99 = max_jitter_us;
        if (g_shared.jitter_ring_count > 8) {
            uint32_t tmp[RING_SAMPLES];
            uint32_t cnt = g_shared.jitter_ring_count;
            memcpy(tmp, g_shared.jitter_ring, cnt * sizeof(uint32_t));
            qsort(tmp, cnt, sizeof(uint32_t), cmp_u32);
            p50 = tmp[cnt / 2];
            p99 = tmp[(cnt * 99) / 100];
        }

        sr_telemetry_t *s = &g_shared.snap;
        s->seq = total_cycles;
        s->uptime_ms = now_ms - boot_ms;
        s->total_cycles = total_cycles;
        s->missed_deadlines = missed_deadlines;
        s->safe_overrides = safe_overrides;
        s->last_jitter_us = jitter_us;
        s->last_exec_us = exec_us;
        s->p50_jitter_us = p50;
        s->p99_jitter_us = p99;
        s->max_jitter_us = max_jitter_us;
        memcpy(s->jitter_hist, hist, sizeof(hist));
        s->rt_enabled = cur_rt;
        s->reflex_prio = cur_rt ? 55 : 10;
        s->sensor_connected = (uint32_t)sensor_ok;
        s->actuator_connected = (uint32_t)servo_ok;
        s->safety_mode = (uint32_t)mode;
        s->theta1 = servo_state.theta1;
        s->theta2 = servo_state.theta2;
        s->tip_x = last_tip_x;
        s->tip_y = last_tip_y;
        s->target_x = target_x;
        s->target_y = target_y;
        s->force_n = sensor_ok ? sensor.force_n : 0.0f;
        s->extra_force_n = extra_force;
        s->proximity_mm = sensor_ok ? sensor.proximity_mm : -1.0f;
        s->obstacle_x = obs_x;
        s->obstacle_y = obs_y;
        s->obstacle_r = obs_r;
        s->obstacle_active = obs_active;
        s->auto_patrol = auto_patrol;
        s->ai_risk_score = ai_in.risk_score;
        s->ai_pred_force_n = ai_in.predicted_force_n;
        s->ai_cycles_us = ai_in.ai_cycles_us;
        s->ai_storm_active = ai_in.storm_active;
        s->ai_alerts = ai_alerts;
        s->ipc_msg_count = ipc_msg_count;
        s->pulse_count = pulse_count;
        pthread_mutex_unlock(&g_shared.lock);
    }

    return NULL;
}

int main(void) {
    memset(&g_shared, 0, sizeof(g_shared));
    pthread_mutex_init(&g_shared.lock, NULL);
    g_shared.rt_requested = 1;
    g_shared.auto_patrol = 1;
    g_shared.manual_target_x = 135.0f;
    g_shared.manual_target_y = 10.0f;
    g_shared.obstacle_active = 1;
    g_shared.obstacle_x = 140.0f;
    g_shared.obstacle_y = 22.0f;
    g_shared.obstacle_r = 22.0f;

    name_attach_t *attach = name_attach(NULL, SR_SVC_REFLEX, 0);
    if (!attach) {
        perror("reflex_core: name_attach");
        return EXIT_FAILURE;
    }

    /* Keep IPC snapshot server responsive so telemetry stays live during A/B stress tests */
    sr_set_thread_sched(SCHED_FIFO, 20);

    pthread_t rt_tid;
    if (pthread_create(&rt_tid, NULL, rt_safety_thread, NULL) != 0) {
        perror("reflex_core: pthread_create");
        name_detach(attach, 0);
        return EXIT_FAILURE;
    }

    printf("[reflex_core] PID=%d attached '%s' (RT 1kHz loop prio=55)\n",
           getpid(), SR_SVC_REFLEX);
    fflush(stdout);

    union {
        struct _pulse    pulse;
        sr_msg_hdr_t     hdr;
        sr_cmd_msg_t     cmd;
        sr_ai_advisory_t ai;
    } msg;

    while (1) {
        rcvid_t rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            perror("reflex_core: MsgReceive");
            break;
        }
        if (rcvid == 0) {
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            } else if (msg.pulse.code == SR_PULSE_AI_ALERT && g_rt_chid >= 0) {
                /* Forward AI alert pulse to RT channel */
                pthread_mutex_lock(&g_shared.lock);
                g_shared.ai_alerts++;
                pthread_mutex_unlock(&g_shared.lock);
            }
            continue;
        }

        switch (msg.hdr.type) {
            case SR_MSG_GET_TELEMETRY: {
                sr_telemetry_t snap;
                pthread_mutex_lock(&g_shared.lock);
                snap = g_shared.snap;
                pthread_mutex_unlock(&g_shared.lock);
                MsgReply(rcvid, EOK, &snap, sizeof(snap));
                break;
            }
            case SR_MSG_AI_ADVISORY: {
                pthread_mutex_lock(&g_shared.lock);
                g_shared.ai = msg.ai;
                pthread_mutex_unlock(&g_shared.lock);
                MsgReply(rcvid, EOK, NULL, 0);
                break;
            }
            case SR_MSG_SET_CMD: {
                pthread_mutex_lock(&g_shared.lock);
                switch (msg.cmd.cmd_type) {
                    case SR_CMD_SET_RT_MODE:
                        g_shared.rt_requested = msg.cmd.arg_u32 ? 1u : 0u;
                        break;
                    case SR_CMD_SET_TARGET:
                        g_shared.auto_patrol = 0;
                        g_shared.manual_target_x = msg.cmd.arg_f1;
                        g_shared.manual_target_y = msg.cmd.arg_f2;
                        break;
                    case SR_CMD_SET_OBSTACLE:
                        g_shared.obstacle_active = msg.cmd.arg_u32 ? 1u : 0u;
                        if (msg.cmd.arg_f3 > 1.0f) {
                            g_shared.obstacle_x = msg.cmd.arg_f1;
                            g_shared.obstacle_y = msg.cmd.arg_f2;
                            g_shared.obstacle_r = msg.cmd.arg_f3;
                        }
                        break;
                    case SR_CMD_FORCE_SPIKE:
                        g_shared.extra_force_n = msg.cmd.arg_f1;
                        break;
                    case SR_CMD_RESET_STATS:
                        g_shared.reset_stats_req = 1;
                        break;
                    case SR_CMD_AUTO_PATROL:
                        g_shared.auto_patrol = msg.cmd.arg_u32 ? 1u : 0u;
                        break;
                    default:
                        break;
                }
                pthread_mutex_unlock(&g_shared.lock);
                MsgReply(rcvid, EOK, NULL, 0);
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
