#!/usr/bin/env bash
set -euo pipefail

# Smoke test for Nikon Z5 II C1.20 QEMU:
#   1. Verify SHA256SUMS in <fw-dir>
#   2. Boot stock firmware (eg2270_0120i0.bi) headless + wake HUD + verify frame.png
#   3. Optional: boot custom firmware (--custom-fw <eg2270_full.bi>) headless + wake HUD

TOOLS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
QEMU_DIR="$(cd "$TOOLS_DIR/.." && pwd)"

FW_DIR=""
CUSTOM_FW=""
RUN_DIR=""

usage() {
  echo "Usage: smoke.sh --fw-dir <unpacked_z52_dir> [--custom-fw <eg2270_full.bi>] [--run-dir <dir>]"
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --fw-dir)    FW_DIR="$2"; shift 2 ;;
    --custom-fw) CUSTOM_FW="$2"; shift 2 ;;
    --run-dir)   RUN_DIR="$2"; shift 2 ;;
    -h|--help)   usage; exit 0 ;;
    *)           echo "Unknown option: $1" >&2; usage; exit 1 ;;
  esac
done

[[ -n "$FW_DIR" ]] || { echo "[!] --fw-dir is required" >&2; usage; exit 1; }
[[ -n "$RUN_DIR" ]] || RUN_DIR="$(mktemp -d)"

echo "== [1/3] Checking SHA256SUMS in $FW_DIR =="
(cd "$FW_DIR" && sha256sum -c "$QEMU_DIR/SHA256SUMS")

echo "== [2/3] Smoke test: stock firmware (eg2270_0120i0.bi) =="
"$TOOLS_DIR/run_z52.sh" --fw-dir "$FW_DIR" --run-dir "$RUN_DIR" \
  --headless --wake-hud --timeout 35 --out-png "$RUN_DIR/stock_frame.png"
grep -q "Z63_SCANOUT: first frame" "$RUN_DIR/z52_run.log"
grep -q "direct input (live view)" "$RUN_DIR/z52_run.log"
[[ -s "$RUN_DIR/stock_frame.png" ]]
echo "[PASS] Stock firmware booted to Live View and dumped stock_frame.png"

if [[ -n "$CUSTOM_FW" ]]; then
  echo "== [3/3] Smoke test: custom firmware ($CUSTOM_FW) =="
  "$TOOLS_DIR/run_z52.sh" --fw-dir "$FW_DIR" --fw "$CUSTOM_FW" --run-dir "$RUN_DIR" \
    --headless --wake-hud --timeout 35 --out-png "$RUN_DIR/custom_frame.png"
  grep -q "Z63_SCANOUT: first frame" "$RUN_DIR/z52_run.log"
  grep -q "direct input (live view)" "$RUN_DIR/z52_run.log"
  [[ -s "$RUN_DIR/custom_frame.png" ]]
  echo "[PASS] Custom firmware booted to Live View and dumped custom_frame.png"
else
  echo "== [3/3] Skipped custom firmware (pass --custom-fw to test) =="
fi
