#!/bin/bash
# Sample per-GPU resource usage to a CSV and print a per-GPU summary on exit.
#
# Unlike perf_monitor.sh (which records only the first card, plus docker/Triton
# counters), this script reports EVERY GPU on the box independently — the case
# that matters on a multi-GPU host (e.g. A30 with GPU0/GPU1 each pinned to its
# own Triton service). It separates the two utilisation axes that drive this
# workload:
#   sm   — compute (inference + GPU preprocess)
#   dec  — NVDEC video decode (camera count)
#   mem  — memory-controller bandwidth
#   fb   — framebuffer (VRAM) used, MB
# Read it the way the trace-triton-perf skill does:
#   sm high + dec low  -> compute-bound (inference), not decode
#   dec ~100%          -> NVDEC saturated (too many cameras decoding)
#   fb full + sm ~0    -> model loaded but idle (wasted VRAM)
#
# Usage (run on the HOST, from the repo root):
#   scripts/gpu_perf.sh [interval_seconds] [duration_seconds] [out_csv]
#   INTERVAL=2 DURATION=60 OUT=/tmp/gpu.csv scripts/gpu_perf.sh
# duration 0 (default) = run until Ctrl-C. Over SSH:
#   ssh gps@10.0.29.124 'bash -s' < scripts/gpu_perf.sh 2 60
set -u

INTERVAL="${1:-${INTERVAL:-2}}"
DURATION="${2:-${DURATION:-0}}"
OUT="${3:-${OUT:-./data/logs/gpu_$(date +%Y%m%d_%H%M%S).csv}}"

command -v nvidia-smi >/dev/null 2>&1 || { echo "[gpu_perf] nvidia-smi not found" >&2; exit 1; }
mkdir -p "$(dirname "$OUT")" 2>/dev/null

# Static per-GPU info: name + total VRAM (queried once). Indexed by GPU id.
declare -A GPU_NAME GPU_TOTAL
declare -A SUM_SM SUM_DEC SUM_MEM CNT PEAK_SM PEAK_DEC PEAK_FB
while IFS=',' read -r idx name total; do
  idx="${idx// /}"; total="${total// /}"
  GPU_NAME[$idx]="${name# }"; GPU_TOTAL[$idx]="$total"
  SUM_SM[$idx]=0; SUM_DEC[$idx]=0; SUM_MEM[$idx]=0; CNT[$idx]=0
  PEAK_SM[$idx]=0; PEAK_DEC[$idx]=0; PEAK_FB[$idx]=0
done < <(nvidia-smi --query-gpu=index,name,memory.total --format=csv,noheader,nounits)

ngpu="${#GPU_NAME[@]}"
[ "$ngpu" -eq 0 ] && { echo "[gpu_perf] no GPUs detected" >&2; exit 1; }

echo "[gpu_perf] $ngpu GPU(s): $(for i in "${!GPU_NAME[@]}"; do echo -n "[$i:${GPU_NAME[$i]}] "; done)"
echo "[gpu_perf] interval=${INTERVAL}s duration=$([ "$DURATION" -eq 0 ] && echo 'until Ctrl-C' || echo "${DURATION}s") out=$OUT"

if [ ! -f "$OUT" ]; then
  echo "ts,gpu,name,sm_pct,mem_pct,enc_pct,dec_pct,fb_used_mb,fb_total_mb" > "$OUT"
fi

print_summary() {
  echo
  printf '[gpu_perf] summary over %d sample(s):\n' "${CNT[$(echo "${!CNT[@]}" | cut -d' ' -f1)]:-0}"
  printf '  %-4s %-22s %-13s %-13s %-9s %s\n' GPU NAME 'sm% avg/pk' 'dec% avg/pk' 'mem%avg' 'fb peak'
  for i in $(echo "${!GPU_NAME[@]}" | tr ' ' '\n' | sort -n); do
    local n="${CNT[$i]}"; [ "$n" -eq 0 ] && n=1
    printf '  %-4s %-22.22s %5d /%4d   %5d /%4d   %6d   %5d/%s MB\n' \
      "$i" "${GPU_NAME[$i]}" \
      "$(( SUM_SM[$i]/n ))" "${PEAK_SM[$i]}" \
      "$(( SUM_DEC[$i]/n ))" "${PEAK_DEC[$i]}" \
      "$(( SUM_MEM[$i]/n ))" \
      "${PEAK_FB[$i]}" "${GPU_TOTAL[$i]}"
  done
  echo "[gpu_perf] csv -> $OUT"
}
trap 'print_summary; exit 0' INT TERM

printf '%-8s %-4s %5s %5s %5s %5s %s\n' time gpu 'sm%' 'dec%' 'mem%' 'enc%' 'fb(MB)'
start=$(date +%s)
while true; do
  ts=$(date -Iseconds)
  hms="${ts:11:8}"                                        # HH:MM:SS for the live line
  # One dmon snapshot covers all GPUs. Columns: gpu sm mem enc dec jpg ofa fb ...
  while read -r g sm mem enc dec _jpg _ofa fb _rest; do
    case "$g" in ''|'#'|gpu|Idx) continue;; esac          # skip header lines
    [ -z "${GPU_NAME[$g]+x}" ] && continue
    # dmon prints '-' for unsupported counters; normalise to 0.
    for v in sm mem enc dec fb; do
      eval "[ \"\$$v\" = '-' ] && $v=0"
    done
    echo "$ts,$g,${GPU_NAME[$g]},$sm,$mem,$enc,$dec,$fb,${GPU_TOTAL[$g]}" >> "$OUT"
    printf '%-8s %-4s %5s %5s %5s %5s %5s/%s\n' "$hms" "$g" "$sm" "$dec" "$mem" "$enc" "$fb" "${GPU_TOTAL[$g]}"
    SUM_SM[$g]=$(( SUM_SM[$g] + sm )); SUM_DEC[$g]=$(( SUM_DEC[$g] + dec )); SUM_MEM[$g]=$(( SUM_MEM[$g] + mem ))
    CNT[$g]=$(( CNT[$g] + 1 ))
    [ "$sm" -gt "${PEAK_SM[$g]}" ] && PEAK_SM[$g]=$sm
    [ "$dec" -gt "${PEAK_DEC[$g]}" ] && PEAK_DEC[$g]=$dec
    [ "$fb" -gt "${PEAK_FB[$g]}" ] && PEAK_FB[$g]=$fb
  done < <(nvidia-smi dmon -s um -c 1 2>/dev/null)

  if [ "$DURATION" -ne 0 ] && [ "$(( $(date +%s) - start ))" -ge "$DURATION" ]; then
    print_summary; exit 0
  fi
  sleep "$INTERVAL"
done
