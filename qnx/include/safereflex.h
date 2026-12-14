#ifndef SAFEREFLEX_H
#define SAFEREFLEX_H

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
#include <devctl.h>

#ifdef __cplusplus
extern "C" {
#endif

/* QNX Resource Manager device paths */
#define SR_DEV_FORCE            "/dev/sr_force"
#define SR_DEV_SERVO            "/dev/sr_servo"

/* QNX Native name_attach() service names */
#define SR_SVC_REFLEX           "safereflex/reflex"
#define SR_SVC_GUARDIAN         "safereflex/guardian"
#define SR_SVC_AI               "safereflex/ai"

/* Pulse codes (QNX _PULSE_CODE_MINAVAIL = 0 .. _PULSE_CODE_MAXAVAIL = 127) */
#define SR_PULSE_RT_TICK        1
#define SR_PULSE_AI_ALERT       2
#define SR_PULSE_HEARTBEAT      3
#define SR_PULSE_PROC_DEATH     4

/* Message types (_IO_MAX = 0x1FF; user messages start above 0x200) */
#define SR_MSG_BASE             0x0300
#define SR_MSG_GET_TELEMETRY    (SR_MSG_BASE + 1)
#define SR_MSG_SET_CMD          (SR_MSG_BASE + 2)
#define SR_MSG_AI_ADVISORY      (SR_MSG_BASE + 3)
#define SR_MSG_AI_CTRL          (SR_MSG_BASE + 4)
#define SR_MSG_GUARDIAN_STATUS  (SR_MSG_BASE + 5)
#define SR_MSG_INJECT_CRASH     (SR_MSG_BASE + 6)

/* Safety & timing constants */
#define SR_LOOP_PERIOD_US       10000u      /* 100 Hz (10 ms) deterministic safety cycle */
#define SR_JITTER_DEADLINE_US   16000u      /* Hard wakeup jitter deadline (16 ms) */
#define SR_FORCE_LIMIT_N        4.50f       /* Hard tissue/collision force limit */
#define SR_SAFE_PROX_MM         10.0f       /* Hard proximity threshold */
#define SR_JITTER_BINS          12

/* Operating modes */
typedef enum {
    SR_MODE_AUTONOMOUS = 0,
    SR_MODE_FORCE_CLAMP = 1,
    SR_MODE_SAFE_HOLD = 2,      /* Driver fault isolated; holding position */
    SR_MODE_RETRACT = 3         /* Emergency retract away from obstacle */
} sr_safety_mode_t;

/* Crash injection targets for live microkernel fault-isolation demo */
typedef enum {
    SR_TARGET_SENSOR_RM = 1,
    SR_TARGET_AI_PLANNER = 2,
    SR_TARGET_ACTUATOR_RM = 3
} sr_proc_target_t;

/* Sensor frame served by /dev/sr_force */
typedef struct {
    uint64_t seq;
    uint64_t timestamp_cycles;
    float    force_n;
    float    fx_n;
    float    fy_n;
    float    proximity_mm;
    float    obstacle_x;
    float    obstacle_y;
    float    obstacle_r;
    uint32_t obstacle_active;
    uint32_t sensor_fault_sim;
} sr_sensor_frame_t;

/* Kinematics feedback pushed to /dev/sr_force */
typedef struct {
    float    tip_x;
    float    tip_y;
    float    vx;
    float    vy;
    uint32_t obstacle_active;
    float    obstacle_x;
    float    obstacle_y;
    float    obstacle_r;
    float    extra_force_n;
} sr_scene_input_t;

/* Actuator command & state served by /dev/sr_servo */
typedef struct {
    uint64_t seq;
    float    cmd_theta1;
    float    cmd_theta2;
    float    cmd_vel_scale;
    uint32_t safety_override;
    uint32_t mode;
} sr_servo_cmd_t;

typedef struct {
    uint64_t seq;
    uint64_t timestamp_cycles;
    float    theta1;
    float    theta2;
    float    tip_x;
    float    tip_y;
    float    target_x;
    float    target_y;
    float    vel_mag;
    uint32_t safety_override;
    uint32_t mode;
} sr_servo_state_t;

/* devctl commands for /dev/sr_force and /dev/sr_servo */
#define SR_DCMD_CLASS           0x55
#define DCMD_SR_STEP_SCENE      __DIOTF(SR_DCMD_CLASS, 1, sr_scene_input_t)
#define DCMD_SR_GET_SENSOR      __DIOF(SR_DCMD_CLASS, 2, sr_sensor_frame_t)
#define DCMD_SR_CMD_SERVO       __DIOTF(SR_DCMD_CLASS, 3, sr_servo_cmd_t)
#define DCMD_SR_GET_SERVO       __DIOF(SR_DCMD_CLASS, 4, sr_servo_state_t)

/* IPC messages */
typedef struct {
    uint16_t type;
    uint16_t reserved;
} sr_msg_hdr_t;

typedef struct {
    sr_msg_hdr_t hdr;
    float        plan_theta1;
    float        plan_theta2;
    float        target_x;
    float        target_y;
    float        risk_score;        /* 0.0 .. 1.0 */
    float        predicted_force_n;
    uint32_t     storm_active;
    uint32_t     ai_cycles_us;
} sr_ai_advisory_t;

typedef struct {
    sr_msg_hdr_t hdr;
    uint32_t     cmd_type;          /* See SR_CMD_* below */
    uint32_t     arg_u32;
    float        arg_f1;
    float        arg_f2;
    float        arg_f3;
} sr_cmd_msg_t;

#define SR_CMD_SET_RT_MODE      1   /* arg_u32: 1=SCHED_FIFO(55), 0=SCHED_OTHER(10) */
#define SR_CMD_SET_TARGET       2   /* arg_f1=x, arg_f2=y */
#define SR_CMD_SET_OBSTACLE     3   /* arg_u32=active, arg_f1=x, arg_f2=y, arg_f3=r */
#define SR_CMD_FORCE_SPIKE      4   /* arg_f1=extra_force_n */
#define SR_CMD_RESET_STATS      5
#define SR_CMD_AI_STORM         6   /* arg_u32: 1=on, 0=off */
#define SR_CMD_AUTO_PATROL      7   /* arg_u32: 1=on, 0=off */

typedef struct {
    pid_t    pid;
    uint32_t alive;
    uint32_t respawns;
    uint32_t last_recovery_us;
    int32_t  prio;
} sr_proc_info_t;

typedef struct {
    sr_msg_hdr_t   hdr;
    sr_proc_info_t sensor_rm;
    sr_proc_info_t actuator_rm;
    sr_proc_info_t reflex_core;
    sr_proc_info_t ai_planner;
    uint64_t       uptime_ms;
} sr_guardian_status_t;

typedef struct {
    sr_msg_hdr_t hdr;
    uint32_t     target;            /* sr_proc_target_t */
} sr_crash_req_t;

/* Complete real-time telemetry snapshot */
typedef struct {
    uint64_t seq;
    uint64_t uptime_ms;
    uint64_t total_cycles;
    uint64_t missed_deadlines;      /* cycle wakeup jitter > 500us or total > 1000us */
    uint64_t safe_overrides;

    /* Jitter & latency stats (microseconds) */
    uint32_t last_jitter_us;
    uint32_t last_exec_us;
    uint32_t p50_jitter_us;
    uint32_t p99_jitter_us;
    uint32_t max_jitter_us;
    uint32_t jitter_hist[SR_JITTER_BINS];

    /* Scheduling & RT status */
    uint32_t rt_enabled;            /* 1 = SCHED_FIFO, 0 = SCHED_OTHER */
    int32_t  reflex_prio;
    uint32_t sensor_connected;
    uint32_t actuator_connected;
    uint32_t safety_mode;           /* sr_safety_mode_t */

    /* Kinematics & forces */
    float    theta1;
    float    theta2;
    float    tip_x;
    float    tip_y;
    float    target_x;
    float    target_y;
    float    force_n;
    float    extra_force_n;
    float    proximity_mm;
    float    obstacle_x;
    float    obstacle_y;
    float    obstacle_r;
    uint32_t obstacle_active;
    uint32_t auto_patrol;

    /* AI planner telemetry */
    float    ai_risk_score;
    float    ai_pred_force_n;
    uint32_t ai_cycles_us;
    uint32_t ai_storm_active;
    uint32_t ai_alerts;

    /* IPC counters */
    uint64_t ipc_msg_count;
    uint64_t pulse_count;
} sr_telemetry_t;

#ifdef __cplusplus
}
#endif

#endif /* SAFEREFLEX_H */
