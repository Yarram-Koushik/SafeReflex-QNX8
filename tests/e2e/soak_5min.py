import json
import os
import sys
import time
from playwright.sync_api import sync_playwright

BASE_URL = "http://127.0.0.1:3000"
DURATION_SEC = int(os.environ.get("SOAK_SECONDS", "305"))
ART_DIR = os.path.join(os.path.dirname(__file__), "artifacts")
os.makedirs(ART_DIR, exist_ok=True)


def main():
    console_errors = []
    with sync_playwright() as p:
        browser = p.chromium.launch()
        page = browser.new_page(viewport={"width": 1440, "height": 900})
        page.on("console", lambda m: console_errors.append(f"console.{m.type}: {m.text}") if m.type == "error" else None)
        page.on("pageerror", lambda e: console_errors.append(f"pageerror: {e}"))
        page.goto(BASE_URL, wait_until="domcontentloaded")
        page.wait_for_function('() => document.querySelectorAll("#procBody tr").length === 4', timeout=10000)
        time.sleep(2.0)

        def snap():
            return page.evaluate("""() => ({
                domNodes: document.querySelectorAll('*').length,
                logLen: document.getElementById('eventLog').children.length,
                heapMB: performance.memory ? +(performance.memory.usedJSHeapSize / 1048576).toFixed(2) : null,
                uptime: document.getElementById('uptimeVal').textContent,
                ipc: document.getElementById('kpiIpcSub').textContent,
                waveHash: document.getElementById('waveCanvas').toDataURL().slice(-40),
                histHash: document.getElementById('histCanvas').toDataURL().slice(-40)
            })""")

        s0 = snap()
        print("T=0s:", s0)
        samples = [s0]
        elapsed = 0
        while elapsed < DURATION_SEC:
            step = min(30, DURATION_SEC - elapsed)
            time.sleep(step)
            elapsed += step
            st = snap()
            samples.append(st)
            print(f"T={elapsed}s:", st)

        # Confirm charts keep updating at the end of the soak
        time.sleep(1.5)
        s_end = snap()
        page.screenshot(path=os.path.join(ART_DIR, "soak_5min_end.png"))
        browser.close()

    heap_delta = (s_end["heapMB"] - s0["heapMB"]) if (s_end["heapMB"] is not None and s0["heapMB"] is not None) else 0
    dom_delta = s_end["domNodes"] - s0["domNodes"]
    updating = (s_end["waveHash"] != samples[-2]["waveHash"]) and (s_end["ipc"] != s0["ipc"])
    ok = updating and heap_delta <= 50.0 and dom_delta <= 40 and not console_errors

    report = {
        "duration_s": DURATION_SEC,
        "start": s0,
        "end": s_end,
        "heap_delta_mb": round(heap_delta, 2),
        "dom_delta": dom_delta,
        "updating_at_end": updating,
        "console_errors": console_errors,
        "status": "PASS" if ok else "FAIL",
    }
    with open(os.path.join(ART_DIR, "soak_results.json"), "w", encoding="utf-8") as f:
        json.dump(report, f, indent=2)
    print("SOAK SUMMARY:", json.dumps(report, indent=2))
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
