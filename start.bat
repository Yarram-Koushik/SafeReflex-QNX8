@echo off
setlocal
set ROOT=%~dp0
cd /d "%ROOT%"

echo [SafeReflex] Starting QNX 8.0 QEMU target in background window...
start "SafeReflex QNX 8.0 QEMU" cmd /k "powershell -ExecutionPolicy Bypass -File "%ROOT%scripts\run_qnx.ps1""

echo [SafeReflex] Waiting 4 seconds for QEMU boot, then starting Cockpit bridge on http://127.0.0.1:3000 ...
timeout /t 4 /nobreak >nul
start "SafeReflex Cockpit" cmd /k "node "%ROOT%host\server.js""

echo [SafeReflex] Launched. Open http://127.0.0.1:3000 in your browser.
