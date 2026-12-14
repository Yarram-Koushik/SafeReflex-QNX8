#include "safereflex.h"
#include "rt_utils.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/socket.h>
#include <unistd.h>

#define TELEMETRY_PORT 7777
#define CONTROL_PORT   7778

static volatile int g_running = 1;

static int create_listen_socket(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(fd);
        return -1;
    }
    if (listen(fd, 8) < 0) {
        perror("listen");
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const char *buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, 0);
        if (n <= 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static void handle_command_line(const char *line) {
    char cmd[32] = {0};
    float f1 = 0.0f, f2 = 0.0f, f3 = 0.0f;
    unsigned u1 = 0;

    if (sscanf(line, "RT %u", &u1) == 1) {
        int coid = name_open(SR_SVC_REFLEX, 0);
        if (coid >= 0) {
            sr_cmd_msg_t msg = { {SR_MSG_SET_CMD, 0}, SR_CMD_SET_RT_MODE, u1, 0, 0, 0 };
            MsgSend(coid, &msg, sizeof(msg), NULL, 0);
            name_close(coid);
        }
    } else if (sscanf(line, "PATROL %u", &u1) == 1) {
        int coid = name_open(SR_SVC_REFLEX, 0);
        if (coid >= 0) {
            sr_cmd_msg_t msg = { {SR_MSG_SET_CMD, 0}, SR_CMD_AUTO_PATROL, u1, 0, 0, 0 };
            MsgSend(coid, &msg, sizeof(msg), NULL, 0);
            name_close(coid);
        }
    } else if (sscanf(line, "TARGET %f %f", &f1, &f2) == 2) {
        int coid = name_open(SR_SVC_REFLEX, 0);
        if (coid >= 0) {
            sr_cmd_msg_t msg = { {SR_MSG_SET_CMD, 0}, SR_CMD_SET_TARGET, 0, f1, f2, 0 };
            MsgSend(coid, &msg, sizeof(msg), NULL, 0);
            name_close(coid);
        }
    } else if (sscanf(line, "OBSTACLE %u %f %f %f", &u1, &f1, &f2, &f3) >= 1) {
        int coid = name_open(SR_SVC_REFLEX, 0);
        if (coid >= 0) {
            sr_cmd_msg_t msg = { {SR_MSG_SET_CMD, 0}, SR_CMD_SET_OBSTACLE, u1, f1, f2, f3 };
            MsgSend(coid, &msg, sizeof(msg), NULL, 0);
            name_close(coid);
        }
    } else if (sscanf(line, "SPIKE %f", &f1) == 1) {
        int coid = name_open(SR_SVC_REFLEX, 0);
        if (coid >= 0) {
            sr_cmd_msg_t msg = { {SR_MSG_SET_CMD, 0}, SR_CMD_FORCE_SPIKE, 0, f1, 0, 0 };
            MsgSend(coid, &msg, sizeof(msg), NULL, 0);
            name_close(coid);
        }
    } else if (strncmp(line, "RESET", 5) == 0) {
        int coid = name_open(SR_SVC_REFLEX, 0);
        if (coid >= 0) {
            sr_cmd_msg_t msg = { {SR_MSG_SET_CMD, 0}, SR_CMD_RESET_STATS, 0, 0, 0, 0 };
            MsgSend(coid, &msg, sizeof(msg), NULL, 0);
            name_close(coid);
        }
    } else if (sscanf(line, "STORM %u", &u1) == 1) {
        int coid = name_open(SR_SVC_AI, 0);
        if (coid >= 0) {
            sr_cmd_msg_t msg = { {SR_MSG_AI_CTRL, 0}, SR_CMD_AI_STORM, u1, 0, 0, 0 };
            MsgSend(coid, &msg, sizeof(msg), NULL, 0);
            name_close(coid);
        }
    } else if (sscanf(line, "CRASH %31s", cmd) == 1) {
        uint32_t target = 0;
        if (strcmp(cmd, "sensor_rm") == 0) target = SR_TARGET_SENSOR_RM;
        else if (strcmp(cmd, "ai_planner") == 0) target = SR_TARGET_AI_PLANNER;
        else if (strcmp(cmd, "actuator_rm") == 0) target = SR_TARGET_ACTUATOR_RM;
        if (target != 0) {
            int coid = name_open(SR_SVC_GUARDIAN, 0);
            if (coid >= 0) {
                sr_crash_req_t req = { {SR_MSG_INJECT_CRASH, 0}, target };
                MsgSend(coid, &req, sizeof(req), NULL, 0);
                name_close(coid);
            }
        }
    }
}

static void *control_client_thread(void *arg) {
    int client_fd = (int)(intptr_t)arg;
    char buf[512];
    ssize_t n;
    while ((n = recv(client_fd, buf, sizeof(buf) - 1, 0)) > 0) {
        buf[n] = '\0';
        char *saveptr = NULL;
        char *line = strtok_r(buf, "\r\n", &saveptr);
        while (line != NULL) {
            handle_command_line(line);
            line = strtok_r(NULL, "\r\n", &saveptr);
        }
    }
    close(client_fd);
    return NULL;
}

static void *control_server_thread(void *arg) {
    (void)arg;
    int listen_fd = create_listen_socket(CONTROL_PORT);
    if (listen_fd < 0) return NULL;

    printf("[telemetry_gw] control TCP listening on port %d\n", CONTROL_PORT);
    fflush(stdout);

    while (g_running) {
        int client_fd = accept(listen_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        pthread_t tid;
        if (pthread_create(&tid, NULL, control_client_thread, (void *)(intptr_t)client_fd) == 0) {
            pthread_detach(tid);
        } else {
            close(client_fd);
        }
    }
    close(listen_fd);
    return NULL;
}

static void *telemetry_client_thread(void *arg) {
    int client_fd = (int)(intptr_t)arg;
    int reflex_coid = -1;
    int guard_coid = -1;
    char json[2048];

    while (g_running) {
        if (reflex_coid < 0) reflex_coid = name_open(SR_SVC_REFLEX, 0);
        if (guard_coid < 0) guard_coid = name_open(SR_SVC_GUARDIAN, 0);

        sr_telemetry_t tel;
        memset(&tel, 0, sizeof(tel));
        if (reflex_coid >= 0) {
            sr_msg_hdr_t req = { SR_MSG_GET_TELEMETRY, 0 };
            if (MsgSend(reflex_coid, &req, sizeof(req), &tel, sizeof(tel)) == -1) {
                name_close(reflex_coid);
                reflex_coid = -1;
            }
        }

        sr_guardian_status_t gstat;
        memset(&gstat, 0, sizeof(gstat));
        if (guard_coid >= 0) {
            sr_msg_hdr_t greq = { SR_MSG_GUARDIAN_STATUS, 0 };
            if (MsgSend(guard_coid, &greq, sizeof(greq), &gstat, sizeof(gstat)) == -1) {
                name_close(guard_coid);
                guard_coid = -1;
            }
        }

        int len = snprintf(
            json, sizeof(json),
            "{\"seq\":%llu,\"uptime_ms\":%llu,\"total_cycles\":%llu,"
            "\"missed_deadlines\":%llu,\"safe_overrides\":%llu,"
            "\"last_jitter_us\":%u,\"last_exec_us\":%u,"
            "\"p50_jitter_us\":%u,\"p99_jitter_us\":%u,\"max_jitter_us\":%u,"
            "\"jitter_hist\":[%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u],"
            "\"rt_enabled\":%u,\"reflex_prio\":%d,"
            "\"sensor_connected\":%u,\"actuator_connected\":%u,\"safety_mode\":%u,"
            "\"theta1\":%.4f,\"theta2\":%.4f,\"tip_x\":%.2f,\"tip_y\":%.2f,"
            "\"target_x\":%.2f,\"target_y\":%.2f,"
            "\"force_n\":%.3f,\"extra_force_n\":%.3f,\"proximity_mm\":%.2f,"
            "\"obstacle_x\":%.2f,\"obstacle_y\":%.2f,\"obstacle_r\":%.2f,"
            "\"obstacle_active\":%u,\"auto_patrol\":%u,"
            "\"ai_risk_score\":%.3f,\"ai_pred_force_n\":%.3f,"
            "\"ai_cycles_us\":%u,\"ai_storm_active\":%u,\"ai_alerts\":%u,"
            "\"ipc_msg_count\":%llu,\"pulse_count\":%llu,"
            "\"procs\":{"
            "\"sensor_rm\":{\"pid\":%d,\"alive\":%u,\"respawns\":%u,\"recovery_us\":%u,\"prio\":%d},"
            "\"actuator_rm\":{\"pid\":%d,\"alive\":%u,\"respawns\":%u,\"recovery_us\":%u,\"prio\":%d},"
            "\"reflex_core\":{\"pid\":%d,\"alive\":%u,\"respawns\":%u,\"recovery_us\":%u,\"prio\":%d},"
            "\"ai_planner\":{\"pid\":%d,\"alive\":%u,\"respawns\":%u,\"recovery_us\":%u,\"prio\":%d}"
            "}}\n",
            (unsigned long long)tel.seq,
            (unsigned long long)tel.uptime_ms,
            (unsigned long long)tel.total_cycles,
            (unsigned long long)tel.missed_deadlines,
            (unsigned long long)tel.safe_overrides,
            tel.last_jitter_us, tel.last_exec_us,
            tel.p50_jitter_us, tel.p99_jitter_us, tel.max_jitter_us,
            tel.jitter_hist[0], tel.jitter_hist[1], tel.jitter_hist[2], tel.jitter_hist[3],
            tel.jitter_hist[4], tel.jitter_hist[5], tel.jitter_hist[6], tel.jitter_hist[7],
            tel.jitter_hist[8], tel.jitter_hist[9], tel.jitter_hist[10], tel.jitter_hist[11],
            tel.rt_enabled, tel.reflex_prio,
            tel.sensor_connected, tel.actuator_connected, tel.safety_mode,
            tel.theta1, tel.theta2, tel.tip_x, tel.tip_y,
            tel.target_x, tel.target_y,
            tel.force_n, tel.extra_force_n, tel.proximity_mm,
            tel.obstacle_x, tel.obstacle_y, tel.obstacle_r,
            tel.obstacle_active, tel.auto_patrol,
            tel.ai_risk_score, tel.ai_pred_force_n,
            tel.ai_cycles_us, tel.ai_storm_active, tel.ai_alerts,
            (unsigned long long)tel.ipc_msg_count,
            (unsigned long long)tel.pulse_count,
            (int)gstat.sensor_rm.pid, gstat.sensor_rm.alive, gstat.sensor_rm.respawns,
            gstat.sensor_rm.last_recovery_us, gstat.sensor_rm.prio,
            (int)gstat.actuator_rm.pid, gstat.actuator_rm.alive, gstat.actuator_rm.respawns,
            gstat.actuator_rm.last_recovery_us, gstat.actuator_rm.prio,
            (int)gstat.reflex_core.pid, gstat.reflex_core.alive, gstat.reflex_core.respawns,
            gstat.reflex_core.last_recovery_us, gstat.reflex_core.prio,
            (int)gstat.ai_planner.pid, gstat.ai_planner.alive, gstat.ai_planner.respawns,
            gstat.ai_planner.last_recovery_us, gstat.ai_planner.prio
        );

        if (len > 0 && send_all(client_fd, json, (size_t)len) < 0) {
            break;
        }
        usleep(35000); /* ~28 Hz UI telemetry rate */
    }

    if (reflex_coid >= 0) name_close(reflex_coid);
    if (guard_coid >= 0) name_close(guard_coid);
    close(client_fd);
    return NULL;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    sr_drop_untrusted_abilities();
    sr_set_thread_sched(SCHED_OTHER, 15);

    pthread_t ctrl_tid;
    pthread_create(&ctrl_tid, NULL, control_server_thread, NULL);

    int listen_fd = create_listen_socket(TELEMETRY_PORT);
    if (listen_fd < 0) {
        return EXIT_FAILURE;
    }

    printf("[telemetry_gw] PID=%d streaming JSON telemetry on TCP %d\n",
           getpid(), TELEMETRY_PORT);
    fflush(stdout);

    while (g_running) {
        int client_fd = accept(listen_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        pthread_t tid;
        if (pthread_create(&tid, NULL, telemetry_client_thread, (void *)(intptr_t)client_fd) == 0) {
            pthread_detach(tid);
        } else {
            close(client_fd);
        }
    }

    close(listen_fd);
    return EXIT_SUCCESS;
}
