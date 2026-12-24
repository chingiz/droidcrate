#!/usr/bin/env bash
# bench/bench.sh <sim|box|native|emu> [boot|perf|limits|all]
#
# Benchmarks one backend and runs the droidsim-limitation probes on it.
#   boot    time from command to a usable adb serial (several variants per backend)
#   perf    APK install, cold activity start, `am instrument` round trip, idle CPU and memory, disk
#   limits  LimitsProbeTest from the TestingDroidSim project, one method per limitation
#
# Run one backend at a time with the others stopped, so they don't compete for RAM.
# Results are appended to bench/results/{boot,perf,limits}.tsv; raw output goes to bench/results/logs/.
# Needs bash 3.2+ and perl (both ship with macOS).
set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DROIDCRATE="$HERE/../droidcrate"
PROJECT="${PROJECT:-$HOME/AndroidStudioProjects/TestingDroidSim}"
APK="$PROJECT/app/build/outputs/apk/debug/app-debug.apk"
TEST_APK="$PROJECT/app/build/outputs/apk/androidTest/debug/app-debug-androidTest.apk"
PKG=com.example.testingdroidsim
RUNNER="$PKG.test/androidx.test.runner.AndroidJUnitRunner"
PROBE="$PKG.LimitsProbeTest"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
AVD="${AVD:-Medium_Phone_API_37.0}"
EMU_PORT=5570
RUNS="${RUNS:-3}"
OUT="${BENCH_OUT:-$HERE/results}"; LOGS="$OUT/logs"
mkdir -p "$LOGS"

backend="${1:-}"; what="${2:-all}"
case "$backend" in sim|box|native|emu) ;; *) echo "usage: bench.sh sim|box|native|emu [boot|perf|limits|all]" >&2; exit 2 ;; esac
[[ -f "$APK" && -f "$TEST_APK" ]] || { echo "build first: (cd $PROJECT && ./gradlew :app:assembleDebug :app:assembleDebugAndroidTest)" >&2; exit 2; }

# ---------- helpers ----------
now()     { perl -MTime::HiRes=time -e 'printf "%.3f\n", time'; }
since()   { perl -e 'printf "%.2f\n", $ARGV[1] - $ARGV[0]' "$1" "$(now)"; }
note()    { echo "[$backend] $*" >&2; }
tmo()     { perl -e 'alarm shift @ARGV; exec @ARGV' "$@"; }   # tmo SECONDS cmd...  (exit 142 on timeout)
tree()    { local p="$1" c; echo "$p"; for c in $(pgrep -P "$p"); do tree "$c"; done; }
row()     { local f="$1"; shift; local IFS=$'\t'; echo "$*" | tee -a "$OUT/$f.tsv"; }
boot_row(){ row boot "$backend" "$@"; }            # variant seconds [cpu core-seconds spent booting]
perf_row(){ row perf "$backend" "$1" "$2"; }       # metric value
sh_()     { tmo 60 adb -s "$SERIAL" shell "$@"; }

cpu_seconds() {   # summed CPU time of the given pids
  ps -o time= -p "$(echo "$@" | tr ' ' ',')" 2>/dev/null | awk '
    { n = split($1, a, ":"); s = 0; for (i = 1; i <= n; i++) s = s * 60 + a[i]; t += s } END { printf "%.2f\n", t }'
}
footprint_mb() {  # summed phys_footprint (what Activity Monitor calls Memory), in MB
  local p total=0 kb
  if [[ "$backend" == native ]]; then   # some 80 processes: ask once, which also counts part of what they share only once
    footprint "$@" 2>/dev/null | awk '/^Summary Footprint:/ { v = $3; if ($4 == "GB") v *= 1024; print int(v); f = 1 } END { if (!f) print 0 }'
    return
  fi
  for p in "$@"; do
    kb="$(footprint -p "$p" 2>/dev/null | awk '/phys_footprint:/ { v = $2; u = $3
          if (u == "GB") v *= 1048576; else if (u == "MB") v *= 1024; else if (u == "B") v /= 1024; print int(v); exit }')"
    total=$(( total + ${kb:-0} ))
  done
  echo $(( total / 1024 ))
}

pids_cpu() { local p; p="$("${backend}_pids" 2>/dev/null | tr '\n' ' ')"; [[ -n "${p// /}" ]] && cpu_seconds $p || echo 0; }
cpu_delta() { perl -e 'printf "%.1f\n", $ARGV[1] - $ARGV[0]' "$1" "$2"; }

# Load sampling, per process so other activity on the Mac doesn't count. CPU: every 0.2 s, record each
# backend process's cumulative CPU time and keep its maximum. This also catches droidsim's short-lived
# per-test engines (they live ~0.5 s); a process that only appears later counts from zero.
# Memory: the backend processes' summed footprint, sampled about twice a second.
load_start() {
  : >"$LOGS/cpu-$backend-load.txt"; : >"$LOGS/mem-$backend-load.txt"
  ( while :; do
      echo "T"
      ps -o pid=,time= -p "$("${backend}_pids" 2>/dev/null | paste -sd, -)" 2>/dev/null
      sleep 0.2
    done ) >>"$LOGS/cpu-$backend-load.txt" & CPU_PID=$!
  ( while :; do
      # shellcheck disable=SC2046
      footprint_mb $("${backend}_pids" 2>/dev/null) >>"$LOGS/mem-$backend-load.txt"; sleep 0.5
    done ) & MEM_PID=$!
  LOAD_T0="$(now)"
}
load_stop() {   # load_stop <label>
  kill "$CPU_PID" "$MEM_PID" 2>/dev/null; wait "$CPU_PID" "$MEM_PID" 2>/dev/null
  local secs cpu; secs="$(since "$LOAD_T0")"
  cpu="$(awk '$1 == "T" { batch++; next }
              { n = split($2, a, ":"); s = 0; for (i = 1; i <= n; i++) s = s * 60 + a[i]
                if (!($1 in base)) base[$1] = (batch == 1) ? s : 0
                if (s > max[$1]) max[$1] = s }
              END { for (p in max) t += max[p] - base[p]; printf "%.2f\n", t }' "$LOGS/cpu-$backend-load.txt")"
  perf_row "${1}_seconds" "$secs"
  perf_row "${1}_cpu_core_seconds" "$cpu"
  perf_row "${1}_cpu_pct_of_one_core" "$(perl -e 'printf "%.0f", $ARGV[0] / $ARGV[1] * 100' "$cpu" "$secs")"
  perf_row "${1}_mem_peak_mb" "$(sort -n "$LOGS/mem-$backend-load.txt" | tail -1)"
  perf_row "${1}_mem_avg_mb" "$(awk '$1 > 0 { s += $1; n++ } END { printf "%d", n ? s / n : 0 }' "$LOGS/mem-$backend-load.txt")"
}

wait_prop() {   # wait_prop serial prop value timeout
  local t0; t0="$(now)"
  # each poll gets 5 s: an `adb shell` that lands while adbd restarts during boot can hang for minutes
  until [[ "$(tmo 5 adb -s "$1" shell getprop "$2" 2>/dev/null | tr -d '\r')" == "$3" ]]; do
    sleep 0.2
    [[ "$(perl -e 'print(($ARGV[1]-$ARGV[0]) > $ARGV[2] ? 1 : 0)' "$t0" "$(now)" "$4")" == 1 ]] && return 1
  done
  return 0   # an until loop returns its body's last status, which is the failed timeout check above
}

# ---------- sim (droidsim through droidcrate) ----------
sim_start() { "$DROIDCRATE" serial sim; }
sim_stop()  {
  local pidfile="$HOME/.droidcrate/sim-a1.pid"
  adb disconnect 127.0.0.1:5597 >/dev/null 2>&1
  if [[ -f "$pidfile" ]]; then
    local pids; pids="$(tree "$(cat "$pidfile")" | tr '\n' ' ')"
    # shellcheck disable=SC2086
    kill $pids 2>/dev/null; rm -f "$pidfile"
  fi
  sleep 1
}
sim_pids()     { tree "$(cat "$HOME/.droidcrate/sim-a1.pid")"; }
sim_kill_app() {   # `am force-stop` is a no-op on droidsim; the app lives in apksim_engine, so end that
  local p; for p in $(sim_pids); do
    ps -o comm= -p "$p" 2>/dev/null | grep -q apksim_engine && kill "$p" 2>/dev/null
  done
}
sim_location() { ANDROID_CLI_APKSIM=1 android --no-metrics apksim -- ctl a1 location set 52.2297 21.0122; }
sim_net()      { sh_ svc wifi "$1"; sh_ svc data "$1"; }    # enable|disable
sim_disk() {
  perf_row disk_runtime_mb "$(du -sm "$HOME/.android/cli/packs" | cut -f1)"
  perf_row disk_instance_mb "$(du -sm "$HOME/.apksim/run/a1" | cut -f1)"
}
sim_boot() {
  local i t
  sim_stop
  for (( i = 1; i <= RUNS + 2; i++ )); do
    t="$(now)"; SERIAL="$(sim_start)" || { note "start failed"; return 1; }
    boot_row "adbd start (warm instance)" "$(since "$t")" "$(pids_cpu)"
    [[ $i -lt $(( RUNS + 2 )) ]] && sim_stop
  done
}

# ---------- box (redroid in Lima, through droidcrate) ----------
BOX_SERIAL=127.0.0.1:5606
lima_() { limactl shell droidcrate -- "$@"; }
box_start() { "$DROIDCRATE" serial box; }
box_stop()  { adb disconnect "$BOX_SERIAL" >/dev/null 2>&1; lima_ sudo docker rm -f droidcrate-a1 >/dev/null 2>&1; }
box_pids()  {
  pgrep -f "com.apple.Virtualization.VirtualMachine"
  pgrep -f "limactl.*hostagent.*droidcrate"
}
box_location() { "$DROIDCRATE" location 52.2297 21.0122 >/dev/null; }
box_kill_app() { sh_ am force-stop "$PKG" >/dev/null 2>&1; }
box_net() {   # Android sees eth0 as Ethernet (svc wifi/data can't touch it); droidcrate flips the link
  if [[ "$1" == enable ]]; then "$DROIDCRATE" network on; else "$DROIDCRATE" network off; fi
}
box_disk() {
  perf_row disk_vm_mb "$(du -sm "$HOME/.lima/droidcrate" | cut -f1)"
  perf_row disk_image_mb "$(lima_ sudo docker image inspect -f '{{.Size}}' "${DROIDCRATE_IMAGE:-redroid/redroid:15.0.0_64only-latest}" | awk '{ print int($1 / 1048576) }')"
  perf_row disk_instance_mb "$(lima_ sudo du -sm /var/lib/docker/volumes/droidcrate-a1-data | cut -f1)"
}
box_boot() {
  local i t c
  # VM cold start: VM stopped -> usable Android
  for (( i = 1; i <= 2; i++ )); do
    box_stop; limactl stop droidcrate >/dev/null 2>&1
    t="$(now)"; "$DROIDCRATE" up 2>/dev/null; boot_row "VM boot only" "$(since "$t")" "$(pids_cpu)"
    SERIAL="$(box_start 2>/dev/null)"
    boot_row "VM cold start to Android (VM + container)" "$(since "$t")" "$(pids_cpu)"
  done
  # fresh /data volume (first boot of an instance)
  for (( i = 1; i <= 2; i++ )); do
    box_stop; lima_ sudo docker volume rm droidcrate-a1-data >/dev/null 2>&1
    c="$(pids_cpu)"; t="$(now)"; SERIAL="$(box_start 2>/dev/null)"
    boot_row "container start, fresh /data" "$(since "$t")" "$(cpu_delta "$c" "$(pids_cpu)")"
  done
  # existing /data volume, VM already up (the normal case)
  for (( i = 1; i <= RUNS; i++ )); do
    box_stop
    c="$(pids_cpu)"; t="$(now)"; SERIAL="$(box_start 2>/dev/null)"
    boot_row "container start, existing /data (VM up)" "$(since "$t")" "$(cpu_delta "$c" "$(pids_cpu)")"
  done
}

# ---------- native (droidcrate-engine, no VM, through droidcrate) ----------
# An instance of its own, so that starting it afresh deletes nobody's data.
NATIVE=bench NATIVE_DIR="${DROIDCRATE_STATE:-$HOME/.droidcrate}/native/bench"
native_start()    { "$DROIDCRATE" serial native --instance "$NATIVE"; }
native_stop()     { "$DROIDCRATE" stop "$NATIVE" --native; }
native_pids()     { ps -axo pid=,args= | awk -v r="$NATIVE_DIR/run" 'index($0, r) && !/awk/ && !/ window / { print $1 }'; }
native_location() { "$DROIDCRATE" location --native --instance "$NATIVE" 52.2297 21.0122 >/dev/null; }
native_kill_app() { sh_ am force-stop "$PKG" >/dev/null 2>&1; }
native_net()      { if [[ "$1" == enable ]]; then "$DROIDCRATE" network on --native --instance "$NATIVE"; else "$DROIDCRATE" network off --native --instance "$NATIVE"; fi; }
mac_used_mb() {   # memory in use on the whole Mac, average of 3 s
  local i; for i in 1 2 3; do vm_stat; sleep 1; done | awk '
    /Anonymous pages/ { n += $3 } /stored in compressor/ { n += $5 } /wired down/ { n += $4 } END { printf "%d", n / 3 * 16384 / 1048576 }'
}
native_disk() {
  local home; home="$(cd "$(dirname "$("$DROIDCRATE" status | awk '/^engine:/ { print $2 }')")/.." && pwd)"
  perf_row disk_runtime_mb "$(du -sm "$home/rootfs" | cut -f1)"
  perf_row disk_code_cache_mb "$(du -sm "$HOME/Library/Caches/droidcrate-engine" | cut -f1)"
  perf_row disk_instance_mb "$(du -sm "$NATIVE_DIR" | cut -f1)"
  # Apple's footprint counts a page once for every process that shares it. What Android really takes is what the
  # Mac gets back when it stops. Other programs move this by some tens of MB, so leave the Mac alone meanwhile.
  local u; u="$(mac_used_mb)"; native_stop; sleep 3
  perf_row idle_mem_given_back_mb "$(( u - $(mac_used_mb) ))"
  SERIAL="$(native_start 2>/dev/null)"
}
native_boot() {
  local i t
  for (( i = 1; i <= RUNS; i++ )); do
    native_stop; rm -rf "$NATIVE_DIR"
    t="$(now)"; SERIAL="$(native_start 2>/dev/null)" || { note "start failed"; return 1; }
    boot_row "start, new instance" "$(since "$t")" "$(pids_cpu)"
  done
  for (( i = 1; i <= RUNS; i++ )); do
    native_stop
    t="$(now)"; SERIAL="$(native_start 2>/dev/null)" || { note "start failed"; return 1; }
    boot_row "start, existing instance" "$(since "$t")" "$(pids_cpu)"
  done
}

# ---------- emu (Android Studio emulator, headless) ----------
EMU_SERIAL="emulator-$EMU_PORT"
emu_start() {   # emu_start [extra emulator flags]
  "$SDK/emulator/emulator" -avd "$AVD" -port "$EMU_PORT" -no-window -no-audio -no-boot-anim "$@" \
    >"$LOGS/emulator.log" 2>&1 &
  echo $! >"$OUT/emu.pid"
  local i; for i in $(seq 1 300); do adb devices | grep -q "^$EMU_SERIAL" && break; sleep 0.2; done
  wait_prop "$EMU_SERIAL" sys.boot_completed 1 600 || { note "emulator did not boot in 600 s"; return 1; }
  echo "$EMU_SERIAL"
}
emu_stop() {
  [[ -f "$OUT/emu.pid" ]] || return 0
  local pid; pid="$(cat "$OUT/emu.pid")"
  adb -s "$EMU_SERIAL" emu kill >/dev/null 2>&1   # saves the quick-boot snapshot on the way out
  local i; for i in $(seq 1 120); do kill -0 "$pid" 2>/dev/null || break; sleep 1; done
  kill "$pid" 2>/dev/null; rm -f "$OUT/emu.pid"; sleep 1
}
emu_pids()     { tree "$(cat "$OUT/emu.pid")"; }
emu_location() { adb -s "$SERIAL" emu geo fix 21.0122 52.2297 >/dev/null; }   # lng lat
emu_kill_app() { sh_ am force-stop "$PKG" >/dev/null 2>&1; }
emu_net()      { sh_ svc wifi "$1"; sh_ svc data "$1"; }
emu_disk() {
  perf_row disk_runtime_mb "$(du -sm "$SDK/system-images/android-37.0/google_apis_playstore/arm64-v8a" | cut -f1)"
  perf_row disk_instance_mb "$(du -sm "$HOME/.android/avd/Medium_Phone.avd" | cut -f1)"
}
emu_boot() {
  local i t
  emu_stop
  for (( i = 1; i <= 2; i++ )); do
    t="$(now)"; SERIAL="$(emu_start -no-snapshot-load)" || return 1
    boot_row "cold boot (-no-snapshot-load)" "$(since "$t")" "$(pids_cpu)"; emu_stop
  done
  for (( i = 1; i <= RUNS; i++ )); do
    t="$(now)"; SERIAL="$(emu_start)" || return 1
    boot_row "quick boot (snapshot)" "$(since "$t")" "$(pids_cpu)"
    [[ $i -lt $RUNS ]] && emu_stop
  done
}

# ---------- common ----------
ensure_up() {
  case "$backend" in
    sim) SERIAL="$(sim_start)" ;;
    box) SERIAL="$(box_start 2>/dev/null)" ;;
    native) SERIAL="$(native_start 2>/dev/null)" ;;
    emu) if adb -s "$EMU_SERIAL" get-state >/dev/null 2>&1; then SERIAL="$EMU_SERIAL"; else SERIAL="$(emu_start)"; fi ;;
  esac
  [[ -n "${SERIAL:-}" ]] || { note "device did not come up"; exit 1; }
  note "device $SERIAL: Android $(sh_ getprop ro.build.version.release | tr -d '\r') (API $(sh_ getprop ro.build.version.sdk | tr -d '\r'))"
}

run_perf() {
  local i t out ms pids cpu0 cpu1
  perf_row android_api "$(sh_ getprop ro.build.version.sdk | tr -d '\r')"
  # fresh install (what every rebuilt APK costs) vs. reinstalling the identical file
  for (( i = 1; i <= RUNS; i++ )); do
    "${backend}_kill_app"; sh_ pm uninstall "$PKG" >/dev/null 2>&1
    t="$(now)"; tmo 300 adb -s "$SERIAL" install -r -g "$APK" >/dev/null 2>&1 || note "install failed"
    perf_row install_fresh_s "$(since "$t")"
  done
  for (( i = 1; i <= RUNS; i++ )); do
    "${backend}_kill_app"
    t="$(now)"; tmo 300 adb -s "$SERIAL" install -r -g "$APK" >/dev/null 2>&1 || note "install failed"
    perf_row install_identical_s "$(since "$t")"
  done
  # the usual dev loop: reinstall while the app is open (droidsim stalls here)
  sh_ am start -W -n "$PKG/.MainActivity" >/dev/null 2>&1; sleep 2
  t="$(now)"; tmo 300 adb -s "$SERIAL" install -r -g "$APK" >/dev/null 2>&1 || note "install failed"
  perf_row install_while_app_running_s "$(since "$t")"
  tmo 300 adb -s "$SERIAL" install -r -g "$TEST_APK" >/dev/null 2>&1
  for (( i = 1; i <= RUNS + 2; i++ )); do
    "${backend}_kill_app"; sleep 2
    t="$(now)"; out="$(sh_ am start -W -n "$PKG/.MainActivity" 2>&1)"
    perf_row app_start_wall_s "$(since "$t")"
    ms="$(echo "$out" | awk -F': ' '/TotalTime/ { print $2 + 0 }')"
    perf_row app_start_totaltime_ms "${ms:-n/a}"
  done
  for (( i = 1; i <= RUNS; i++ )); do
    t="$(now)"; sh_ am instrument -w -e class "$PROBE#sanity" "$RUNNER" >/dev/null 2>&1
    perf_row instrument_roundtrip_s "$(since "$t")"
  done
  # idle with the app in the foreground
  sh_ am start -W -n "$PKG/.MainActivity" >/dev/null 2>&1; sleep 15
  pids="$("${backend}_pids" | tr '\n' ' ')"
  cpu0="$(cpu_seconds $pids)"; sleep 30; cpu1="$(cpu_seconds $pids)"
  perf_row idle_cpu_pct_of_one_core "$(perl -e 'printf "%.1f", ($ARGV[1] - $ARGV[0]) / 30 * 100' "$cpu0" "$cpu1")"
  # shellcheck disable=SC2086
  perf_row idle_mem_footprint_mb "$(footprint_mb $pids)"
  # what Android itself uses, seen from inside (droidsim has no guest: its host footprint is everything)
  case "$backend" in
    box) perf_row guest_vm_used_mb "$(lima_ free -m | awk '/^Mem:/ { print $3 }')"
         perf_row guest_container_mb "$(lima_ sudo docker stats --no-stream --format '{{.MemUsage}}' droidcrate-a1 \
           | awk '{ v = $1; m = 1; if (v ~ /GiB/) m = 1024; if (v ~ /KiB/) m = 1 / 1024; sub(/[A-Za-z]+/, "", v); printf "%d", v * m }')" ;;
    emu) perf_row guest_android_used_mb "$(sh_ cat /proc/meminfo | tr -d '\r' \
           | awk '/^MemTotal/ { t = $2 } /^MemAvailable/ { a = $2 } END { printf "%d", (t - a) / 1024 }')" ;;
  esac
  "${backend}_disk"
}

probe() {   # probe <name> <Class#method> [function to call 5 s into the test, while it waits]
  local name="$1" test="$2" during="${3:-}" t out res reason bg tmp="$LOGS/probe.tmp"
  t="$(now)"
  if [[ -z "$during" ]]; then
    out="$(tmo 120 adb -s "$SERIAL" shell am instrument -w -e class "$test" "$RUNNER" 2>&1 | tr -d '\r')"
  else
    { tmo 120 adb -s "$SERIAL" shell am instrument -w -e class "$test" "$RUNNER" 2>&1 | tr -d '\r' >"$tmp"; } &
    bg=$!
    sleep 5; "$during" >>"$LOGS/limits-$backend.log" 2>&1
    wait "$bg"; out="$(cat "$tmp")"
  fi
  echo "== $name ($test)"$'\n'"$out" >>"$LOGS/limits-$backend.log"
  if grep -q "^OK (1 test)" <<<"$out"; then res=PASS; reason=""
  else
    res=FAIL
    reason="$(awk '/^Error in /{ getline; print; exit } /shortMsg=|INSTRUMENTATION_FAILED|Process crashed/{ print; exit }' <<<"$out" | tr -d '\r' | cut -c1-220)"
    [[ -z "$reason" ]] && reason="$(grep -v '^\s*$' <<<"$out" | tail -1 | tr -d '\r' | cut -c1-220)"
  fi
  row limits "$backend" "$name" "$res" "$(since "$t")" "$reason"
}
instr_quiet() { tmo 60 adb -s "$SERIAL" shell am instrument -w -e class "$1" "$RUNNER" >/dev/null 2>&1; }

run_limits() {
  : >"$LOGS/limits-$backend.log"
  tmo 180 adb -s "$SERIAL" install -r -g "$APK" >/dev/null 2>&1
  tmo 180 adb -s "$SERIAL" install -r -g "$TEST_APK" >/dev/null 2>&1
  sh_ pm grant "$PKG" android.permission.ACCESS_FINE_LOCATION >/dev/null 2>&1
  sh_ pm grant "$PKG" android.permission.ACCESS_COARSE_LOCATION >/dev/null 2>&1

  load_start
  probe sanity                "$PROBE#sanity"
  probe gms                   "$PROBE#gmsInstalled"
  probe compose_click         "$PKG.ComposeProbeTest#composeClick"
  probe webview_in_test       "$PROBE#webViewInInstrumentation"
  probe uiautomator_cross_pkg "$PROBE#uiAutomatorSeesLauncher"
  probe multiprocess          "$PROBE#remoteProcessService"
  probe camera                "$PROBE#cameraPresent"

  probe mock_location         "$PROBE#mockLocationDelivered" "${backend}_location"
  probe lifecycle_stop        "$PROBE#activityStopsInBackground"

  # deep link the usual way (implicit intent), then with the package named
  instr_quiet "$PROBE#resetEvents"
  sh_ am start -W -a android.intent.action.VIEW -d "droidcrateprobe://open/42" >>"$LOGS/limits-$backend.log" 2>&1; sleep 2
  probe deep_link             "$PROBE#deepLinkDelivered"
  instr_quiet "$PROBE#resetEvents"
  sh_ am start -W -a android.intent.action.VIEW -d "droidcrateprobe://open/42" -p "$PKG" >>"$LOGS/limits-$backend.log" 2>&1; sleep 2
  probe deep_link_with_pkg    "$PROBE#deepLinkDelivered"

  instr_quiet "$PROBE#resetEvents"
  sh_ am start -W -n "$PKG/.MainActivity" >/dev/null 2>&1; sleep 3
  "${backend}_net" disable >>"$LOGS/limits-$backend.log" 2>&1; sleep 5
  "${backend}_net" enable  >>"$LOGS/limits-$backend.log" 2>&1; sleep 5
  probe offline_toggle        "$PROBE#networkLostRecorded"

  sh_ pm revoke "$PKG" android.permission.ACCESS_FINE_LOCATION >/dev/null 2>&1
  sh_ pm revoke "$PKG" android.permission.ACCESS_COARSE_LOCATION >/dev/null 2>&1; sleep 1
  probe permission_revoke     "$PROBE#permissionRevoked"
  probe permission_dialog     "$PROBE#permissionDialogShown"
  sh_ pm grant "$PKG" android.permission.ACCESS_FINE_LOCATION >/dev/null 2>&1
  sh_ pm grant "$PKG" android.permission.ACCESS_COARSE_LOCATION >/dev/null 2>&1

  sh_ wm size 1600x2560 >/dev/null 2>&1; sh_ wm density 320 >/dev/null 2>&1; sleep 3
  probe tablet_size           "$PROBE#tabletSizeApplied"
  load_stop test_suite
  sh_ wm size reset >/dev/null 2>&1; sh_ wm density reset >/dev/null 2>&1
}

case "$what" in
  boot)   "${backend}_boot" ;;
  perf)   ensure_up; run_perf ;;
  limits) ensure_up; run_limits ;;
  all)    "${backend}_boot"; ensure_up; run_perf; run_limits ;;
  *) echo "unknown phase $what" >&2; exit 2 ;;
esac
