# SafeReflex QNX 8.0 QA & Reliability Report

## 1. Environment & Launch Architecture

- **Host OS:** Microsoft Windows 11 Home Single Language
- **Runtime / Tooling:** Node.js `v22.20.0`, Python `3.12.6`, Playwright (Chromium headless), QNX SDP 8.0 (`qnx800`), QEMU (`qemu-system-x86_64`)
- **Baseline Checkpoint:** `cc289c4` (`Baseline checkpoint before QA verification and fixes`)
- **QNX 8.0 Target Services & Bridge:**
  - `ha_guardian` monitors & auto-respawns `sensor_rm` (`/dev/sr_force`), `actuator_rm` (`/dev/sr_servo`), `reflex_core` (`safereflex/reflex`), and `ai_planner` (`safereflex/ai`).
  - `telemetry_gw` streams JSON telemetry on TCP `127.0.0.1:7777` and accepts control commands on TCP `127.0.0.1:7778`.
  - `host/server.js` serves the Mission Control Cockpit UI on `http://127.0.0.1:3000` (`GET /`), SSE stream (`GET /events`), and command proxy (`POST /api/cmd`).
  - QEMU forwards `2222 -> 22` (SSH), `7777 -> 7777` (telemetry), and `7778 -> 7778` (control).

### Build & Launch Commands
- **Compile QNX binaries (`x86_64` + `aarch64le`):**
  ```cmd
  call C:\Users\%USERNAME%\qnx800\qnxsdp-env.bat && make -j4 && make ARCH=aarch64le -j4
  ```
- **Boot QNX 8.0 QEMU VM & Start Cockpit:**
  - Windows one-command launcher: [`start.bat`](start.bat)
  - POSIX/Linux one-command launcher: [`start.sh`](start.sh)
  - Manual order:
    1. `powershell -ExecutionPolicy Bypass -File scripts\run_qnx.ps1` (add `-Rebuild` after C changes)
    2. `node host\server.js` (wait for `http://127.0.0.1:3000` and `"qnxConnected":true` telemetry frames on `/events`)

---

## 2. Full Test Results (`tests/e2e`)

All E2E functional checks (`run_e2e.py`), backend disconnect/reconnect (`test_reconnect.py`), and 5-minute stability soak (`soak_5min.py`) ran after the final C and JS edits against the live QNX 8.0 QEMU target.

| ID | Feature | Expected | Actual | Status | Evidence |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `A1` | Header uptime increments & survives reset | `up2 > up1` and `up3 >= up2` | `02:51 -> 02:53 -> 02:53` | PASS | Live Playwright DOM check |
| `A2` | Header QNX/QEMU/SCHED labels match backend | `QNX 8.0 · QEMU LIVE` & `SCHED_FIFO 55` | `QNX 8.0 · QEMU LIVE \| SCHED_FIFO 55` | PASS | Live DOM check |
| `B1` | Canvas renders non-blank and HiDPI sharp | `w > 0, h > 0, nonZero > 100` | `w=713, h=599, nonZero=5280` | PASS | [B_canvas_nominal.png](tests/e2e/artifacts/B_canvas_nominal.png) |
| `B2` | Canvas sharp on resize without JS errors | Dimensions adapt cleanly | `713x599 -> 627x420`, 0 JS errors | PASS | Live DOM check |
| `B3` | Click canvas sets target & arm moves | Target & tip move toward click | Target `(165.4,130.0)->(28.9,-97.7)`, tip `(167.8,125.1)->(39.0,-94.7)` | PASS | Live telemetry check |
| `B4` | Auto-Patrol OFF stops, survives reload, ON resumes | Stopped, `aria-checked=false` after reload, then moves | `stopped=True, after_reload=false, resumed=True` | PASS | Live telemetry + reload |
| `B5` | Tissue Boundary ON enforces clearance, OFF disables | ON enforces clearance; OFF shows `CLEAR` | ON `mode=3 prox=12.0` \| OFF `mode=0 ui=14.1 mm` | PASS | [B_tissue_enforced.png](tests/e2e/artifacts/B_tissue_enforced.png) |
| `B6` | HUD bar fill matches numeric value & threshold color | `riskW == riskTxt` and green != red | Low: `3%` / `width: 3%` (`rgb(61, 183, 122)`); High: `90%` / `width: 90%` (`rgb(229, 72, 77)`), force `6.28 N` (`100%`) | PASS | Live computed style check |
| `C1` | KPI ordering, denominators, formatting, no `NaN` | `p50 <= p99 <= max`, `missed <= cycles`, exact `%` | `p50=622`, `p99=5533`, `max=21673`, `missed=1/1261 (0.1%)`, `ov=25.1%`, `ipc=4.0 / cyc (5,044 total messages)` | PASS | Live SSE + KPI DOM check |
| `C2` | Reset stats zeroes `total_cycles` & histogram consistently | `hist_sum == total_cycles`, `missed <= cycles`, near 0 after reset | `total_cycles=47`, `hist_sum=47`, `missed=0`, `ipc_msg_count=188` | PASS | Live SSE check |
| `D1` | Histogram tooltip displays bucket range & count | Tooltip visible with range & count | `hidden=False`, `text='250–500 µs: 9'` | PASS | Live hover check |
| `D2` | Waveform updates/scrolls in real time | Canvas image changes over time | `changed=True` | PASS | Canvas bitmap diff |
| `E1` | Process table 4 rows match real QNX `pidin` PIDs | 4 rows & all PIDs present in QNX `pidin` | `ssh_rc=0, match=True`, PIDs `290837, 290839, 290840, 290841` | PASS | Live QNX SSH `pidin` |
| `F1` | `SCHED_FIFO` toggle x3 verified on QNX target | `55f <-> 10o` on QNX `pidin` & UI | All 3 toggles switched `290840` thread 2 `10o <-> 55f` in QNX `pidin` | PASS | Live QNX SSH `pidin` |
| `F2` | AI CPU Storm toggle x3 & clean state after reload | `ai_cycles_us` rises/drops; reload `false` | Run1 `319->14282->180`, Run2 `180->8997->267`, Run3 `267->14284->156`, `reload=false` | PASS | Live SSE + reload check |
| `F3` | `SIGKILL /dev/sr_force` x3 respawns `sensor_rm` cleanly | New PID, `respawns+1`, `reflex_core` PID unchanged, returns `NOMINAL` | Run1 `290837->1196034 (21026us)`, Run2 `->1200146 (24895us)`, Run3 `->1204226 (30529us)` | PASS | [F3_kill_sensor.png](tests/e2e/artifacts/F3_kill_sensor.png) |
| `F4` | `SIGKILL ai_planner` x3 respawns with `reflex_core` intact | New PID, `reflex_core` intact, delta shown | Run1 `290841->1208338 (resp 0->1)`, Run2 `->1220626 (1->2)`, Run3 `->1220628 (2->3)` | PASS | Live SSE + UI check |
| `F5` | Force Spike (6.0 N) x3 engages override & clears | `force > 4.5`, `mode=3->0`, banner shows & clears | Run1 `6.25N mode=3->0`, Run2 `6.28N mode=3->0`, Run3 `6.29N mode=3->0`, all banners showed & cleared | PASS | Live SSE + UI banner |
| `F6` | Reset stats x3 zeroes counters/charts, preserves PIDs/uptime | Counters & histogram zeroed (`hist==cycles`), PIDs & uptime preserved | Run1 `3501->36 hist=36 ov=0 missed=0`, Run2 `40->37 hist=37`, Run3 `37->40 hist=40`, `pids_same=True` | PASS | Live SSE + KPI check |
| `F7` | Rapid double-clicks cause no deadlocks or crashes | Telemetry advances, 0 console errors | `seq=124, rt=0, storm=1` after rapid dblclicks | PASS | Live SSE check |
| `G1` | RT Determinism honesty check (3x `SCHED_FIFO` vs 3x `SCHED_OTHER` under storm) | Consistent separation & `missed <= cycles` | `SCHED_FIFO` avg `p50=1186 µs, miss=11.3` (`0/350, 19/611, 15/617`) vs `SCHED_OTHER` avg `p50=28693 µs, miss=86.3` (`87/87, 87/87, 85/85`) | PASS | 3x3 measured QNX runs |
| `H1` | Reload mid-override preserves active override state | Banner remains visible after reload | `banner_visible=True` | PASS | Reload + DOM check |
| `H2` | Two tabs stay synchronized with zero corruption | Both tabs reflect identical toggle state | `tab1=true, tab2=true, seq=548` | PASS | Dual-page Playwright test |
| `H3` | Viewports `1920x900`, `1440x760`, `1280x720` fit with 0 scroll | `scrollH <= innerH` & `scrollW <= innerW` | `1920x900` (`900/900`), `1440x760` (`760/760`), `1280x720` (`720/720`) | PASS | Viewport layout audit |
| `H4` | Keyboard focus ring + Space/Enter toggle | Visible `solid 2px` outline & toggles state | `outline='solid 2px'`, `true->false->true` | PASS | Keyboard navigation test |
| `GLOBAL` | Zero console errors & zero HTTP 4xx/5xx across session | 0 errors | `console_errors=[]`, `failed_reqs=[]` | PASS | Playwright listener |
| `RECONNECT` | Backend kill & restart auto-reconnect (`test_reconnect.py`) | Shows disconnected state, then auto-reconnects SSE | `QNX 8.0 · QEMU LIVE` -> `BRIDGE · RECONNECTING` (`chip offline`) -> `QNX 8.0 · QEMU LIVE` | PASS | Isolated port 3011 test |
| `SOAK_5MIN` | 5-minute stability soak (`soak_5min.py`, `305 s`) | Charts update at end, `heap_delta <= 50 MB`, bounded DOM, 0 errors | `heap_delta_mb=0.0` (`9.54 MB`), `dom_delta=30` (capped at `276`), `updating_at_end=True`, `console_errors=[]` | PASS | [soak_results.json](tests/e2e/artifacts/soak_results.json), [soak_5min_end.png](tests/e2e/artifacts/soak_5min_end.png) |

**Summary:** `run_e2e.py` **26/26 PASS (0 FAIL, 0 INCONCLUSIVE)**, `test_reconnect.py` **PASS**, `soak_5min.py` **PASS**.

---

## 3. Bugs Found & Fixed (Root Causes + Diffs)

### Bug 1 — `Force Spike` button state lost on reload & desynchronized across tabs
- **Root Cause:** [`host/public/app.js`](host/public/app.js) tracked `Force Spike` locally with `let spikeActive = false;` instead of receiving QNX's `extra_force_n` in `sr_telemetry_t`, so reloading mid-override or opening a second browser tab reset the button label/state and stale `stepResult3` text lingered after clearing.
- **Fix:** Added `extra_force_n` to `sr_telemetry_t` in [`qnx/include/safereflex.h`](qnx/include/safereflex.h), populated it in [`qnx/reflex_core/main.c`](qnx/reflex_core/main.c), serialized it in [`qnx/telemetry_gw/main.c`](qnx/telemetry_gw/main.c), and drove `btnSpike` and `stepResult3` directly from `(t.extra_force_n || 0) > 0.1` in [`host/public/app.js`](host/public/app.js).

### Bug 2 — SSE disconnect rendered no offline indicator & rapid SIGKILL clicks could double-fire
- **Root Cause:** [`host/public/app.js`](host/public/app.js) had no `es.onerror` handler on `EventSource('/events')`, leaving `QNX 8.0 · QEMU LIVE` displayed when `host/server.js` stopped. `btnKillSensor` and `btnKillAi` also lacked double-click debouncing.
- **Fix:** Added `es.onerror` to switch `connPill` / `connText` to `chip offline` / `BRIDGE · RECONNECTING`, and added a 250 ms click debounce (`lastKillAt`) on the `SIGKILL` buttons.

### Bug 3 — `Reset Stats` did not zero `total_cycles`, `ipc_msg_count`, `pulse_count`, `ai_alerts`, or immediately redraw empty charts
- **Root Cause:** In [`qnx/reflex_core/main.c`](qnx/reflex_core/main.c), `if (do_reset)` only cleared `missed_deadlines`, `safe_overrides`, `max_jitter_us`, `hist`, and `jitter_ring_*`, leaving `total_cycles`, `ipc_msg_count`, `pulse_count`, and `g_shared.ai_alerts` untouched. [`host/public/app.js`](host/public/app.js) also waited for the next telemetry tick before redrawing the histogram/waveform and kept stale `stepResult3` text.
- **Fix:** Zeroed all counters in `do_reset` and added immediate zero-state redraw + `stepResult3` reset in [`host/public/app.js`](host/public/app.js).

### Bug 4 — Histogram sum exceeded `total_cycles` by +1 after reset (`53` vs `52`)
- **Root Cause:** In [`qnx/reflex_core/main.c`](qnx/reflex_core/main.c), `total_cycles++` ran *before* `if (do_reset)` (`total_cycles = 0;`), while `hist[jitter_bin_index(jitter_us)]++` executed afterward, leaving `sum(hist) == total_cycles + 1`.
- **Fix:** Moved the shared-state snapshot and `if (do_reset)` block *before* jitter calculation and `total_cycles++`, also resetting `prev_ts` to `{0, 0}` and `ai_alerts = 0`. Post-fix verification (`C2`, `F6`): `total_cycles == sum(hist)` identically (`47 == 47`, `36 == 36`, `37 == 37`, `40 == 40`).

### Bug 5 — `missed_deadlines` exceeded `total_cycles` under `SCHED_OTHER` CPU storm (`209` missed / `85` cycles = `245.9%`)
- **Root Cause:** In [`qnx/reflex_core/main.c`](qnx/reflex_core/main.c), `missed_deadlines += skipped` added `(jitter_us / SR_LOOP_PERIOD_US)` multiple skipped ticks per wake while `total_cycles` incremented by `1`, causing `missed_deadlines / total_cycles` percentages above 100% during heavy `SCHED_OTHER` starvation in `G1`.
- **Fix:** Changed `missed_deadlines += skipped;` to `missed_deadlines++;` so `missed_deadlines` counts missed control cycles consistently (`0 <= missed_deadlines <= total_cycles`; verified `87/87`, `87/87`, `85/85` in `G1`).

### Exact Minimal Diff (`git diff cc289c4 -- qnx/ host/public/`)
```diff
diff --git a/host/public/app.js b/host/public/app.js
index 5711909..9d6d817 100644
--- a/host/public/app.js
+++ b/host/public/app.js
@@ -61,7 +61,6 @@ let prevMode = -1;
 let prevPids = {};
 let prevRespawns = {};
 let recoveryTimestamps = {};
-let spikeActive = false;
 
 let fifoJitterSample = null;
 let otherJitterSample = null;
@@ -175,24 +174,30 @@ btnStorm.addEventListener('click', () => {
   addLog(next ? 'AI CPU Storm started (4 SCHED_OTHER threads)' : 'AI CPU Storm stopped', next ? 'warn' : 'ok');
 });
 
+let lastKillAt = 0;
 btnKillSensor.addEventListener('click', () => {
+  const now = Date.now();
+  if (now - lastKillAt < 250) return;
+  lastKillAt = now;
   preKillJitter = state ? state.last_jitter_us : 0;
   postCmd({ action: 'crash', target: 'sensor_rm' });
   addLog('Injected SIGKILL -> /dev/sr_force (sensor_rm)', 'crit');
 });
 
 btnKillAi.addEventListener('click', () => {
+  const now = Date.now();
+  if (now - lastKillAt < 250) return;
+  lastKillAt = now;
   preKillJitter = state ? state.last_jitter_us : 0;
   postCmd({ action: 'crash', target: 'ai_planner' });
   addLog('Injected SIGKILL -> ai_planner', 'warn');
 });
 
 btnSpike.addEventListener('click', () => {
-  spikeActive = !spikeActive;
-  postCmd({ action: 'spike', force: spikeActive ? 6.0 : 0.0 });
-  btnSpike.textContent = spikeActive ? 'Clear Force Spike' : 'Force Spike (6.0 N)';
-  btnSpike.classList.toggle('active', spikeActive);
-  addLog(spikeActive ? 'Injected 6.0 N force spike' : 'Cleared force spike', spikeActive ? 'warn' : 'ok');
+  const active = !!(state && state.extra_force_n > 0.1);
+  const nextForce = active ? 0.0 : 6.0;
+  postCmd({ action: 'spike', force: nextForce });
+  addLog(!active ? 'Injected 6.0 N force spike' : 'Cleared force spike', !active ? 'warn' : 'ok');
 });
 
 btnReset.addEventListener('click', () => {
@@ -202,6 +207,9 @@ btnReset.addEventListener('click', () => {
   fifoJitterSample = null;
   otherJitterSample = null;
   stepResult1.textContent = 'RESULT: Toggle Storm + compare SCHED_FIFO vs SCHED_OTHER';
+  stepResult3.textContent = 'RESULT: Spike force > 4.50 N to verify reflex retract';
+  drawHistogram(new Array(12).fill(0));
+  drawWaveform();
   addLog('Reset jitter & deadline counters');
 });
 
@@ -920,6 +928,10 @@ function updateUI(t) {
   setSwitchState(btnRtToggle, !!t.rt_enabled);
   setSwitchState(btnStorm, !!t.ai_storm_active, !!t.ai_storm_active);
 
+  const isSpikeOn = (t.extra_force_n || 0) > 0.1;
+  btnSpike.textContent = isSpikeOn ? 'Clear Force Spike' : 'Force Spike (6.0 N)';
+  btnSpike.classList.toggle('active', isSpikeOn);
+
   // HUD bars (bottom-left): exact values & threshold colors
   const forceN = t.force_n || 0;
   const forcePct = Math.min(100, (forceN / 6.0) * 100);
@@ -995,8 +1007,10 @@ function updateUI(t) {
     }
   }
 
-  if (spikeActive || t.safety_mode === 3) {
+  if (isSpikeOn || t.safety_mode === 3) {
     stepResult3.textContent = `RESULT: Force ${forceN.toFixed(2)} N > 4.50 N → ${modeName}`;
+  } else if (t.safety_mode === 0 && stepResult3.textContent.includes('SAFETY OVERRIDE')) {
+    stepResult3.textContent = `RESULT: Cleared → ${modeName} (${forceN.toFixed(2)} N)`;
   }
 
   const tf = getArmTransform(armSize.w, armSize.h);
@@ -1036,3 +1050,7 @@ es.addEventListener('telemetry', (e) => {
   connText.textContent = 'QNX 8.0 · QEMU LIVE';
   updateUI(JSON.parse(e.data));
 });
+es.onerror = () => {
+  connPill.className = 'chip offline';
+  connText.textContent = 'BRIDGE · RECONNECTING';
+};
diff --git a/qnx/include/safereflex.h b/qnx/include/safereflex.h
index fc626e5..f8b6413 100644
--- a/qnx/include/safereflex.h
+++ b/qnx/include/safereflex.h
@@ -203,6 +203,7 @@ typedef struct {
     float    target_x;
     float    target_y;
     float    force_n;
+    float    extra_force_n;
     float    proximity_mm;
     float    obstacle_x;
     float    obstacle_y;
diff --git a/qnx/reflex_core/main.c b/qnx/reflex_core/main.c
index 9d4c1a1..73d209d 100644
--- a/qnx/reflex_core/main.c
+++ b/qnx/reflex_core/main.c
@@ -166,18 +166,6 @@ static void *rt_safety_thread(void *arg) {
         struct timespec now_ts;
         clock_gettime(CLOCK_MONOTONIC, &now_ts);
 
-        uint32_t jitter_us = 0;
-        if (prev_ts.tv_sec != 0 || prev_ts.tv_nsec != 0) {
-            int64_t dns = (int64_t)(now_ts.tv_sec - prev_ts.tv_sec) * 1000000000LL +
-                          (int64_t)(now_ts.tv_nsec - prev_ts.tv_nsec);
-            uint32_t delta_us = (dns > 0) ? (uint32_t)(dns / 1000LL) : 0u;
-            jitter_us = (delta_us > SR_LOOP_PERIOD_US)
-                            ? (delta_us - SR_LOOP_PERIOD_US)
-                            : (SR_LOOP_PERIOD_US - delta_us);
-        }
-        prev_ts = now_ts;
-        total_cycles++;
-
         /* Snapshot control state */
         pthread_mutex_lock(&g_shared.lock);
         uint32_t req_rt = g_shared.rt_requested;
@@ -196,16 +184,35 @@ static void *rt_safety_thread(void *arg) {
         pthread_mutex_unlock(&g_shared.lock);
 
         if (do_reset) {
+            total_cycles = 0;
             missed_deadlines = 0;
             safe_overrides = 0;
+            ipc_msg_count = 0;
+            pulse_count = 1;
             max_jitter_us = 0;
+            prev_ts.tv_sec = 0;
+            prev_ts.tv_nsec = 0;
             memset(hist, 0, sizeof(hist));
+            ai_alerts = 0;
             pthread_mutex_lock(&g_shared.lock);
+            g_shared.ai_alerts = 0;
             g_shared.jitter_ring_idx = 0;
             g_shared.jitter_ring_count = 0;
             pthread_mutex_unlock(&g_shared.lock);
         }
 
+        uint32_t jitter_us = 0;
+        if (prev_ts.tv_sec != 0 || prev_ts.tv_nsec != 0) {
+            int64_t dns = (int64_t)(now_ts.tv_sec - prev_ts.tv_sec) * 1000000000LL +
+                          (int64_t)(now_ts.tv_nsec - prev_ts.tv_nsec);
+            uint32_t delta_us = (dns > 0) ? (uint32_t)(dns / 1000LL) : 0u;
+            jitter_us = (delta_us > SR_LOOP_PERIOD_US)
+                            ? (delta_us - SR_LOOP_PERIOD_US)
+                            : (SR_LOOP_PERIOD_US - delta_us);
+        }
+        prev_ts = now_ts;
+        total_cycles++;
+
         /* Live A/B RT scheduling switch (updates both thread & pulse priority) */
         if (req_rt != cur_rt) {
             cur_rt = req_rt;
@@ -327,10 +334,7 @@ static void *rt_safety_thread(void *arg) {
         uint32_t exec_us = sr_cycles_to_us(tick_end - tick_start);
 
         if (jitter_us > SR_JITTER_DEADLINE_US || exec_us > SR_LOOP_PERIOD_US) {
-            uint64_t skipped = (jitter_us > SR_LOOP_PERIOD_US)
-                                   ? (jitter_us / SR_LOOP_PERIOD_US)
-                                   : 1ULL;
-            missed_deadlines += skipped;
+            missed_deadlines++;
         }
         if (jitter_us > max_jitter_us) {
             max_jitter_us = jitter_us;
@@ -379,6 +383,7 @@ static void *rt_safety_thread(void *arg) {
         s->target_x = target_x;
         s->target_y = target_y;
         s->force_n = sensor_ok ? sensor.force_n : 0.0f;
+        s->extra_force_n = extra_force;
         s->proximity_mm = sensor_ok ? sensor.proximity_mm : -1.0f;
         s->obstacle_x = obs_x;
         s->obstacle_y = obs_y;
diff --git a/qnx/telemetry_gw/main.c b/qnx/telemetry_gw/main.c
index 446001f..1d9ecb6 100644
--- a/qnx/telemetry_gw/main.c
+++ b/qnx/telemetry_gw/main.c
@@ -210,7 +210,7 @@ static void *telemetry_client_thread(void *arg) {
             "\"sensor_connected\":%u,\"actuator_connected\":%u,\"safety_mode\":%u,"
             "\"theta1\":%.4f,\"theta2\":%.4f,\"tip_x\":%.2f,\"tip_y\":%.2f,"
             "\"target_x\":%.2f,\"target_y\":%.2f,"
-            "\"force_n\":%.3f,\"proximity_mm\":%.2f,"
+            "\"force_n\":%.3f,\"extra_force_n\":%.3f,\"proximity_mm\":%.2f,"
             "\"obstacle_x\":%.2f,\"obstacle_y\":%.2f,\"obstacle_r\":%.2f,"
             "\"obstacle_active\":%u,\"auto_patrol\":%u,"
             "\"ai_risk_score\":%.3f,\"ai_pred_force_n\":%.3f,"
@@ -236,7 +236,7 @@ static void *telemetry_client_thread(void *arg) {
             tel.sensor_connected, tel.actuator_connected, tel.safety_mode,
             tel.theta1, tel.theta2, tel.tip_x, tel.tip_y,
             tel.target_x, tel.target_y,
-            tel.force_n, tel.proximity_mm,
+            tel.force_n, tel.extra_force_n, tel.proximity_mm,
             tel.obstacle_x, tel.obstacle_y, tel.obstacle_r,
             tel.obstacle_active, tel.auto_patrol,
             tel.ai_risk_score, tel.ai_pred_force_n,
```

---

## 4. Open Issues, BLOCKED Items & DATA-CONSISTENCY Findings

1. **DATA-CONSISTENCY — Soft UI Jitter Budget (`2,500 µs`) vs QNX Hard Missed-Deadline Threshold (`16,000 µs`):**
   - `host/public/app.js` (line 37) and `host/public/index.html` (lines 134, 173) display a `BUDGET_US = 2500` (`budget 2,500 µs`) warning threshold on KPI cards, histogram coloring, and the waveform marker (`state-warn` > `2,500 µs`, `state-crit` > `16,000 µs`).
   - Meanwhile, `qnx/include/safereflex.h` defines `SR_LOOP_PERIOD_US = 10000u` (100 Hz / 10 ms) and `SR_JITTER_DEADLINE_US = 16000u` (16 ms) to accommodate QEMU user-mode software emulation on a Windows ~15.6 ms host timer tick. Consequently, `p99` can read `5,533 µs` (> `2,500 µs` soft target) while `missed_deadlines` stays `1 / 1,261 (0.1%)` because hard misses trigger only when `jitter_us > 16000 || exec_us > 10000`.
2. **BLOCKED (Physical Target Hardware):**
   - Bare-metal QNX hardware jitter (e.g., Raspberry Pi 5 at 200+ Hz without QEMU TCG timer emulation) could not be tested because only the local laptop and QEMU VM are present (`0`-hardware environment). Both `x86_64` and `aarch64le` QNX 8.0 binaries compile cleanly.
3. **Operational Note — `telemetry_gw` Supervision:**
   - `ha_guardian` monitors and respawns the 4 core binaries (`sensor_rm`, `actuator_rm`, `reflex_core`, `ai_planner`), whereas `telemetry_gw` is started from `/system/etc/startup/post_startup.sh` in the QEMU image. During one fresh `-Rebuild` boot test, `telemetry_gw` exited shortly after startup and required launching `/data/safereflex/telemetry_gw &` over SSH before tests resumed.

---

## 5. One-Command Launch & Re-Run Guide

- **Launch Full Stack (QNX 8.0 QEMU + Cockpit Bridge):**
  - Windows: `start.bat` (or `npm start`)
  - Linux/macOS: `./start.sh`
- **Run Complete E2E Verification (`test_reconnect.py` + `run_e2e.py`):**
  ```bash
  npm run test:all
  ```
- **Run Individual Suites:**
  - Functional & QNX SSH suite only: `npm run test:e2e`
  - Backend disconnect/reconnect only: `npm run test:reconnect`
  - 5-minute stability soak (~305 s): `npm run test:soak`
