# Codelab: Building a Self-Healing Real-Time Resource Manager & Split-Brain AI Loop on QNX 8.0

**Duration:** ~20 minutes | **Target:** QNX SDP 8.0 (`x86_64` on QEMU or `aarch64le`) | **Language:** C (POSIX + QNX Neutrino IPC)

---

## What You Will Build
In physical AI and surgical robotics, AI trajectory planners are compute-heavy and non-deterministic, whereas force/collision reflexes must execute in microseconds and survive driver crashes without halting the safety loop.

In this codelab, you will build a minimal **Split-Brain Real-Time Architecture** on **QNX OS 8.0**:
1. A **QNX Resource Manager** (`/dev/sr_force`) using `<sys/iofunc.h>` and `<sys/dispatch.h>`.
2. A **Hard Real-Time Safety Loop** (`SCHED_FIFO`, Priority 55) driven by a 100 Hz (10 ms) `SIGEV_PULSE` timer and timed with `ClockCycles()`.
3. **Synchronous Message Passing (`MsgSend` / `MsgReceive` / `MsgReply`)** separating the RT safety loop from an isolated, least-privilege (`procmgr_ability`) AI planner.
4. A **Microkernel High-Availability Guardian** that detects `SIGKILL` driver crashes via `PROCMGR_EVENT_PROCESS_DEATH` / `SIGCHLD` and respawns `/dev/sr_force` in milliseconds without bringing down the system.

---

## Prerequisites
- Free [QNX Everywhere](https://qnx.software/en/developers/get-started/qnx-everywhere) non-commercial license and **QNX SDP 8.0** installed.
- **QEMU** (`qemu-system-x86_64`).
- Environment initialized (`qnxsdp-env.bat` on Windows or `source ~/qnx800/qnxsdp-env.sh` on Linux).

---

## Step 1: Expose Hardware Telemetry via a QNX Resource Manager
Unlike monolithic OSes where drivers execute in kernel space, QNX drivers run as isolated user-space processes registered in the global pathname space via `resmgr_attach()`.

Key pattern from `qnx/sensor_rm/main.c`:
```c
dispatch_t *dpp = dispatch_create();
resmgr_connect_funcs_t connect_funcs;
resmgr_io_funcs_t io_funcs;
iofunc_attr_t attr;

iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                 _RESMGR_IO_NFUNCS, &io_funcs);
io_funcs.read = io_read;
io_funcs.devctl = io_devctl;

iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);
resmgr_attach(dpp, &resmgr_attr, "/dev/sr_force", _FTYPE_ANY, 0,
              &connect_funcs, &io_funcs, &attr);
```
Because `/dev/sr_force` is a user-space process, a fatal fault inside `sensor_rm` **cannot panic the QNX microkernel**.

---

## Step 2: Drive the 100 Hz Deterministic Reflex Loop with Pulses & `ClockCycles()`
In `qnx/reflex_core/main.c`, the safety thread sets `SCHED_FIFO` at priority 55 and attaches a periodic QNX timer pulse (`SIGEV_PULSE_INIT`):

```c
struct sigevent ev;
SIGEV_PULSE_INIT(&ev, self_coid, 55, SR_PULSE_RT_TICK, 0);
timer_create(CLOCK_MONOTONIC, &ev, &timer_id);
```
Every 10 ms wake-up, we read the hardware cycle counter via `ClockCycles()` and convert to microseconds using `SYSPAGE_ENTRY(qtime)->cycles_per_sec` (`qnx/common/rt_utils.c`).

If `devctl(force_fd, DCMD_SR_GET_SENSOR, ...)` returns an error because `sensor_rm` crashed, `reflex_core` immediately engages `SR_MODE_SAFE_HOLD` in the same 1 ms cycle and reconnects automatically once the guardian respawns `/dev/sr_force`.

---

## Step 3: Isolate the AI Planner with `procmgr_ability()`
In `qnx/ai_planner/main.c`, the AI trajectory/risk estimator runs at `SCHED_OTHER` priority 10 and explicitly drops privileged kernel abilities using `procmgr_ability()`:

```c
procmgr_ability(
    0,
    PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_SPAWN,
    PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_FORK,
    PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_REBOOT,
    PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_INTERRUPT,
    PROCMGR_ADN_ROOT | PROCMGR_AOP_DENY | PROCMGR_AID_PRIORITY,
    PROCMGR_AID_EOL
);
```
Even if the AI workload launches CPU-intensive threads ("CPU Storm"), QNX's preemptive priority scheduler ensures `reflex_core` preempts it instantaneously.

---

## Step 4: Supervise & Auto-Heal with `ha_guardian`
In `qnx/ha_guardian/main.c`, the supervisor registers `PROCMGR_EVENT_PROCESS_DEATH` and `SIGCHLD` to receive an instant kernel pulse when any child process exits:

```c
struct sigevent death_ev;
SIGEV_PULSE_INIT(&death_ev, g_pulse_coid, 60, SR_PULSE_PROC_DEATH, 0);
procmgr_event_notify(PROCMGR_EVENT_PROCESS_DEATH, &death_ev);
```
When `SIGKILL` hits `sensor_rm`, `ha_guardian` detects it immediately, calls `posix_spawn()`, waits for `/dev/sr_force` to re-attach, and logs the sub-second microkernel recovery latency.

---

## Step 5: Build, Boot & Verify in QEMU
```powershell
# 1. Cross-compile all 6 QNX 8.0 binaries with qcc
call C:\Users\koushik\qnx800\qnxsdp-env.bat
make -j4

# 2. Build bootable QNX 8.0 QEMU disk image and launch
powershell -ExecutionPolicy Bypass -File scripts\run_qnx.ps1 -Rebuild

# 3. Launch the Host Mission-Control Cockpit
node host\server.js
```
Open `http://127.0.0.1:3000` to run the live A/B `SCHED_FIFO` vs `SCHED_OTHER` stress test and `SIGKILL /dev/sr_force` fault-isolation experiment.
