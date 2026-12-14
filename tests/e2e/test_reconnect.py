import json
import os
import subprocess
import sys
import time
import urllib.request
from playwright.sync_api import sync_playwright

PORT = 3011
BASE_URL = f"http://127.0.0.1:{PORT}"
REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SERVER_JS = os.path.join(REPO_ROOT, "host", "server.js")


def start_bridge():
    env = os.environ.copy()
    env["PORT"] = str(PORT)
    return subprocess.Popen(
        ["node", SERVER_JS],
        cwd=REPO_ROOT,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )


def wait_port_up(timeout=8):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            with urllib.request.urlopen(BASE_URL, timeout=1) as r:
                if r.status == 200:
                    return True
        except Exception:
            time.sleep(0.2)
    return False


def main():
    srv = start_bridge()
    assert wait_port_up(), "Failed to start test bridge on port 3011"
    try:
        with sync_playwright() as p:
            browser = p.chromium.launch()
            page = browser.new_page(viewport={"width": 1440, "height": 900})
            page.goto(BASE_URL, wait_until="domcontentloaded")
            page.wait_for_function('() => document.querySelectorAll("#procBody tr").length === 4', timeout=10000)
            time.sleep(0.6)
            before_conn = page.locator("#connText").inner_text()
            before_seq_up = page.locator("#kpiIpcSub").inner_text()

            # Kill backend while UI is open
            srv.terminate()
            srv.wait(timeout=5)
            time.sleep(1.5)
            disc_conn = page.locator("#connText").inner_text()
            disc_cls = page.locator("#connPill").get_attribute("class")

            # Restart backend and wait for EventSource auto-reconnect
            srv = start_bridge()
            assert wait_port_up(), "Failed to restart test bridge"
            page.wait_for_function(
                '() => document.getElementById("connText").textContent.includes("LIVE")',
                timeout=12000,
            )
            time.sleep(1.0)
            re_conn = page.locator("#connText").inner_text()
            re_seq_up = page.locator("#kpiIpcSub").inner_text()
            browser.close()

        print(json.dumps({
            "before_conn": before_conn,
            "disc_conn": disc_conn,
            "disc_cls": disc_cls,
            "re_conn": re_conn,
            "before_ipc": before_seq_up,
            "after_ipc": re_seq_up,
        }, indent=2))
        ok = ("LIVE" in before_conn) and ("LIVE" not in disc_conn) and ("offline" in (disc_cls or "")) and ("LIVE" in re_conn)
        sys.exit(0 if ok else 1)
    finally:
        if srv.poll() is None:
            srv.terminate()
            srv.wait(timeout=5)


if __name__ == "__main__":
    main()
