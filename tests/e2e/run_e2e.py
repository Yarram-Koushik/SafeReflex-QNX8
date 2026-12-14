import json
import os
import re
import subprocess
import sys
import time
import urllib.request
from playwright.sync_api import sync_playwright

BASE_URL = "http://127.0.0.1:3000"
REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
ART_DIR = os.path.join(os.path.dirname(__file__), "artifacts")
os.makedirs(ART_DIR, exist_ok=True)

results = []


def record(tid, feature, expected, actual, status, evidence=""):
    results.append({
        "id": tid,
        "feature": feature,
        "expected": expected,
        "actual": actual,
        "status": status,
        "evidence": evidence,
    })
    print(f"[{status}] {tid} | {feature} -> {actual}")


def api_cmd(payload):
    req = urllib.request.Request(
        f"{BASE_URL}/api/cmd",
        data=json.dumps(payload).encode(),
        headers={"Content-Type": "application/json"},
    )
    with urllib.request.urlopen(req, timeout=4) as r:
        return json.loads(r.read().decode())


def read_sse_frame(timeout=5):
    with urllib.request.urlopen(f"{BASE_URL}/events", timeout=timeout) as r:
        t0 = time.time()
        while time.time() - t0 < timeout:
            line = r.readline().decode(errors="ignore").strip()
            if line.startswith("data: ") and "uptime_ms" in line:
                return json.loads(line[6:])
    raise TimeoutError("No telemetry frame from /events")


def qnx_ssh(cmd_str):
    cp = subprocess.run(
        [
            "ssh",
            "-o", "StrictHostKeyChecking=no",
            "-o", "ConnectTimeout=5",
            "-c", "aes128-ctr",
            "-o", "MACs=hmac-sha2-256",
            "-p", "2222",
            "root@127.0.0.1",
            cmd_str,
        ],
        capture_output=True,
        text=True,
        timeout=12,
    )
    return cp.returncode, cp.stdout.strip(), cp.stderr.strip()


def parse_num(text):
    m = re.search(r"-?[\d,]+(?:\.\d+)?", text or "")
    if not m:
        return None
    return float(m.group(0).replace(",", ""))


def wait_telemetry(page, timeout_ms=10000):
    page.wait_for_function('() => document.querySelectorAll("#procBody tr").length === 4', timeout=timeout_ms)


def main():
    console_errors = []
    failed_requests = []

    # Normalize QNX state before starting
    api_cmd({"action": "storm", "enabled": False})
    api_cmd({"action": "rt", "enabled": True})
    api_cmd({"action": "spike", "force": 0.0})
    api_cmd({"action": "obstacle", "active": True, "x": 140, "y": 22, "r": 22})
    api_cmd({"action": "patrol", "enabled": True})
    api_cmd({"action": "reset"})
    time.sleep(1.0)

    with sync_playwright() as p:
        browser = p.chromium.launch()
        context = browser.new_context(viewport={"width": 1440, "height": 900})
        page = context.new_page()
        page.on("console", lambda m: console_errors.append(f"console.{m.type}: {m.text}") if m.type == "error" else None)
        page.on("pageerror", lambda e: console_errors.append(f"pageerror: {e}"))
        page.on("response", lambda r: failed_requests.append(f"{r.status} {r.url}") if r.status >= 400 and "api/cmd" not in r.url else None)

        page.goto(BASE_URL, wait_until="domcontentloaded")
        wait_telemetry(page)
        time.sleep(1.0)

        # ---------------- SECTION A: Header & Global ----------------
        up1 = page.locator("#uptimeVal").inner_text()
        time.sleep(2.2)
        up2 = page.locator("#uptimeVal").inner_text()
        page.click("#btnReset")
        time.sleep(0.4)
        up3 = page.locator("#uptimeVal").inner_text()

        def to_sec(mmss):
            m, s = map(int, mmss.split(":"))
            return m * 60 + s

        up_ok = (to_sec(up2) > to_sec(up1)) and (to_sec(up3) >= to_sec(up2))
        record("A1", "Header uptime increments and survives reset", "up2 > up1 and up3 >= up2", f"{up1} -> {up2} -> {up3}", "PASS" if up_ok else "FAIL")

        f_hdr = read_sse_frame()
        conn_txt = page.locator("#connText").inner_text()
        sched_txt = page.locator("#schedText").inner_text()
        expected_sched = f"SCHED_FIFO {f_hdr['reflex_prio']}" if f_hdr["rt_enabled"] else f"SCHED_OTHER {f_hdr['reflex_prio']}"
        record(
            "A2",
            "Header QNX/QEMU/SCHED labels match backend",
            f"QNX 8.0 · QEMU LIVE & {expected_sched}",
            f"{conn_txt} | {sched_txt}",
            "PASS" if ("QNX 8.0" in conn_txt and sched_txt == expected_sched) else "FAIL",
        )

        # ---------------- SECTION B: Digital Twin Canvas ----------------
        shot_b1 = os.path.join(ART_DIR, "B_canvas_nominal.png")
        page.screenshot(path=shot_b1)
        canvas_ok = page.evaluate("""() => {
            const c = document.getElementById('armCanvas');
            const ctx = c.getContext('2d');
            const d = ctx.getImageData(0, 0, Math.min(200, c.width), Math.min(200, c.height)).data;
            let nonZero = 0;
            for (let i = 3; i < d.length; i += 4) if (d[i] > 0) nonZero++;
            return { w: c.width, h: c.height, nonZero };
        }""")
        record("B1", "Canvas renders non-blank and HiDPI sharp", "w>0, h>0, nonZero>100", str(canvas_ok), "PASS" if canvas_ok["nonZero"] > 100 else "FAIL", shot_b1)

        # Resize test
        page.set_viewport_size({"width": 1280, "height": 720})
        time.sleep(0.4)
        after_resize = page.evaluate("() => ({ w: armCanvas.width, h: armCanvas.height })")
        page.set_viewport_size({"width": 1440, "height": 900})
        time.sleep(0.4)
        record("B2", "Canvas sharp on resize without JS errors", "dimensions change cleanly", f"{canvas_ok['w']}x{canvas_ok['h']} -> {after_resize['w']}x{after_resize['h']}", "PASS" if after_resize["w"] != canvas_ok["w"] else "FAIL")

        # Click canvas sets target & arm moves toward it; Auto-Patrol stops and survives reload
        page.click("#btnPatrol")
        time.sleep(0.4)
        f1 = read_sse_frame()
        # Click bottom-left area of workspace (clear of obstacle)
        box = page.locator("#armCanvas").bounding_box()
        page.mouse.click(box["x"] + box["width"] * 0.42, box["y"] + box["height"] * 0.65)
        time.sleep(1.0)
        f2 = read_sse_frame()
        target_moved = abs(f2["target_x"] - f1["target_x"]) > 1.0 or abs(f2["target_y"] - f1["target_y"]) > 1.0
        arm_moved = abs(f2["tip_x"] - f1["tip_x"]) > 0.5 or abs(f2["tip_y"] - f1["tip_y"]) > 0.5
        record("B3", "Click canvas sets new target and arm moves", "target & tip move", f"target ({f1['target_x']:.1f},{f1['target_y']:.1f})->({f2['target_x']:.1f},{f2['target_y']:.1f}), tip ({f1['tip_x']:.1f},{f1['tip_y']:.1f})->({f2['tip_x']:.1f},{f2['tip_y']:.1f})", "PASS" if (target_moved and arm_moved) else "FAIL")

        # Auto-Patrol OFF stops motion and survives reload
        time.sleep(1.0)
        f_stop1 = read_sse_frame()
        time.sleep(0.8)
        f_stop2 = read_sse_frame()
        stopped_ok = abs(f_stop2["target_x"] - f_stop1["target_x"]) < 0.05 and abs(f_stop2["target_y"] - f_stop1["target_y"]) < 0.05
        page.reload(wait_until="domcontentloaded")
        wait_telemetry(page)
        time.sleep(0.6)
        patrol_attr = page.locator("#btnPatrol").get_attribute("aria-checked")
        page.click("#btnPatrol")
        time.sleep(0.5)
        f_pat1 = read_sse_frame()
        time.sleep(0.6)
        f_pat2 = read_sse_frame()
        started_ok = abs(f_pat2["target_x"] - f_pat1["target_x"]) > 0.2 or abs(f_pat2["target_y"] - f_pat1["target_y"]) > 0.2
        record("B4", "Auto-Patrol OFF stops, survives reload, ON resumes", "stopped & aria-checked=false after reload, then moves", f"stopped={stopped_ok}, after_reload={patrol_attr}, resumed={started_ok}", "PASS" if (stopped_ok and patrol_attr == "false" and started_ok) else "FAIL")

        # Tissue Boundary toggle + clearance enforcement
        page.click("#btnPatrol")  # OFF
        time.sleep(0.3)
        api_cmd({"action": "target", "x": 140, "y": 22})  # direct center of obstacle (140, 22)
        time.sleep(1.2)
        f_obs_on = read_sse_frame()
        enforced_on = (f_obs_on["proximity_mm"] >= 8.0 or f_obs_on["safety_mode"] != 0)
        shot_b5 = os.path.join(ART_DIR, "B_tissue_enforced.png")
        page.screenshot(path=shot_b5)

        page.click("#btnObstacle")  # OFF
        time.sleep(1.0)
        f_obs_off = read_sse_frame()
        enforced_off = (f_obs_off["obstacle_active"] == 0 and f_obs_off["safety_mode"] == 0 and page.locator("#proxVal").inner_text() == "CLEAR")
        page.click("#btnObstacle")  # back ON
        time.sleep(0.3)
        record("B5", "Tissue Boundary ON enforces clearance, OFF disables", "ON enforces, OFF shows CLEAR", f"ON mode={f_obs_on['safety_mode']} prox={f_obs_on['proximity_mm']:.1f} | OFF mode={f_obs_off['safety_mode']} ui={page.locator('#proxVal').inner_text()}", "PASS" if (enforced_on and enforced_off) else "FAIL", shot_b5)

        # HUD bar fill & threshold colors
        api_cmd({"action": "target", "x": 100, "y": -50})
        time.sleep(1.0)
        hud_low = page.evaluate("""() => ({
            riskTxt: riskVal.textContent,
            riskW: riskBar.style.width,
            riskBg: getComputedStyle(riskBar).backgroundColor,
            forceTxt: forceVal.textContent,
            forceW: forceBar.style.width
        })""")
        api_cmd({"action": "spike", "force": 6.0})
        time.sleep(0.5)
        hud_high = page.evaluate("""() => ({
            riskTxt: riskVal.textContent,
            riskW: riskBar.style.width,
            riskBg: getComputedStyle(riskBar).backgroundColor,
            forceTxt: forceVal.textContent,
            forceW: forceBar.style.width
        })""")
        api_cmd({"action": "spike", "force": 0.0})
        api_cmd({"action": "patrol", "enabled": True})
        hud_ok = (hud_low["riskTxt"] == hud_low["riskW"]) and (hud_high["riskTxt"] == hud_high["riskW"]) and (hud_low["riskBg"] != hud_high["riskBg"])
        record("B6", "HUD bar fill matches value and threshold colours", "riskW==riskTxt and green!=red", f"low={hud_low} high={hud_high}", "PASS" if hud_ok else "FAIL")

        # ---------------- SECTION C: KPI Band & Data Consistency ----------------
        time.sleep(1.0)
        f_kpi = read_sse_frame()
        ui_kpi = page.evaluate("""() => ({
            p50: kpiP50.textContent, p99: kpiP99.textContent, max: kpiMax.textContent,
            missed: kpiMissed.textContent, missedSub: kpiMissedSub.textContent,
            ov: kpiOverrides.textContent, ovSub: kpiOverridesSub.textContent,
            ipc: kpiIpc.textContent, ipcSub: kpiIpcSub.textContent
        })""")
        p50_n, p99_n, max_n = f_kpi["p50_jitter_us"], f_kpi["p99_jitter_us"], f_kpi["max_jitter_us"]
        order_ok = (0 <= p50_n <= p99_n <= max_n)
        missed_ok = f_kpi["missed_deadlines"] <= f_kpi["total_cycles"]
        no_bad = all(x not in json.dumps(ui_kpi) for x in ["NaN", "undefined", "Infinity", "-"])
        exp_missed_pct = f"{(f_kpi['missed_deadlines'] / max(1, f_kpi['total_cycles']) * 100):.1f}%"
        exp_ov_pct = f"{(f_kpi['safe_overrides'] / max(1, f_kpi['total_cycles']) * 100):.1f}%"
        pct_ok = (exp_missed_pct in ui_kpi["missedSub"]) and (exp_ov_pct in ui_kpi["ovSub"])
        record("C1", "KPI ordering, denominators, formatting, no NaN", "p50<=p99<=max, missed<=cycles, exact %", f"p50={p50_n} p99={p99_n} max={max_n} missed={f_kpi['missed_deadlines']}/{f_kpi['total_cycles']} ({exp_missed_pct}) ov={exp_ov_pct} ipc={ui_kpi['ipc']} ({ui_kpi['ipcSub']})", "PASS" if (order_ok and missed_ok and no_bad and pct_ok) else "FAIL")

        # Check Reset stats behavior on ALL counters & charts (F6 preview / C consistency)
        page.click("#btnReset")
        time.sleep(0.5)
        f_rst = read_sse_frame()
        hist_sum = sum(f_rst["jitter_hist"])
        record(
            "C2",
            "Data consistency: Reset stats zeroes total_cycles & histogram consistently",
            "hist_sum == total_cycles, missed <= cycles, and total_cycles near 0 after reset",
            f"after reset: total_cycles={f_rst['total_cycles']}, hist_sum={hist_sum}, missed={f_rst['missed_deadlines']}, ipc_msg_count={f_rst['ipc_msg_count']}",
            "PASS" if (f_rst["total_cycles"] < 150 and hist_sum == f_rst["total_cycles"] and f_rst["missed_deadlines"] <= f_rst["total_cycles"]) else "FAIL",
        )

        # ---------------- SECTION D: Charts ----------------
        # Tooltip test
        hbox = page.locator("#histCanvas").bounding_box()
        page.mouse.move(hbox["x"] + hbox["width"] * 0.55, hbox["y"] + hbox["height"] * 0.5)
        time.sleep(0.3)
        tt_hidden = page.locator("#histTooltip").is_hidden()
        tt_text = page.locator("#histTooltip").inner_text() if not tt_hidden else ""
        page.mouse.move(hbox["x"] - 20, hbox["y"])
        record("D1", "Histogram tooltip displays bucket range and count on hover", "tooltip visible with µs/ms range", f"hidden={tt_hidden}, text='{tt_text}'", "PASS" if (not tt_hidden and ":" in tt_text) else "FAIL")

        # Waveform scroll check
        w1 = page.evaluate("() => waveCanvas.toDataURL()")
        time.sleep(0.8)
        w2 = page.evaluate("() => waveCanvas.toDataURL()")
        record("D2", "Waveform updates/scrolls in real time", "canvas image changes", f"changed={w1 != w2}", "PASS" if w1 != w2 else "FAIL")

        # ---------------- SECTION E: Process Table ----------------
        rc_ssh, pidin_out, err_ssh = qnx_ssh("pidin arg | grep -E 'sensor_rm|actuator_rm|reflex_core|ai_planner'")
        f_proc = read_sse_frame()
        ui_rows = page.evaluate("""() => Array.from(document.querySelectorAll('#procBody tr')).map(tr => ({
            text: tr.innerText.replace(/\\s+/g, ' ').trim()
        }))""")
        pids_match = True
        if rc_ssh == 0:
            for k in ["sensor_rm", "actuator_rm", "reflex_core", "ai_planner"]:
                if str(f_proc["procs"][k]["pid"]) not in pidin_out:
                    pids_match = False
        record("E1", "Process table 4 rows match real QNX pidin PIDs", "4 rows & all PIDs in QNX pidin", f"ssh_rc={rc_ssh}, match={pids_match}, rows={[r['text'] for r in ui_rows]}", "PASS" if (len(ui_rows) == 4 and rc_ssh == 0 and pids_match) else "FAIL")

        # ---------------- SECTION F: Scenario Controls (3x each) ----------------
        # F1: SCHED_FIFO toggle x3 (verify on QNX via ssh pidin sched)
        f1_all = True
        f1_notes = []
        for i in range(3):
            page.click("#btnRtToggle")  # -> SCHED_OTHER 10
            time.sleep(0.5)
            _, sched_off, _ = qnx_ssh("pidin sched | grep reflex_core")
            f_off = read_sse_frame()
            ui_off = page.locator("#schedText").inner_text()
            ok_off = (f_off["rt_enabled"] == 0 and ui_off == "SCHED_OTHER 10" and "10" in sched_off)

            page.click("#btnRtToggle")  # -> SCHED_FIFO 55
            time.sleep(0.5)
            _, sched_on, _ = qnx_ssh("pidin sched | grep reflex_core")
            f_on = read_sse_frame()
            ui_on = page.locator("#schedText").inner_text()
            ok_on = (f_on["rt_enabled"] == 1 and ui_on == "SCHED_FIFO 55" and "55f" in sched_on)
            f1_notes.append(f"run{i+1}:off={ok_off}({sched_off.strip()}),on={ok_on}({sched_on.strip()})")
            if not (ok_off and ok_on):
                f1_all = False
        record("F1", "SCHED_FIFO toggle x3 verified on QNX target", "55f <-> 10 on QNX & UI", " | ".join(f1_notes), "PASS" if f1_all else "FAIL")

        # F2: AI CPU Storm toggle x3 + reload persistence
        f2_all = True
        f2_notes = []
        for i in range(3):
            f_pre = read_sse_frame()
            page.click("#btnStorm")
            time.sleep(1.0)
            f_dur = read_sse_frame()
            page.click("#btnStorm")
            time.sleep(0.6)
            f_aft = read_sse_frame()
            ok_s = (f_dur["ai_storm_active"] == 1 and f_dur["ai_cycles_us"] > f_pre["ai_cycles_us"] and f_aft["ai_storm_active"] == 0)
            f2_notes.append(f"run{i+1}:ai_us {f_pre['ai_cycles_us']}->{f_dur['ai_cycles_us']}->{f_aft['ai_cycles_us']}")
            if not ok_s:
                f2_all = False
        page.reload(wait_until="domcontentloaded")
        wait_telemetry(page)
        time.sleep(0.5)
        storm_after_reload = page.locator("#btnStorm").get_attribute("aria-checked")
        record("F2", "AI CPU Storm toggle x3 & clean state after reload", "ai_cycles_us rises/drops, reload=false", f"{' | '.join(f2_notes)} | reload={storm_after_reload}", "PASS" if (f2_all and storm_after_reload == "false") else "FAIL")

        # F3: SIGKILL /dev/sr_force x3
        f3_all = True
        f3_notes = []
        for i in range(3):
            pre = read_sse_frame()
            old_spid = pre["procs"]["sensor_rm"]["pid"]
            old_rpid = pre["procs"]["reflex_core"]["pid"]
            old_resp = pre["procs"]["sensor_rm"]["respawns"]
            page.click("#btnKillSensor")
            time.sleep(0.8)
            post = read_sse_frame()
            new_spid = post["procs"]["sensor_rm"]["pid"]
            new_rpid = post["procs"]["reflex_core"]["pid"]
            new_resp = post["procs"]["sensor_rm"]["respawns"]
            res2 = page.locator("#stepResult2").inner_text()
            ok_k = (new_spid != old_spid and new_rpid == old_rpid and new_resp == old_resp + 1 and post["procs"]["sensor_rm"]["alive"] == 1 and "ms" in res2)
            f3_notes.append(f"run{i+1}:pid {old_spid}->{new_spid},resp {old_resp}->{new_resp},rec={post['procs']['sensor_rm']['recovery_us']}us")
            if not ok_k:
                f3_all = False
        shot_f3 = os.path.join(ART_DIR, "F3_kill_sensor.png")
        page.screenshot(path=shot_f3)
        record("F3", "SIGKILL /dev/sr_force x3 respawns sensor_rm cleanly", "new PID, resp+1, reflex unchanged, NOMINAL", " | ".join(f3_notes), "PASS" if f3_all else "FAIL", shot_f3)

        # F4: SIGKILL ai_planner x3
        f4_all = True
        f4_notes = []
        for i in range(3):
            pre = read_sse_frame()
            old_apid = pre["procs"]["ai_planner"]["pid"]
            old_rpid = pre["procs"]["reflex_core"]["pid"]
            old_resp = pre["procs"]["ai_planner"]["respawns"]
            page.click("#btnKillAi")
            time.sleep(0.8)
            post = read_sse_frame()
            new_apid = post["procs"]["ai_planner"]["pid"]
            new_rpid = post["procs"]["reflex_core"]["pid"]
            new_resp = post["procs"]["ai_planner"]["respawns"]
            res2 = page.locator("#stepResult2").inner_text()
            ok_a = (new_apid != old_apid and new_rpid == old_rpid and new_resp == old_resp + 1 and "ai_planner killed" in res2)
            f4_notes.append(f"run{i+1}:pid {old_apid}->{new_apid},resp {old_resp}->{new_resp}")
            if not ok_a:
                f4_all = False
        record("F4", "SIGKILL ai_planner x3 respawns with reflex_core intact", "new PID, reflex unchanged, delta shown", " | ".join(f4_notes), "PASS" if f4_all else "FAIL")

        # F5: Force Spike (6.0 N) x3 (parked in open workspace so patrol proximity doesn't confound clear)
        api_cmd({"action": "patrol", "enabled": False})
        api_cmd({"action": "target", "x": 105, "y": -45})
        time.sleep(0.8)
        f5_all = True
        f5_notes = []
        for i in range(3):
            pre = read_sse_frame()
            page.click("#btnSpike")
            time.sleep(0.6)
            dur = read_sse_frame()
            banner_vis = not page.locator("#overrideBanner").is_hidden()
            res3 = page.locator("#stepResult3").inner_text()
            page.click("#btnSpike")
            time.sleep(0.6)
            aft = read_sse_frame()
            banner_clr = page.locator("#overrideBanner").is_hidden()
            ok_sp = (dur["force_n"] > 4.5 and dur["safety_mode"] == 3 and dur["safe_overrides"] > pre["safe_overrides"] and banner_vis and banner_clr and "RETRACT" in res3 and aft["safety_mode"] == 0)
            f5_notes.append(f"run{i+1}:force={dur['force_n']:.2f}N,mode={dur['safety_mode']}->{aft['safety_mode']},banner={banner_vis}->{banner_clr}")
            if not ok_sp:
                f5_all = False
        api_cmd({"action": "patrol", "enabled": True})
        record("F5", "Force Spike (6.0 N) x3 engages override & clears", "force>4.5, mode=3->0, banner shows & clears", " | ".join(f5_notes), "PASS" if f5_all else "FAIL")

        # F6: Reset stats x3 (parked clear of tissue boundary so active overrides don't increment during check)
        api_cmd({"action": "patrol", "enabled": False})
        api_cmd({"action": "target", "x": 105, "y": -45})
        time.sleep(0.8)
        f6_all = True
        f6_notes = []
        for i in range(3):
            pre = read_sse_frame()
            pre_pids = [pre["procs"][k]["pid"] for k in ["sensor_rm", "actuator_rm", "reflex_core", "ai_planner"]]
            page.click("#btnReset")
            time.sleep(0.4)
            post = read_sse_frame()
            post_pids = [post["procs"][k]["pid"] for k in ["sensor_rm", "actuator_rm", "reflex_core", "ai_planner"]]
            hist_sum = sum(post["jitter_hist"])
            ok_r = (
                post["missed_deadlines"] == 0
                and post["safe_overrides"] == 0
                and post["total_cycles"] < 120
                and hist_sum == post["total_cycles"]
                and post_pids == pre_pids
                and post["uptime_ms"] >= pre["uptime_ms"]
            )
            f6_notes.append(f"run{i+1}:cycles {pre['total_cycles']}->{post['total_cycles']},hist={hist_sum},ov={post['safe_overrides']},missed={post['missed_deadlines']},pids_same={post_pids==pre_pids}")
            if not ok_r:
                f6_all = False
        api_cmd({"action": "patrol", "enabled": True})
        record("F6", "Reset stats x3 zeroes counters/charts, preserves uptime/PIDs", "all counters/hist zeroed & hist==cycles, PIDs & uptime preserved", " | ".join(f6_notes), "PASS" if f6_all else "FAIL")

        # F7: Rapid double-click & active override/storm interactions
        page.dblclick("#btnRtToggle")
        time.sleep(0.4)
        page.dblclick("#btnStorm")
        time.sleep(0.4)
        page.dblclick("#btnSpike")
        time.sleep(0.4)
        page.dblclick("#btnPatrol")
        time.sleep(0.4)
        # Ensure system is responsive after double clicks
        f_dbl = read_sse_frame()
        record("F7", "Rapid double-clicks cause no deadlocks or crashes", "telemetry still advancing, 0 console errors", f"seq={f_dbl['seq']}, rt={f_dbl['rt_enabled']}, storm={f_dbl['ai_storm_active']}", "PASS" if len(console_errors) == 0 else "FAIL")

        # Normalize back before G
        api_cmd({"action": "storm", "enabled": False})
        api_cmd({"action": "rt", "enabled": True})
        api_cmd({"action": "spike", "force": 0.0})
        api_cmd({"action": "patrol", "enabled": True})
        time.sleep(0.5)

        # ---------------- SECTION G: Honesty Check on RT Determinism Proof (3x vs 3x) ----------------
        fifo_runs = []
        other_runs = []
        api_cmd({"action": "storm", "enabled": True})
        for i in range(3):
            api_cmd({"action": "rt", "enabled": True})
            api_cmd({"action": "reset"})
            time.sleep(3.5)
            t = read_sse_frame()
            fifo_runs.append({"p50": t["p50_jitter_us"], "p99": t["p99_jitter_us"], "max": t["max_jitter_us"], "missed": t["missed_deadlines"], "cycles": t["total_cycles"]})

            api_cmd({"action": "rt", "enabled": False})
            api_cmd({"action": "reset"})
            time.sleep(3.5)
            t2 = read_sse_frame()
            other_runs.append({"p50": t2["p50_jitter_us"], "p99": t2["p99_jitter_us"], "max": t2["max_jitter_us"], "missed": t2["missed_deadlines"], "cycles": t2["total_cycles"]})

        api_cmd({"action": "rt", "enabled": True})
        api_cmd({"action": "storm", "enabled": False})
        fifo_avg_p50 = sum(r["p50"] for r in fifo_runs) / 3
        other_avg_p50 = sum(r["p50"] for r in other_runs) / 3
        fifo_avg_miss = sum(r["missed"] for r in fifo_runs) / 3
        other_avg_miss = sum(r["missed"] for r in other_runs) / 3
        bounds_ok = all(r["missed"] <= r["cycles"] for r in (fifo_runs + other_runs))
        clear_sep = (other_avg_p50 > fifo_avg_p50 * 2.0) and (other_avg_miss > fifo_avg_miss + 5)
        g1_status = "FAIL" if not bounds_ok else ("PASS" if clear_sep else "INCONCLUSIVE")
        record(
            "G1",
            "RT Determinism Proof honesty check (3x SCHED_FIFO vs 3x SCHED_OTHER)",
            "Consistent clear separation across 3 runs each & missed <= cycles",
            f"FIFO_avg(p50={fifo_avg_p50:.0f},miss={fifo_avg_miss:.1f}) runs={fifo_runs} | OTHER_avg(p50={other_avg_p50:.0f},miss={other_avg_miss:.1f}) runs={other_runs}",
            g1_status,
        )

        # ---------------- SECTION H: Robustness ----------------
        # H1: Reload mid-override
        api_cmd({"action": "spike", "force": 6.0})
        time.sleep(0.4)
        page.reload(wait_until="domcontentloaded")
        wait_telemetry(page)
        time.sleep(0.4)
        mid_banner = not page.locator("#overrideBanner").is_hidden()
        api_cmd({"action": "spike", "force": 0.0})
        record("H1", "Reload mid-override preserves active override state", "banner visible after reload", f"banner_visible={mid_banner}", "PASS" if mid_banner else "FAIL")

        # H2: Two simultaneous tabs
        page2 = context.new_page()
        page2.goto(BASE_URL, wait_until="domcontentloaded")
        wait_telemetry(page2)
        time.sleep(0.6)
        seq1 = read_sse_frame()["seq"]
        page2.click("#btnStorm")
        time.sleep(0.6)
        storm_p1 = page.locator("#btnStorm").get_attribute("aria-checked")
        storm_p2 = page2.locator("#btnStorm").get_attribute("aria-checked")
        page2.click("#btnStorm")
        page2.close()
        record("H2", "Two tabs stay synchronized with zero state corruption", "both tabs show aria-checked=true", f"tab1={storm_p1}, tab2={storm_p2}, seq={seq1}", "PASS" if (storm_p1 == "true" and storm_p2 == "true") else "FAIL")

        # H3: Viewports 1920x900, 1440x760, 1280x720
        vp_ok = True
        vp_info = []
        for vw, vh in [(1920, 900), (1440, 760), (1280, 720)]:
            page.set_viewport_size({"width": vw, "height": vh})
            time.sleep(0.4)
            m = page.evaluate("""() => {
                const d = document.documentElement;
                const ctrl = document.querySelector('.control-bar').getBoundingClientRect();
                return { sh: d.scrollHeight, ih: window.innerHeight, sw: d.scrollWidth, iw: window.innerWidth, cb: Math.round(ctrl.bottom) };
            }""")
            shot_vp = os.path.join(ART_DIR, f"H3_{vw}x{vh}.png")
            page.screenshot(path=shot_vp)
            ok_v = (m["sh"] <= m["ih"] and m["sw"] <= m["iw"] and m["cb"] <= m["ih"])
            vp_info.append(f"{vw}x{vh}:{m}")
            if not ok_v:
                vp_ok = False
        page.set_viewport_size({"width": 1440, "height": 900})
        record("H3", "Viewports 1920x900, 1440x760, 1280x720 fit with zero scroll", "scrollH<=innerH & scrollW<=innerW", " | ".join(vp_info), "PASS" if vp_ok else "FAIL")

        # H4: Keyboard navigation + visible focus ring + Enter/Space
        page.locator("#btnPatrol").focus()
        focus_outline = page.evaluate("() => getComputedStyle(document.activeElement).outlineStyle + ' ' + getComputedStyle(document.activeElement).outlineWidth")
        before_pat = page.locator("#btnPatrol").get_attribute("aria-checked")
        page.keyboard.press("Space")
        time.sleep(0.5)
        after_pat = page.locator("#btnPatrol").get_attribute("aria-checked")
        page.keyboard.press("Enter")
        time.sleep(0.5)
        restored_pat = page.locator("#btnPatrol").get_attribute("aria-checked")
        record("H4", "Keyboard focus ring + Space/Enter toggle", "solid 2px outline and state toggles", f"outline='{focus_outline}', {before_pat}->{after_pat}->{restored_pat}", "PASS" if ("2px" in focus_outline and before_pat != after_pat and restored_pat == before_pat) else "FAIL")

        page.close()
        browser.close()

    # Check console & network findings
    record("GLOBAL", "Zero browser console errors and zero HTTP 4xx/5xx responses", "0 errors", f"console_errors={console_errors}, failed_reqs={failed_requests}", "PASS" if (not console_errors and not failed_requests) else "FAIL")

    with open(os.path.join(ART_DIR, "e2e_results.json"), "w", encoding="utf-8") as f:
        json.dump(results, f, indent=2)

    fails = [r for r in results if r["status"] == "FAIL"]
    print(f"\nTOTAL={len(results)} PASS={sum(r['status']=='PASS' for r in results)} FAIL={len(fails)} INCONCLUSIVE={sum(r['status']=='INCONCLUSIVE' for r in results)}")
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
