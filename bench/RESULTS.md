# droidcrate benchmark: sim vs box vs native vs Android Emulator

Measured 2026-12-15/16 on the dev Mac with `bench/bench.sh`; native on 2026-12-24 ([its own section](#native-backend) has the details). Raw numbers are in `results/*.tsv` and logs in `results/logs/`.

| | sim (droidsim) | box (redroid in Lima) | emu (Android Emulator) |
|---|---|---|---|
| Android | 17 (API 37) | 15 (API 35) | 17 (API 37), Google Play image |
| Runs as | `apksim` on host ART | redroid 15 container in a vz VM (4 vCPU, 4 GiB) | `qemu-system-aarch64-headless`, AVD `Medium_Phone_API_37.0`, `-no-window` |

The host is an Apple M5 (10 cores) with 16 GB RAM, running macOS 27.2. Each backend ran alone, with the other two stopped. The test app is TestingDroidSim's debug APK (11.7 MB).

## Headline

| | sim | box | native (experimental) | emu |
|---|---|---|---|---|
| Time to a usable device | **0.6 s** | 5.3–6.4 s (VM up), 15 s (VM cold) | 5.5–5.9 s | 2.8–3.0 s (snapshot), 14 s (cold) |
| RAM, idle (host footprint) | **0.33 GB** | 3.7 GB | 1.7 GB | 7.1 GB |
| RAM, peak during the test suite | **0.40 GB** | 3.4 GB | 2.0 GB | 7.5 GB |
| CPU, idle (% of one core) | **0.5 %** | 3.5 % | 1.2 % | 13.9 % |
| CPU spent on the 15-probe suite | **7 core-s** | 21 core-s | 29 core-s | 190 core-s |
| Limitation probes passed | 3 / 15 | 14 / 15 | 14 / 15 | **15 / 15** |

- **sim** is by far the lightest: about 10x less RAM than box, about 20x less than the emulator. It is good for UI and logic tests that stay inside one app.
- **box** passes everything droidsim can't, except GMS. Its camera is droidcrate's own HAL, which shows a test pattern (box re-run 2026-12-16). It uses about half the emulator's RAM, roughly 1/9 of its CPU under load, and has the fastest install, start and instrumentation times.
- **native** passes the same 14 probes as box without a VM, with less than half its RAM. It spends about 40 % more CPU on the suite, and apps start a little slower.
- **emu** is the only backend that passes everything, because it ships Google Play services and a virtual camera. It is also by far the heaviest. On a 16 GB Mac it uses almost half of RAM.

## Boot

The CPU column is the backend processes' own CPU time from start until `sys.boot_completed`.

| Backend | Variant | Seconds | CPU core-s |
|---|---|---|---|
| sim | adbd start, warm instance (5 runs) | 0.60–0.62 (first run 1.18) | 0.34–0.38 |
| box | VM boot only | 8.2 / 10.2 | 6.4 / 6.6 |
| box | VM cold start + container to Android | 14.7 / 15.9 | 16.7 / 18.3 |
| box | container start, fresh `/data` (VM up) | 5.8 / 6.5 | 12.9 / 14.8 |
| box | container start, existing `/data` (VM up) | 5.3 / 5.7 / 6.4 | 9.8 / 10.8 / 11.8 |
| emu | cold boot (`-no-snapshot-load`) | 13.6 / 14.5 | 45.5 / 51.2 |
| emu | quick boot from snapshot | 2.8 / 2.8 / 3.0 | 2.7 / 2.9 / 4.0 |

The emulator's quick boot restores a RAM snapshot, so the device it gives you was already running. Box has no equivalent yet: a cold container start is the fastest path, and it costs about 10 core-seconds.

## Day-to-day operations (medians)

| | sim | box | emu |
|---|---|---|---|
| `adb install` fresh | 0.25 s | **0.09 s** | 0.43 s |
| `adb install -r` same APK | 0.26 s | **0.08 s** | 0.52 s |
| `adb install -r` while the app runs | **30.3 s** ⚠️ | 0.12 s | 0.26 s |
| Cold activity start, wall (`am start -W`) | 0.53 s | **0.40 s** | 0.87 s |
| Cold activity start, `TotalTime` | 89 ms* | 351 ms | 809 ms |
| `am instrument` round trip (one trivial test) | 0.49 s | **0.40 s** | 0.58 s |
| 15-probe suite, wall | 88 s** | **43 s** | 58 s |
| 15-probe suite, average CPU (% of one core) | 8 % | 49 % | 330 % |

\* droidsim's own `TotalTime`, which isn't comparable to a real system_server's. Use the wall column.
\*\* droidsim's wall time is inflated by its failing probes waiting out their timeouts: about 58 s of the 88 s is UI Automator, location and permission dialog waits.

## Memory and disk

| | sim | box | emu |
|---|---|---|---|
| Host footprint, idle | 326 MB | 3745 MB | 7128 MB |
| Host footprint during suite, avg / peak | 280 / 396 MB | 3258 / 3384 MB | 7264 / 7457 MB |
| Memory used inside the guest | none | VM 1954 MB, of which the container uses 996 MB | Android 1476 MB |
| Disk: runtime | 589 MB (apksim pack) | 5150 MB VM disk (includes the 661 MB redroid image) | 2655 MB system image (emulator binary not counted) |
| Disk: per instance | 24 MB | 49 MB `/data` volume | 7323 MB AVD dir (2.3 GB of it snapshots) |

Memory is macOS `phys_footprint` summed over the backend's processes. `ps` RSS undercounts VMs.

- **box:** the VM has 4 GiB, but the guest only uses about 2 GB. Lowering `memory:` in `lima/droidcrate.yaml` to 3 GiB would likely give back about 1 GB on the host.
- **emu:** the AVD asks for 2 GB, but the emulator logs "Increasing RAM size to 4096MB" for this API 37 Play image.

## Limitation probes

These are the gist's "when not to use it" items, as instrumentation tests in TestingDroidSim. Copies of the sources are in `probes/`.

| Probe | What it checks | sim | box | emu |
|---|---|---|---|---|
| sanity | instrumentation runs at all | ✅ | ✅ | ✅ |
| gms | `com.google.android.gms` installed | ❌ not installed | ❌ stock redroid has no GApps | ✅ |
| compose_click | Compose `performClick()` via Espresso input | ✅ (with Espresso 3.7.0, see below) | ✅ | ✅ |
| webview_in_test | WebView evaluates JS inside a test | ❌ no WebView provider | ✅ | ✅ |
| uiautomator_cross_pkg | UI Automator sees another app (launcher) after HOME | ❌ no other windows | ✅ | ✅ |
| multiprocess | `android:process=":remote"` service runs in its own pid | ❌ runs in the test's pid | ✅ | ✅ |
| camera | `CameraManager` has a camera | ❌ | ✅ droidcrate's camera HAL (test pattern) | ✅ |
| mock_location | fix injected from outside reaches the app | ❌ never arrives | ✅ (`droidcrate location`) | ✅ (`adb emu geo fix`) |
| lifecycle_stop | activity reaches STOPPED when the user goes HOME | ❌ no HOME activity | ✅ | ✅ |
| deep_link | implicit VIEW intent resolves to the app | ❌ needs `-p` | ✅ | ✅ |
| deep_link_with_pkg | same, with `-p <pkg>` | ✅ | ✅ | ✅ |
| offline_toggle | app's network callback sees the network go away and come back | ❌ `svc` is a no-op | ✅ (`droidcrate network off/on`) | ✅ (`svc wifi/data`) |
| permission_revoke | `pm revoke` takes effect | ❌ still granted | ✅ | ✅ |
| permission_dialog | runtime permission dialog appears | ❌ none shown | ✅ | ✅ |
| tablet_size | `wm size` + `wm density` give sw ≥ 600dp | ❌ stays 411dp | ✅ | ✅ |
| **passed** | | **3** | **14** | **15** |

### What the probes taught us

- **Compose input isn't a droidsim limit.** Espresso 3.5.1 reflects on `InputManager.getInstance()`, which Android 17 removed. It failed the same way on the API 37 emulator and passed on box (API 35). After bumping TestingDroidSim to espresso-core 3.7.0 and ext.junit 1.3.0, it passes on all three.
- **Location only reaches foreground apps.** A bare instrumentation process counts as background and gets no fixes, on box and on the emulator alike. A location test has to put an activity on screen first.
- **droidsim's location can't reach tests at all.** `ctl a1 location set` needs a launched app's control socket (`~/.apksim/run/a1/control.sock`), and that socket doesn't exist during `am instrument`.
- **redroid reports Settings as the launcher.** Its `launcherPackageName` returns `com.android.settings` (FallbackHome). Wait for `UiDevice.currentPackageName` to change instead.

## droidsim gotchas found along the way

- `am force-stop` does nothing. The app keeps running in `apksim_engine`. Kill that process for a true cold start.
- `adb install -r` while the app is running stalls for about 30 s, and the old engine keeps running the old code. Stop the app first; install then takes 0.25 s.
- adbd is a command emulator, not a shell. `am` only knows start, instrument and force-stop. `sh -c`, `run-as`, pipes and `&&` don't work.
- Implicit intents fail with "needs -n PKG/CLASS or -p PKG when no app is running".

## Changes made to droidcrate for this

- `droidcrate location <lat> <lng>` now allows `android:mock_location` for the shell and adds a `gps` test provider before setting the fix. Before this, it failed on redroid.
- New `droidcrate network off|on [--instance N]` toggles `eth0` inside the container and reconnects adb afterwards. redroid uses Ethernet, so `svc wifi` / `svc data` do nothing there.
- `droidcrate screenshot|input|logcat|location` run `adb connect` first. Gradle and the Android CLI sometimes restart the adb server, which drops the connection.

## Native backend

Measured 2026-12-24 on the same Mac with the same script and app, through `droidcrate serial native`. The box's VM was running next to it. The box's numbers are the ones above, from 2026-12-16.

| | box | native |
|---|---|---|
| Start, new instance | 5.8 / 6.5 s (VM up) | 5.5 / 5.8 / 5.8 s |
| Start, existing instance | 5.3 / 5.7 / 6.4 s (VM up), 15 s (VM cold) | 5.5 / 5.5 / 5.9 s |
| CPU spent on a start | 10–15 core-s | 12–14 core-s |
| `adb install` fresh | 0.09 s | 0.05 s |
| `adb install -r` while the app runs | 0.12 s | 0.08 s |
| Cold activity start, wall / `TotalTime` | 0.40 s / 351 ms | 0.46 s / 391 ms |
| `am instrument` round trip | 0.40 s | 0.47 s |
| CPU, idle (% of one core) | 3.5 % | 1.2 % |
| Memory, idle: given back when it stops | not measured | 1174 MB |
| Memory, idle: summed footprint | 3745 MB | 1698 MB in about 80 processes |
| Summed footprint during the suite, avg / peak | 3258 / 3384 MB | 1778 / 2022 MB |
| 15-probe suite, wall / CPU | 43 s / 21 core-s | 43 s / 29 core-s |
| Disk | 5150 MB VM disk, 49 MB per instance | 2109 MB Android's files, 411 MB prepared code, 142 MB per instance |
| **Probes passed** | **14** | **14** (all but `gms`, as on the box) |

Memory needs two numbers here. macOS counts a page that several processes share once for each of them in some cases, so the summed footprint is too high for native. The first number is how much less memory the whole Mac uses once Android has stopped; other programs move it by some tens of MB. The box is one VM process, so its footprint has no such problem.

## Reproduce

```bash
(cd ~/AndroidStudioProjects/TestingDroidSim && ./gradlew :app:assembleDebug :app:assembleDebugAndroidTest)
bench/bench.sh sim all     # with box and the emulator stopped
bench/bench.sh box all     # with sim and the emulator stopped
bench/bench.sh native all  # with sim, box and the emulator stopped; uses an instance of its own, `bench`
bench/bench.sh emu all     # with sim and box stopped (`droidcrate down`)
```

Notes on method:
- CPU is per process: every 0.2 s, each backend process's cumulative CPU time is sampled. Host-wide `top` was useless here because macOS's `mediaanalysisd` used about 2 cores in the background.
- Memory is sampled twice a second.
- The emulator's perf numbers were taken after a 90 s settle following boot. Right after boot, installs took up to 9 s and starts up to 2.4 s while the Play image finished its own first-boot work.
