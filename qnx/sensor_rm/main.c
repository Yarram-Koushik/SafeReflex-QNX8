#include "safereflex.h"
#include "rt_utils.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <unistd.h>

typedef struct {
    pthread_mutex_t   lock;
    sr_sensor_frame_t frame;
    sr_scene_input_t  scene;
    uint32_t          noise_seed;
} sensor_state_t;

static sensor_state_t g_sensor;

static float fast_noise(uint32_t *seed) {
    *seed = (*seed * 1664525u) + 1013904223u;
    float norm = (float)((*seed >> 16) & 0xFFFFu) / 65535.0f;
    return (norm - 0.5f) * 0.08f;
}

static void update_sensor_physics_locked(void) {
    float dx = g_sensor.scene.tip_x - g_sensor.scene.obstacle_x;
    float dy = g_sensor.scene.tip_y - g_sensor.scene.obstacle_y;
    float center_dist = sqrtf(dx * dx + dy * dy);
    float prox = 99.0f;
    float force = 0.25f + fabsf(fast_noise(&g_sensor.noise_seed));
    float fx = 0.0f;
    float fy = 0.0f;

    if (g_sensor.scene.obstacle_active) {
        prox = center_dist - g_sensor.scene.obstacle_r;
        if (prox < 18.0f) {
            float penetration = 18.0f - prox;
            float speed = sqrtf(g_sensor.scene.vx * g_sensor.scene.vx +
                                g_sensor.scene.vy * g_sensor.scene.vy);
            float repulse = 0.36f * penetration + 0.015f * speed;
            if (prox < 0.0f) {
                repulse += (-prox) * 0.85f;
            }
            force += repulse;
            if (center_dist > 0.001f) {
                fx = repulse * (dx / center_dist);
                fy = repulse * (dy / center_dist);
            }
        }
    }

    force += g_sensor.scene.extra_force_n;
    if (force < 0.0f) force = 0.0f;

    g_sensor.frame.seq++;
    g_sensor.frame.timestamp_cycles = ClockCycles();
    g_sensor.frame.force_n = force;
    g_sensor.frame.fx_n = fx;
    g_sensor.frame.fy_n = fy;
    g_sensor.frame.proximity_mm = prox;
    g_sensor.frame.obstacle_x = g_sensor.scene.obstacle_x;
    g_sensor.frame.obstacle_y = g_sensor.scene.obstacle_y;
    g_sensor.frame.obstacle_r = g_sensor.scene.obstacle_r;
    g_sensor.frame.obstacle_active = g_sensor.scene.obstacle_active;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    iofunc_ocb_t *i_ocb = (iofunc_ocb_t *)ocb;
    int status = iofunc_read_verify(ctp, msg, i_ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    sr_sensor_frame_t snap;
    pthread_mutex_lock(&g_sensor.lock);
    update_sensor_physics_locked();
    snap = g_sensor.frame;
    pthread_mutex_unlock(&g_sensor.lock);

    size_t nbytes = msg->i.nbytes;
    if (nbytes > sizeof(snap)) {
        nbytes = sizeof(snap);
    }

    if (i_ocb->offset >= (off_t)sizeof(snap)) {
        /* Allow repeated streaming reads from offset 0 when client lseeks or reads full frame */
        i_ocb->offset = 0;
    }

    SETIOV(ctp->iov, &snap, nbytes);
    _RESMGR_STATUS(ctp, (int)nbytes);
    return _RESMGR_NPARTS(1);
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_devctl_default(ctp, msg, (iofunc_ocb_t *)ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }

    void *data = _DEVCTL_DATA(msg->i);
    int nbytes = 0;

    switch (msg->i.dcmd) {
        case DCMD_SR_STEP_SCENE: {
            if (msg->i.nbytes < sizeof(sr_scene_input_t)) {
                return EINVAL;
            }
            sr_scene_input_t in;
            memcpy(&in, data, sizeof(in));
            pthread_mutex_lock(&g_sensor.lock);
            g_sensor.scene = in;
            update_sensor_physics_locked();
            pthread_mutex_unlock(&g_sensor.lock);
            memcpy(data, &in, sizeof(in));
            nbytes = (int)sizeof(in);
            break;
        }
        case DCMD_SR_GET_SENSOR: {
            if (msg->i.nbytes < sizeof(sr_sensor_frame_t)) {
                return EINVAL;
            }
            sr_sensor_frame_t out;
            pthread_mutex_lock(&g_sensor.lock);
            update_sensor_physics_locked();
            out = g_sensor.frame;
            pthread_mutex_unlock(&g_sensor.lock);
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
    memset(&g_sensor, 0, sizeof(g_sensor));
    pthread_mutex_init(&g_sensor.lock, NULL);
    g_sensor.noise_seed = 0x5A17C0DEu;
    g_sensor.scene.tip_x = 120.0f;
    g_sensor.scene.tip_y = 0.0f;
    g_sensor.scene.obstacle_active = 1;
    g_sensor.scene.obstacle_x = 140.0f;
    g_sensor.scene.obstacle_y = 22.0f;
    g_sensor.scene.obstacle_r = 22.0f;

    /* Run at elevated RT priority so sensor I/O never stalls reflex_core */
    sr_set_thread_sched(SCHED_FIFO, 45);

    dispatch_t *dpp = dispatch_create();
    if (!dpp) {
        perror("sensor_rm: dispatch_create");
        return EXIT_FAILURE;
    }

    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    iofunc_attr_t attr;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                     _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.devctl = io_devctl;

    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);
    attr.nbytes = sizeof(sr_sensor_frame_t);

    resmgr_attr_t resmgr_attr;
    memset(&resmgr_attr, 0, sizeof(resmgr_attr));
    resmgr_attr.nparts_max = 2;
    resmgr_attr.msg_max_size = 2048;

    int id = resmgr_attach(dpp, &resmgr_attr, SR_DEV_FORCE, _FTYPE_ANY, 0,
                           &connect_funcs, &io_funcs, &attr);
    if (id == -1) {
        perror("sensor_rm: resmgr_attach");
        dispatch_destroy(dpp);
        return EXIT_FAILURE;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (!ctp) {
        perror("sensor_rm: dispatch_context_alloc");
        dispatch_destroy(dpp);
        return EXIT_FAILURE;
    }

    printf("[sensor_rm] PID=%d attached %s (prio=45)\n", getpid(), SR_DEV_FORCE);
    fflush(stdout);

    while (1) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            if (errno == EINTR) continue;
            perror("sensor_rm: dispatch_block");
            break;
        }
        dispatch_handler(ctp);
    }

    dispatch_context_free(ctp);
    dispatch_destroy(dpp);
    return EXIT_SUCCESS;
}
