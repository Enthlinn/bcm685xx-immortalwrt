#!/usr/bin/env bash
# Host-side ARP/ICMP injector + pktmon evidence wrapper for BGW320 M7.
# Runs inject_arp.ps1 through Windows PowerShell 5.1 (ASCII-only script),
# saves pktmon ETL/decoded text and report under port/owrt-test/logs/.
# Does not touch the board; does not depend on Windows firewall inbound ICMP.
set -euo pipefail

REPO_ROOT="/home/enthlinn/BGW320"
SCRIPT_DIR="$REPO_ROOT/port/owrt-test"
PS1_SRC="$SCRIPT_DIR/inject_arp.ps1"
PS_EXE="/mnt/c/Windows/System32/WindowsPowerShell/v1.0/powershell.exe"
LOG_DIR="$SCRIPT_DIR/logs"

TARGET="192.168.1.254"
SOURCE="192.168.1.100"
REPEAT="3"
TIMEOUT_MS="500"
DELAY_MS="300"
EXPECT_MAC="20:78:52:c9:7d:37"
IFINDEX=""
MAC=""
COMP_ID=""
OUT_WIN='C:\temp\m7-arp'
TAG=""
NO_PKTMON=0
SKIP_PING=0
SKIP_SENDARP=0

usage() {
  cat <<'EOF'
Usage: inject_arp.sh [options]

Sends ARP requests (SendARP + ping trigger) from the selected Windows NIC to
TARGET, clearing the selected-interface neighbor entry first, and captures ARP
traffic with pktmon. Board/host replies are shown in arp -a <SOURCE>, neighbor
state, SendARP rc/MAC, and decoded pktmon ARP lines. A temporary /32 route
forces egress through the selected adapter and is removed afterwards.

Options:
  -t, --target-ip IP      target IPv4 (default 192.168.1.254; board Linux br-lan is often 192.168.1.1)
  -s, --source-ip IP      host IPv4 on selected NIC (default 192.168.1.100, Realtek PCIe/eth0)
  -i, --ifindex N         Windows interface index (overrides source-ip lookup)
  -m, --mac MAC           select NIC by MAC (e.g. 00-E0-4C-68-00-20 for USB/eth1)
  -c, --comp-id N         pktmon component id (auto by adapter MAC if omitted)
  -n, --repeat N          trigger repetitions (default 3)
  -w, --timeout-ms N      ping wait per trigger ms (default 500)
  -d, --delay-ms N        wait after each trigger ms (default 300)
      --expect-mac MAC    expected board MAC (default 20:78:52:c9:7d:37; pass '' to disable)
      --no-pktmon         skip pktmon capture (SendARP/ping/arp only)
      --skip-ping         SendARP only
      --skip-send-arp     ping trigger only
      --out-dir-win DIR   Windows scratch dir (default C:\temp\m7-arp)
      --log-dir DIR       WSL evidence dir (default port/owrt-test/logs)
      --tag TAG           evidence filename prefix (default m7-arp-<timestamp>)
  -h, --help              show this help

Examples:
  # default: Realtek PCIe 192.168.1.100 -> board ONT/eth0
  bash port/owrt-test/inject_arp.sh -t 192.168.1.254 -s 192.168.1.100
  # via Realtek USB 192.168.1.104 -> board ETH1 5GbE
  bash port/owrt-test/inject_arp.sh -t 192.168.1.254 -s 192.168.1.104 --expect-mac 20:78:52:c9:7d:37
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    -t|--target-ip) TARGET="$2"; shift 2 ;;
    -s|--source-ip) SOURCE="$2"; shift 2 ;;
    -i|--ifindex) IFINDEX="$2"; shift 2 ;;
    -m|--mac) MAC="$2"; shift 2 ;;
    -c|--comp-id) COMP_ID="$2"; shift 2 ;;
    -n|--repeat) REPEAT="$2"; shift 2 ;;
    -w|--timeout-ms) TIMEOUT_MS="$2"; shift 2 ;;
    -d|--delay-ms) DELAY_MS="$2"; shift 2 ;;
    --expect-mac) EXPECT_MAC="$2"; shift 2 ;;
    --no-pktmon) NO_PKTMON=1; shift ;;
    --skip-ping) SKIP_PING=1; shift ;;
    --skip-send-arp) SKIP_SENDARP=1; shift ;;
    --out-dir-win) OUT_WIN="$2"; shift 2 ;;
    --log-dir) LOG_DIR="$2"; shift 2 ;;
    --tag) TAG="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
done

if [[ -z "$EXPECT_MAC" ]]; then
  EXPECT_MAC="none"
fi
if [[ -z "$TAG" ]]; then
  TAG="m7-arp-$(date +%Y%m%d-%H%M%S)"
fi

win_to_unix() {
  local p="$1"
  p="${p//\\//}"
  if [[ "$p" =~ ^([A-Za-z]):/(.*)$ ]]; then
    local drive="${BASH_REMATCH[1],,}"
    echo "/mnt/$drive/${BASH_REMATCH[2]}"
  else
    echo "$p"
  fi
}

OUT_UNIX="$(win_to_unix "$OUT_WIN")"
mkdir -p "$OUT_UNIX" "$LOG_DIR"
cp "$PS1_SRC" "$OUT_UNIX/inject_arp.ps1"

TMP_OUT="$(mktemp)"
PS_ARGS=(-NoProfile -ExecutionPolicy Bypass -File "$OUT_WIN\\inject_arp.ps1"
  -TargetIp "$TARGET" -SourceIp "$SOURCE" -Repeat "$REPEAT"
  -TimeoutMs "$TIMEOUT_MS" -DelayMs "$DELAY_MS" -OutDir "$OUT_WIN"
  -ExpectMac "$EXPECT_MAC")
[[ -n "$IFINDEX" ]] && PS_ARGS+=(-IfIndex "$IFINDEX")
[[ -n "$MAC" ]] && PS_ARGS+=(-MacAddress "$MAC")
[[ -n "$COMP_ID" ]] && PS_ARGS+=(-CompId "$COMP_ID")
[[ "$NO_PKTMON" -eq 1 ]] && PS_ARGS+=(-NoPktmon)
[[ "$SKIP_PING" -eq 1 ]] && PS_ARGS+=(-SkipPing)
[[ "$SKIP_SENDARP" -eq 1 ]] && PS_ARGS+=(-SkipSendArp)

echo "[inject_arp] $(date '+%F %T') target=$TARGET source=$SOURCE repeat=$REPEAT pktmon=$((1-NO_PKTMON))"
set +e
"$PS_EXE" "${PS_ARGS[@]}" 2>&1 | tee "$TMP_OUT"
RC=${PIPESTATUS[0]}
set -e

cp "$TMP_OUT" "$LOG_DIR/$TAG-console.txt"
if [[ -f "$OUT_UNIX/host-report.txt" ]]; then
  cp "$OUT_UNIX/host-report.txt" "$LOG_DIR/$TAG-report.txt"
fi

extract_field() {
  local key="$1"
  sed -n "s/^${key}=//p" "$TMP_OUT" | tail -1 | tr -d '\r'
}

ETL_WIN="$(extract_field PKTMON_ETL || true)"
TXT_WIN="$(extract_field PKTMON_TXT || true)"
UTF8_WIN="$(extract_field PKTMON_UTF8 || true)"
if [[ -n "$ETL_WIN" ]]; then
  ETL_UNIX="$(win_to_unix "$ETL_WIN")"
  [[ -f "$ETL_UNIX" ]] && cp "$ETL_UNIX" "$LOG_DIR/$TAG.etl"
fi
if [[ -n "$TXT_WIN" ]]; then
  TXT_UNIX="$(win_to_unix "$TXT_WIN")"
  [[ -f "$TXT_UNIX" ]] && cp "$TXT_UNIX" "$LOG_DIR/$TAG-pktmon-utf16le.txt"
fi
if [[ -n "$UTF8_WIN" ]]; then
  UTF8_UNIX="$(win_to_unix "$UTF8_WIN")"
  [[ -f "$UTF8_UNIX" ]] && cp "$UTF8_UNIX" "$LOG_DIR/$TAG-pktmon.txt"
fi

{
  echo "tag=$TAG"
  echo "rc=$RC"
  echo "target=$TARGET source=$SOURCE expect_mac=$EXPECT_MAC"
  grep -E '^(ADAPTER |ADAPTER_IPV4=|SOURCE_IP_ASSIGNED=|PKTMON_COMP=|ROUTE_CREATED|ROUTE_SELECTED |ITER [0-9]+ |PKTMON_ARP_REQUESTS=|EXPECT_MAC=|NEIGHBOR_SELECTED_AFTER |PKTMON_ETL=|PKTMON_UTF8=|HOST_INJECT_RC=|ERROR:)' "$TMP_OUT" | tr -d '\r' || true
} > "$LOG_DIR/$TAG-summary.txt"

echo "[inject_arp] rc=$RC tag=$TAG"
echo "[inject_arp] evidence: $LOG_DIR/$TAG-summary.txt"
exit "$RC"
