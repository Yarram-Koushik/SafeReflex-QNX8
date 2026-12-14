#include "safereflex.h"
#include "rt_utils.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <unistd.h>

#define ARM_L1_MM 120.0f
#define ARM_L2_MM 100.0f

typedef struct {
    pthread_mutex_t  lock;
    sr_servo_state_t state;
    uint64_t         last_cycles;
} actuator_ctx_t;

static actuator_ctx_t g_act;

static float clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void forward_kinematics(float t1, float t2, float *x, float *y) {
    *x = ARM_L1_MM * cosf(t1) + ARM_L2_MM * cosf(t1 + t2);
    *y = ARM_L1_MM * sinf(t1) + ARM_L2_MM * sinf(t1 + t2);
}

static void step_servo_locked(const sr_servo_cmd_t *cmd) {
    uint64_t now = ClockCycles();
    float dt = 0.001f;
    if (g_act.last_cycles != 0 && now > g_act.last_cycles) {
        uint32_t us = sr_cycles_to_us(now - g_act.last_cycles);
        dt = clampf((float)us / 1000000.0f, 0.0002f, 0.02f);
    }
    g_act.last_cycles = now;

    if (cmd->mode == SR_MODE_SAFE_HOLD) {
        /* Driver fault isolated: hold joints stationary immediately */
        g_act.state.vel_mag = 0.0f;
    } else {
        float gain = 11.0f * clampf(cmd->cmd_vel_scale, 0.0f, 2.0f);
        float max_rate = 4.2f; /* rad/s hard actuator ceiling */
        float d1 = clampf((cmd->cmd_theta1 - g_act.state.theta1) * gain, -max_rate, max_rate);
        float d2 = clampf((cmd->cmd_theta2 - g_act.state.theta2) * gain, -max_rate, max_rate);

        g_act.state.theta1 = clampf(g_act.state.theta1 + d1 * dt, -2.1f, 2.1f);
        g_act.state.theta2 = clampf(g_act.state.theta2 + d2 * dt, -2.5f, 2.5f);

        float old_x = g_act.state.tip_x;
        float old_y = g_act.state.tip_y;
        forward_kinematics(g_act.state.theta1, g_act.state.theta2,
                           &g_act.state.tip_x, &g_act.state.tip_y);
        float vx = (g_act.state.tip_x - old_x) / dt;
        float vy = (g_act.state.tip_y - old_y) / dt;
        g_act.state.vel_mag = sqrtf(vx * vx + vy * vy);
    }

    forward_kinematics(cmd->cmd_theta1, cmd->cmd_theta2,
                       &g_act.state.target_x, &g_act.state.target_y);
    g_act.state.seq++;
    g_act.state.timestamp_cycles = now;
    g_act.state.safety_override = cmd->safety_override;
    g_act.state.mode = cmd->mode;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_read_verify(ctp, msg, (iofunc_ocb_t *)ocb, NULL);
    if (status != EOK) {
        return status;
    }

    sr_servo_state_t snap;
    pthread_mutex_lock(&g_act.lock);
    snap = g_act.state;
    pthread_mutex_unlock(&g_act.lock);

    size_t nbytes = msg->i.nbytes;
    if (nbytes > sizeof(snap)) nbytes = sizeof(snap);

    SETIOV(ctp->iov, &snap, nbytes);
    _RESMGR_STATUS(ctp, (int)nbytes);
    return _RESMGR_NPARTS(1);
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_write_verify(ctp, msg, (iofunc_ocb_t *)ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if (msg->i.nbytes < sizeof(sr_servo_cmd_t)) {
        return EINVAL;
    }

    sr_servo_cmd_t cmd;
    resmgr_msgget(ctp, &cmd, sizeof(cmd), sizeof(msg->i));

    pthread_mutex_lock(&g_act.lock);
    step_servo_locked(&cmd);
    pthread_mutex_unlock(&g_act.lock);

    _RESMGR_STATUS(ctp, (int)sizeof(cmd));
    return _RESMGR_NPARTS(0);
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_devctl_default(ctp, msg, (iofunc_ocb_t *)ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }

    void *data = _DEVCTL_DATA(msg->i);
    int nbytes = 0;

    switch (msg->i.dcmd) {
        case DCMD_SR_CMD_SERVO: {
            if (msg->i.nbytes < sizeof(sr_servo_cmd_t)) {
                return EINVAL;
            }
            sr_servo_cmd_t cmd;
            memcpy(&cmd, data, sizeof(cmd));
            pthread_mutex_lock(&g_act.lock);
            step_servo_locked(&cmd);
            sr_servo_state_t out = g_act.state;
            pthread_mutex_unlock(&g_act.lock);
            /* If caller fits sr_servo_state_t, or just echo cmd size */
            if (msg->i.nbytes >= sizeof(sr_servo_cmd_t)) {
                memcpy(data, &cmd, sizeof(cmd));
                nbytes = (int)sizeof(cmd);
            }
            (void)out;
            break;
        }
        case DCMD_SR_GET_SERVO: {
            if (msg->i.nbytes < sizeof(sr_servo_state_t)) {
                return EINVAL;
            }
            sr_servo_state_t out;
            pthread_mutex_lock(&g_act.lock);
            out = g_act.state;
            pthread_mutex_unlock(&g_act.lock);
            memcpy(data, &out, sizeof(out));
            nbytes = (int)sizeof(out);
            break;
        }
        default:
            return ENOTTY;
    }

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.nbytes = (uint32_t)nbytes;
    SETIOV(ctp->iov, &msg->o, sizeof(msg->o) + (size_t)nbytes);
    return _RESMGR_NPARTS(1);
}

int main(void) {
    memset(&g_act, 0, sizeof(g_act));
    pthread_mutex_init(&g_act.lock, NULL);
    g_act.state.theta1 = -0.35f;
    g_act.state.theta2 = 1.15f;
    forward_kinematics(g_act.state.theta1, g_act.state.theta2,
                       &g_act.state.tip_x, &g_act.state.tip_y);

    sr_set_thread_sched(SCHED_FIFO, 46);

    dispatch_t *dpp = dispatch_create();
    if (!dpp) {
        perror("actuator_rm: dispatch_create");
        return EXIT_FAILURE;
    }

    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    iofunc_attr_t attr;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                     _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    io_funcs.devctl = io_devctl;

    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);
    attr.nbytes = sizeof(sr_servo_state_t);

    resmgr_attr_t resmgr_attr;
    memset(&resmgr_attr, 0, sizeof(resmgr_attr));
    resmgr_attr.nparts_max = 2;
    resmgr_attr.msg_max_size = 2048;

    int id = resmgr_attach(dpp, &resmgr_attr, SR_DEV_SERVO, _FTYPE_ANY, 0,
                           &connect_funcs, &io_funcs, &attr);
    if (id == -1) {
        perror("actuator_rm: resmgr_attach");
        dispatch_destroy(dpp);
        return EXIT_FAILURE;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (!ctp) {
        perror("actuator_rm: dispatch_context_alloc");
        dispatch_destroy(dpp);
        return EXIT_FAILURE;
    }

    printf("[actuator_rm] PID=%d attached %s (prio=46)\n", getpid(), SR_DEV_SERVO);
    fflush(stdout);

    while (1) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            if (errno == EINTR) continue;
            perror("actuator_rm: dispatch_block");
            break;
        }
        dispatch_handler(ctp);
    }

    dispatch_context_free(ctp);
    dispatch_destroy(dpp);
    return EXIT_SUCCESS;
}
