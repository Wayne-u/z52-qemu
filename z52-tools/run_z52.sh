#!/usr/bin/env bash
set -euo pipefail

# Standalone Nikon Z5 II C1.20 QEMU launcher (Linux / WSL2 / macOS).
#
# Examples:
#   ./z52-tools/run_z52.sh --fw-dir /path/to/unpacked_z52
#   ./z52-tools/run_z52.sh --fw-dir /path/to/unpacked_z52 --headless --wake-hud
#   ./z52-tools/run_z52.sh --fw-dir /path/to/unpacked_z52 --fw /path/to/eg2270_full.bi --headless --wake-hud

TOOLS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
QEMU_DIR="$(cd "$TOOLS_DIR/.." && pwd)"
QEMU_BIN="${Z52_QEMU_BIN:-$QEMU_DIR/build/qemu-system-aarch64}"
PLUGIN_LOG="$QEMU_DIR/z63-tools/plugins/libz63log.so"
[[ -f "$QEMU_DIR/z63-tools/plugins/libz63log.dylib" ]] && PLUGIN_LOG="$QEMU_DIR/z63-tools/plugins/libz63log.dylib"

FW_DIR="${Z52_FW_DIR:-$QEMU_DIR/firmware}"
RUN_DIR="${Z52_RUN_DIR:-$QEMU_DIR/run_z52}"

FW=""
MCU=""
LI=""
SNOR=""
NAND=""
RAW_FILE=""
COLOR_PIPE="auto"
HEADLESS=0
WAKE_HUD=0
RESET_SETTINGS=0
VERBOSE=0
TIMEOUT_SEC=0
TRACE_CALLS=""
OUT_PNG=""
EXTRA_QEMU_ARGS=()

usage() {
  cat <<'EOF'
Usage: run_z52.sh [options] [-- extra_qemu_args...]

Options:
  --fw-dir <dir>      Directory containing eg2270_0120i0.bi, li2270_0120i0.bi, ex2270_010000.bi
  --fw <path>         Override EXPEED 7 main firmware (e.g. custom eg2270_full.bi)
  --mcu <path>        Override body MCU image (default: <fw-dir>/ex2270_010000.bi)
  --run-dir <dir>     Scratch/state directory (default: $Z52_RUN_DIR or ./run_z52)
  --snor <path>       Override base snor_user_z52.bin (auto-generated if missing)
  --nand <path>       Override base nand_z52.img (auto-provisioned if missing and li2270 exists)
  --raw <path>        Path to NZ9RAW1 sensor input (auto-generated colorchecker if missing)
  --color-pipe <mode> Live QEMU ISP color pipeline: off | auto | log | va (default: auto)
  --headless          Run without display window; dump 1024x682 screenshot to PNG
  --wake-hud          In headless mode, wait for Live View then pulse F8..F10 via QMP
  --reset-settings    Reset persisted camera settings (snor_run.bin) back to factory image
  --timeout <sec>     Stop QEMU automatically after <sec> seconds (default: 22 in --headless)
  --trace <addrs>     Enable libz63log with optional colon-separated A53 call hooks
  --out-png <path>    Output PNG path in --headless mode (default: <run-dir>/frame.png)
  --verbose           Show unfiltered QEMU stderr
  -h, --help          Show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --fw-dir)         FW_DIR="$2"; shift 2 ;;
    --fw)             FW="$2"; shift 2 ;;
    --mcu)            MCU="$2"; shift 2 ;;
    --run-dir)        RUN_DIR="$2"; shift 2 ;;
    --snor)           SNOR="$2"; shift 2 ;;
    --nand)           NAND="$2"; shift 2 ;;
    --raw)            RAW_FILE="$2"; shift 2 ;;
    --color-pipe)     COLOR_PIPE="$2"; shift 2 ;;
    --headless)       HEADLESS=1; shift ;;
    --wake-hud)       WAKE_HUD=1; HEADLESS=1; shift ;;
    --reset-settings) RESET_SETTINGS=1; shift ;;
    --timeout)        TIMEOUT_SEC="$2"; shift 2 ;;
    --trace)          TRACE_CALLS="$2"; shift 2 ;;
    --out-png)        OUT_PNG="$2"; shift 2 ;;
    --verbose)        VERBOSE=1; shift ;;
    -h|--help)        usage; exit 0 ;;
    --)               shift; EXTRA_QEMU_ARGS+=("$@"); break ;;
    *)                EXTRA_QEMU_ARGS+=("$1"); shift ;;
  esac
done

STOCK_FW="$FW_DIR/eg2270_0120i0.bi"
[[ -n "$FW" ]]       || FW="$STOCK_FW"
[[ -n "$MCU" ]]      || MCU="$FW_DIR/ex2270_010000.bi"
[[ -n "$LI" ]]       || LI="$FW_DIR/li2270_0120i0.bi"
[[ -n "$SNOR" ]]     || SNOR="$RUN_DIR/snor_user_z52.bin"
[[ -n "$NAND" ]]     || NAND="$RUN_DIR/nand_z52.img"
[[ -n "$RAW_FILE" ]] || RAW_FILE="$RUN_DIR/bars.raw"
[[ -n "$OUT_PNG" ]]  || OUT_PNG="$RUN_DIR/frame.png"

[[ -x "$QEMU_BIN" ]] || { echo "[!] QEMU binary not found: $QEMU_BIN" >&2; exit 1; }
[[ -f "$FW" ]]       || { echo "[!] Firmware not found: $FW" >&2; exit 1; }
[[ -f "$MCU" ]]      || { echo "[!] MCU image not found: $MCU" >&2; exit 1; }

mkdir -p "$RUN_DIR"

if [[ ! -f "$SNOR" ]]; then
  SNOR_SRC="$STOCK_FW"
  [[ -f "$SNOR_SRC" ]] || SNOR_SRC="$FW"
  echo "[*] Generating synthetic SNOR_USER image: $SNOR"
  python3 "$TOOLS_DIR/build_snor_user.py" --fw "$SNOR_SRC" -o "$SNOR"
fi

if [[ ! -f "$RAW_FILE" ]]; then
  echo "[*] Generating ColorChecker NZ9RAW1 input: $RAW_FILE"
  python3 "$TOOLS_DIR/make_sensor_raw.py" --chart colorchecker -o "$RAW_FILE"
fi

if [[ ! -f "$NAND" ]]; then
  [[ -f "$STOCK_FW" ]] || { echo "[!] Need stock eg2270_0120i0.bi to provision NAND: $STOCK_FW" >&2; exit 1; }
  [[ -f "$LI" ]]       || { echo "[!] Need li2270_0120i0.bi to provision NAND: $LI" >&2; exit 1; }
  echo "[*] Provisioning NAND image (one-time): $NAND"
  python3 "$TOOLS_DIR/nand_provision.py" \
    --qemu "$QEMU_BIN" --eg "$STOCK_FW" --snor-user "$SNOR" --li "$LI" --nand "$NAND"
fi

if [[ "$RESET_SETTINGS" -eq 1 || ! -f "$RUN_DIR/snor_run.bin" ]]; then
  cp "$SNOR" "$RUN_DIR/snor_run.bin"
fi
cp "$NAND" "$RUN_DIR/nand_run.img"
rm -f "$RUN_DIR/frame.ppm" "$RUN_DIR/qmp.sock" "$RUN_DIR/z52_run.log" "$RUN_DIR/z52_trace.log"

MACHINE="nikon-z63,snor-user=$RUN_DIR/snor_run.bin,nand=$RUN_DIR/nand_run.img"
MACHINE+=",mcu-image=$MCU,mcu-wires=B14=a3:2+E3=a3:3+D12=a4:3+G6=a4:7+G8=a3:12+D7=a3:7"
MACHINE+=",mcu-pins=D13=1:G7=1:E9=1:C2=0"
MACHINE+=",z9-capture=on,z9-capture-raw=$RAW_FILE"
MACHINE+=",gfx-skip-unmodelled=on,sio-sink=9:8:7:5"

if [[ "$COLOR_PIPE" != "off" ]]; then
  export Z52_COLOR_PIPE="$COLOR_PIPE"
else
  unset Z52_COLOR_PIPE || true
fi

CMD=("$QEMU_BIN" -name z52 -cpu cortex-a53 -smp 4,maxcpus=5 -bios "$FW" -serial null -monitor none)

if [[ -n "$TRACE_CALLS" ]]; then
  [[ -f "$PLUGIN_LOG" ]] || { echo "[!] libz63log not found: $PLUGIN_LOG" >&2; exit 1; }
  if [[ "$TRACE_CALLS" == "default" ]]; then
    CMD+=(-plugin "$PLUGIN_LOG,out=$RUN_DIR/z52_trace.log")
  else
    CMD+=(-plugin "$PLUGIN_LOG,out=$RUN_DIR/z52_trace.log,call=$TRACE_CALLS")
  fi
fi

if [[ "$HEADLESS" -eq 1 ]]; then
  MACHINE+=",scanout-dump=$RUN_DIR/frame.ppm"
  CMD+=(-machine "$MACHINE" -display none -qmp "unix:$RUN_DIR/qmp.sock,server,nowait" "${EXTRA_QEMU_ARGS[@]}")
  [[ "$TIMEOUT_SEC" -eq 0 ]] && TIMEOUT_SEC=22

  echo "[*] Booting Z5 II (headless, timeout=${TIMEOUT_SEC}s)..."
  echo "    FW:  $FW"
  echo "    Log: $RUN_DIR/z52_run.log"

  if [[ "$WAKE_HUD" -eq 1 ]]; then
    "${CMD[@]}" > "$RUN_DIR/z52_run.log" 2>&1 &
    QPID=$!
    trap 'kill "$QPID" 2>/dev/null || true' EXIT
    for _ in $(seq 1 $((TIMEOUT_SEC * 2))); do
      grep -qE "direct input \(live view\)|Z63_SCANOUT: first frame" "$RUN_DIR/z52_run.log" 2>/dev/null && break
      kill -0 "$QPID" 2>/dev/null || break
      sleep 0.5
    done
    sleep 2
    python3 - "$RUN_DIR/qmp.sock" <<'PY'
import sys, socket, json, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.connect(sys.argv[1])
def recv():
    b = b""
    while b"\n" not in b:
        b += s.recv(4096)
    return b.decode()
recv()
s.sendall(b'{"execute":"qmp_capabilities"}\n'); recv()
for pin in ("F8", "F9", "F10"):
    s.sendall(json.dumps({"execute":"qom-set","arguments":{"path":"/machine","property":"mcu-pins","value":f"{pin}=0"}}).encode() + b"\n"); recv()
    time.sleep(0.3)
    s.sendall(json.dumps({"execute":"qom-set","arguments":{"path":"/machine","property":"mcu-pins","value":f"{pin}=1"}}).encode() + b"\n"); recv()
    time.sleep(0.5)
time.sleep(1.5)
s.sendall(b'{"execute":"quit"}\n'); recv()
PY
    wait "$QPID" 2>/dev/null || true
  else
    timeout "$TIMEOUT_SEC" "${CMD[@]}" > "$RUN_DIR/z52_run.log" 2>&1 || true
  fi

  grep -E "SCANOUT:|stopping|Z63_GFX: first" "$RUN_DIR/z52_run.log" | tail -n 15 || true
  if [[ -n "$TRACE_CALLS" && -f "$RUN_DIR/z52_trace.log" ]]; then
    echo "=== Hook Calls ($RUN_DIR/z52_trace.log) ==="
    grep " call " "$RUN_DIR/z52_trace.log" | head -n 30 || true
  fi
  if [[ -f "$RUN_DIR/frame.ppm" ]]; then
    python3 - "$RUN_DIR/frame.ppm" "$OUT_PNG" <<'PY'
import sys, struct, zlib
f = open(sys.argv[1], 'rb')
f.readline()
line = f.readline()
while line.startswith(b'#'): line = f.readline()
w, h = map(int, line.split())
f.readline()
rgb = f.read()
def chunk(t, d):
    return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
raw = b''.join(b'\x00' + rgb[y*w*3:(y+1)*w*3] for y in range(h))
ihdr = struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)
png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b'')
open(sys.argv[2], 'wb').write(png)
print(f"[+] Saved screenshot: {sys.argv[2]} ({w}x{h})")
PY
  else
    echo "[!] No frame.ppm produced. Inspect $RUN_DIR/z52_run.log" >&2
    exit 1
  fi
else
  CMD+=(-machine "$MACHINE" -qmp "unix:$RUN_DIR/qmp.sock,server,nowait" "${EXTRA_QEMU_ARGS[@]}")
  echo "[*] Launching Z5 II interactive QEMU..."
  echo "    FW:  $FW"
  echo "    QMP: $RUN_DIR/qmp.sock"
  if [[ "$VERBOSE" -eq 1 ]]; then
    exec "${CMD[@]}"
  else
    exec "${CMD[@]}" 2> >(grep --line-buffered -vE '^(Z9_152C_CONFIG|Z9_1530_CONFIG) ' >&2)
  fi
fi
