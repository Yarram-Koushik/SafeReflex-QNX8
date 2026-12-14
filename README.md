# SafeReflex — Split-Brain Real-Time Robotic Safety & Self-Healing Core on QNX 8.0

**Category:** Robotics & Medical  
**Bonus Tracks:** Best Use of QNX-specific Technologies · Best Codelab / Tutorial (`docs/codelab.md`)  
**Target Platform:** QNX OS 8.0 (`x86_64` on QEMU; `aarch64le` build supported via `ARCH=aarch64le`)  
**Toolchain:** QNX SDP 8.0 (`qcc` 12.2.0 `gcc_ntox86_64`, `mkqnximage`)

---

## Why SafeReflex?
Modern surgical robots, cobots, and autonomous actuators face a fundamental OS conflict: **AI planners** (trajectory prediction, anomaly detection) are compute-heavy and non-deterministic (10–100 ms spikes), while **physical safety reflexes** (force clamping, collision retract) must execute deterministically in **microseconds** and **never stall if a sensor driver crashes**.

**SafeReflex** solves this natively on **QNX OS 8.0** by splitting the stack into five isolated microkernel processes supervised by a high-availability guardian, paired with a live Windows/host **Mission-Control Cockpit** for real-time telemetry and interactive fault injection.

---

## Architecture

```text
+-------------------------------------------------------------------------+
|                     QNX OS 8.0 Microkernel (QEMU x86_64)                |
|                                                                         |
|  [sensor_rm] (/dev/sr_force) <---devctl/IPC---> [reflex_core]           |
|   prio=45, ResMgr                                SCHED_FIFO prio=55     |
|                                                  100 Hz SIGEV_PULSE     |
|  [actuator_rm] (/dev/sr_servo) <---devctl/IPC--+ ClockCycles() jitter   |
|   prio=46, ResMgr                                  ^           ^        |
|                                                    | MsgSend   | Pulse  |
|  [ha_guardian] (safereflex/guardian)               |           |        |
|   prio=60, PROCMGR_EVENT_PROCESS_DEATH             |           |        |
|   Respawns crashed ResMgrs in ms           [ai_planner] (prio=10)       |
|                                             procmgr_ability() sandboxed |
|  [telemetry_gw] ---MsgSend---> reflex_core & ha_guardian                |
|   TCP :7777 (telemetry JSON) / :7778 (commands)                         |
+------------------------------------+------------------------------------+
                                     | QEMU SLIRP hostfwd
                                     v
+-------------------------------------------------------------------------+
|               Host Mission-Control Cockpit (Node.js + Canvas)           |
|   http://127.0.0.1:3000  |  2-DOF Arm Twin, Jitter Histogram, SIGKILL   |
+-------------------------------------------------------------------------+
```

---

## Evidence of QNX 8.0 Use (For Judges & Reviewers)

| QNX 8.0 Technology | Implementation File | What It Proves |
|---|---|---|
| **Custom Resource Managers (`resmgr_attach`, `iofunc_*`, `dispatch_*`)** | `qnx/sensor_rm/main.c`, `qnx/actuator_rm/main.c` | Exposes `/dev/sr_force` and `/dev/sr_servo` in the QNX pathname space with `open`/`read`/`write`/`devctl`. |
| **Native Synchronous IPC & Pulses (`MsgSend`, `MsgReceive`, `MsgReply`, `MsgSendPulse`, `name_attach`, `name_open`)** | `qnx/reflex_core/main.c`, `qnx/ai_planner/main.c`, `qnx/telemetry_gw/main.c` | Zero-bloat deterministic IPC between `reflex_core`, `ai_planner`, `ha_guardian`, and `telemetry_gw`. |
| **Hard Real-Time Scheduling & Hardware Cycle Timing (`SCHED_FIFO`, `SIGEV_PULSE_INIT`, `ClockCycles()`, `SYSPAGE_ENTRY(qtime)`)** | `qnx/reflex_core/main.c`, `qnx/common/rt_utils.c` | 100 Hz (10 ms) deterministic control loop with live A/B toggle (`SCHED_FIFO` prio 55 vs `SCHED_OTHER` prio 10). |
| **Microkernel Fault Isolation & HA Respawn (`PROCMGR_EVENT_PROCESS_DEATH`, `posix_spawn`)** | `qnx/ha_guardian/main.c` | Live `SIGKILL` of `/dev/sr_force` (`sensor_rm`) triggers `<1 ms` `SAFE_HOLD` in `reflex_core` and automatic respawn in milliseconds with zero OS crash. |
| **Least-Privilege Process Sandboxing (`procmgr_ability`)** | `qnx/common/rt_utils.c`, `qnx/ai_planner/main.c`, `qnx/telemetry_gw/main.c` | Drops `SPAWN`, `FORK`, `REBOOT`, `INTERRUPT`, `IO`, `MEM_PHYS`, and `PRIORITY` abilities on untrusted AI/network processes. |

---

## Build & Run Instructions

### Prerequisites
- **QNX SDP 8.0** (via [QNX Everywhere](https://qnx.software/en/developers/get-started/qnx-everywhere)) installed at `C:\Users\<user>\qnx800` (or Linux equivalent)
- **QEMU** (`qemu-system-x86_64`)
- **Node.js** (18+, zero external npm dependencies required)

### 1. Cross-Compile QNX 8.0 Binaries
```bat
call C:\Users\%USERNAME%\qnx800\qnxsdp-env.bat
make -j4
```
Outputs 6 `x86_64` QNX Neutrino binaries under `build/x86_64/` (`sensor_rm`, `actuator_rm`, `reflex_core`, `ai_planner`, `ha_guardian`, `telemetry_gw`).  
*(To target Raspberry Pi 5 / ARM64: `make ARCH=aarch64le -j4`)*

### 2. Build & Boot QNX 8.0 in QEMU
```powershell
powershell -ExecutionPolicy Bypass -File scripts\run_qnx.ps1 -Rebuild
```
This embeds all 6 binaries under `/data/safereflex/` inside the QNX 8.0 VM image (`mkqnximage --type=qemu --arch=x86_64`), starts `ha_guardian` and `telemetry_gw` on boot, and forwards ports `2222` (SSH), `7777` (telemetry), and `7778` (control).

### 3. Launch the Stack (One Command)
- **Windows:** run `start.bat` (or `npm start`)
- **Linux / macOS:** run `./start.sh`
- **Or manually in a second terminal:**
```bat
node host\server.js
```
Open **http://127.0.0.1:3000** in your browser.

---

## Reproducing the 3 Core Demos
1. **AI CPU Storm + RT Determinism Proof:** Toggle **`AI CPU Storm`** ON and observe **`SCHED_FIFO 55`** keep `p50`/`p99` jitter locked in microseconds. Toggle **`SCHED_FIFO 55`** OFF (`SCHED_OTHER`, prio 10) to watch wake jitter and missed deadlines spike, then toggle **`SCHED_FIFO 55`** back ON.
2. **Microkernel Driver Crash Isolation:** Click **`SIGKILL /dev/sr_force`** or **`SIGKILL ai_planner`**. `reflex_core` immediately protects motion (`SAFE HOLD`) while `ha_guardian` respawns the killed process with a new PID in milliseconds and `reflex_core` keeps its PID unchanged.
3. **Physical Safety Override:** Click **`Force Spike (6.0 N)`** or click inside the red **`TISSUE BOUNDARY`** circle on the canvas to watch `reflex_core` trigger **`SAFETY OVERRIDE · RETRACT`** and enforce the `4.50 N` force / `10 mm` clearance limits.

---

## Automated Verification
Run the full Playwright + live QNX `pidin` E2E verification suite and view results in [QA_REPORT.md](QA_REPORT.md):
```bash
npm run test:all
```

---

## License
MIT License — see [LICENSE](LICENSE).
