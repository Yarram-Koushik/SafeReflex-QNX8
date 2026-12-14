#!/usr/bin/env bash
set -euo pipefail
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"

echo "[SafeReflex] Starting QNX 8.0 QEMU target..."
qemu-system-x86_64 \
  -smp 2 -cpu max -m 1024 \
  -drive file=vm/output/disk-qemu.vmdk,if=ide,id=drv0 \
  -netdev user,id=net0,hostfwd=tcp::2222-:22,hostfwd=tcp::7777-:7777,hostfwd=tcp::7778-:7778 \
  -device virtio-net-pci,netdev=net0 \
  -kernel vm/output/ifs.bin \
  -display none -monitor none -serial file:vm/output/qemu-serial.log &
QEMU_PID=$!

cleanup() {
  kill "$QEMU_PID" 2>/dev/null || true
}
trap cleanup EXIT

echo "[SafeReflex] Starting Cockpit bridge on http://127.0.0.1:3000 ..."
node "$ROOT/host/server.js"
