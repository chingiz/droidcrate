# droidcrate benchmark: native vs sim vs Android Emulator

Native (engine 0.4.0) was measured on 2026-12-29, sim (droidsim 1.1.17205650) on 2026-12-26, the emulator (37.3.10) on 2026-12-15 and 16, on the dev Mac with `bench/bench.sh`. Raw numbers are in `results/*.tsv`.

| | native (droidcrate-engine) | sim (droidsim) | emu (Android Emulator) |
|---|---|---|---|
| Android | 15 (API 35), from Google's image | 17 (API 37) | 17 (API 37), Google Play image |
| Runs as | about 80 macOS processes | `apksim` on host ART | `qemu-system-aarch64-headless`, AVD `Medium_Phone_API_37.0`, `-no-window` |

The host is an Apple M5 (10 cores) with 16 GB RAM, running macOS 27.2. Each backend ran alone, except that a second, idle Android of native (7.0) was running while native was measured. While native and sim were measured, the Mac was on battery and other programs were open. The test app is TestingDroidSim's debug APK (11.7 MB).

## Headline

| | native (experimental) | sim | emu |
|---|---|---|---|
| Time to a usable device | 2.5–4.3 s | **0.6 s** | 2.8–3.0 s (snapshot), 14 s (cold) |
| RAM, idle (host footprint) | 1.9 GB | **0.31 GB** | 7.1 GB |
| RAM, peak during the test suite | 2.1 GB | **0.41 GB** | 7.5 GB |
| CPU, idle (% of one core) | 1.6 % | **1.1 %** | 13.9 % |
| CPU spent on the 15-probe suite | 34 core-s | **8 core-s** | 190 core-s |
| Limitation probes passed | **15 / 15** with Google Play services, 14 without | 3 / 15 | **15 / 15** |

- **native** passes everything droidsim can't; for Google Play services it needs `droidcrate google on`. It uses about a quarter of the emulator's RAM and less than a fifth of its CPU under load.
- **sim** is by far the lightest: about 6x less RAM than native, more than 20x less than the emulator. It is good for UI and logic tests that stay inside one app.
- **emu** passes everything and has Google's own Play services. It is also by far the heaviest. On a 16 GB Mac it uses almost half of RAM.

## Boot

The CPU column is the backend processes' own CPU time from start until `sys.boot_completed`.

| Backend | Variant | Seconds | CPU core-s |
|---|---|---|---|
| native | new instance | 2.9 / 2.9 / 4.3 | 7.5–8.2 |
| native | existing instance | 2.5 / 2.5 / 2.6 | 6.6–7.0 |
| sim | adbd start, warm instance (5 runs) | 0.62 (first run 1.16) | 0.36–0.41 |
| emu | cold boot (`-no-snapshot-load`) | 13.6 / 14.5 | 45.5 / 51.2 |
| emu | quick boot from snapshot | 2.8 / 2.8 / 3.0 | 2.7 / 2.9 / 4.0 |

The emulator's quick boot restores a RAM snapshot, so the device it gives you was already running. Native has no equivalent; it really starts each time. Up to engine 0.3.0 that took 5.5 s, with another build of Android 15.

`droidcrate up` and `run` wait a little longer than `sys.boot_completed`, until `/sdcard` is there, too: 5.5 s for a new instance.

## Day-to-day operations (medians)

| | native | sim | emu |
|---|---|---|---|
| `adb install` fresh | **0.07 s** | 0.26 s | 0.43 s |
| `adb install -r` while the app runs | **0.09 s** | **30.4 s** ⚠️ | 0.26 s |
| Cold activity start, wall (`am start -W`) | **0.46 s** | 0.54 s | 0.87 s |
| Cold activity start, `TotalTime` | 402 ms | 88 ms* | 809 ms |
| `am instrument` round trip (one trivial test) | **0.48 s** | **0.48 s** | 0.58 s |
| 15-probe suite, wall | **45 s** | 88 s** | 58 s |

\* droidsim's own `TotalTime`, which isn't comparable to a real system_server's. Use the wall row.
\*\* droidsim's wall time is inflated by its failing probes waiting out their timeouts: about 58 s of the 88 s is UI Automator, location and permission dialog waits.

## Memory and disk

| | native | sim | emu |
|---|---|---|---|
| Host footprint, idle | 1873 MB in about 80 processes | 306 MB | 7128 MB |
| Host footprint during suite, avg / peak | 1893 / 2094 MB | 286 / 406 MB | 7264 / 7457 MB |
| Given back to the Mac when it stops | 1140 MB | not measured | not measured |
| Disk: runtime | 2070 MB Android's files, 362 MB prepared code | 589 MB (apksim pack) | 2655 MB system image (emulator binary not counted) |
| Disk: per instance | 157 MB | 24 MB | 7323 MB AVD dir (2.3 GB of it snapshots) |

Memory is macOS `phys_footprint` summed over the backend's processes. `ps` RSS undercounts VMs.

- **emu:** the AVD asks for 2 GB, but the emulator logs "Increasing RAM size to 4096MB" for this API 37 Play image.

### Memory of native

Native needs two numbers. macOS counts a page that several processes share once for each of them in some cases, so the summed footprint (1.9 GB) is too high. How much less memory the whole Mac uses once Android has stopped (1.1 GB) is closer to what it costs; other programs move that by some tens of MB. The charts and the README use the higher number, because it is measured like the others.

### Native with Google Play services

The same measurement with `droidcrate google on` (microG), taken right after the one without. In the raw numbers it is `native-google`.

| | without | with |
|---|---|---|
| Start, existing instance | 2.5 s, 7 core-s | 2.6 s, 8 core-s |
| Cold activity start, wall | 0.46 s | 0.46 s |
| 15-probe suite | 45 s, 34 core-s | 44 s, 34 core-s |
| CPU, idle (% of one core) | 1.6 % | 1.4 % |
| Host footprint, idle | 1873 MB | 1938 MB |
| Host footprint during suite, peak | 2094 MB | 2278 MB |
| First start of a new instance | 2.9 s | 7.1 s, because droidcrate waits until Google knows it |
| Disk, on top | – | 0.7 GB: 113 MB download, 168 MB for Android's second copy (it shares the rest with the first), 398 MB prepared code |
| Probes passed | 14 | 15 |

## Limitation probes

These are the gist's "when not to use it" items, as instrumentation tests in TestingDroidSim. Copies of the sources are in `probes/`.

| Probe | What it checks | native | sim | emu |
|---|---|---|---|---|
| sanity | instrumentation runs at all | ✅ | ✅ | ✅ |
| gms | Google's own library says that Play services are usable | ✅ with `droidcrate google on`, ❌ without | ❌ not installed | ✅ (*) |
| compose_click | Compose `performClick()` via Espresso input | ✅ | ✅ (with Espresso 3.7.0, see below) | ✅ |
| webview_in_test | WebView evaluates JS inside a test | ✅ | ❌ no WebView provider | ✅ |
| uiautomator_cross_pkg | UI Automator sees another app (launcher) after HOME | ✅ | ❌ no other windows | ✅ |
| multiprocess | `android:process=":remote"` service runs in its own pid | ✅ | ❌ runs in the test's pid | ✅ |
| camera | `CameraManager` has a camera | ✅ droidcrate's camera (test pattern) | ❌ | ✅ |
| mock_location | fix injected from outside reaches the app | ✅ (`droidcrate location`) | ❌ never arrives | ✅ (`adb emu geo fix`) |
| lifecycle_stop | activity reaches STOPPED when the user goes HOME | ✅ | ❌ no HOME activity | ✅ |
| deep_link | implicit VIEW intent resolves to the app | ✅ | ❌ needs `-p` | ✅ |
| deep_link_with_pkg | same, with `-p <pkg>` | ✅ | ✅ | ✅ |
| offline_toggle | app's network callback sees the network go away and come back | ✅ (`droidcrate network off/on`) | ❌ `svc` is a no-op | ✅ (`svc wifi/data`) |
| permission_revoke | `pm revoke` takes effect | ✅ | ❌ still granted | ✅ |
| permission_dialog | runtime permission dialog appears | ✅ | ❌ none shown | ✅ |
| tablet_size | `wm size` + `wm density` give sw ≥ 600dp | ✅ | ❌ stays 411dp | ✅ |
| **passed** |  | **15**, or 14 without Play services | **3** | **15** |

(*) The emulator was asked the older, easier question: whether `com.google.android.gms` is installed. Its image has Google's own Play services.

### What the probes taught us

- **Compose input isn't a droidsim limit.** Espresso 3.5.1 reflects on `InputManager.getInstance()`, which Android 17 removed. It failed the same way on the API 37 emulator. After bumping TestingDroidSim to espresso-core 3.7.0 and ext.junit 1.3.0, it passes everywhere.
- **Location only reaches foreground apps.** A bare instrumentation process counts as background and gets no fixes, on native and on the emulator alike. A location test has to put an activity on screen first.
- **droidsim's location can't reach tests at all.** `ctl a1 location set` needs a launched app's control socket (`~/.apksim/run/a1/control.sock`), and that socket doesn't exist during `am instrument`.
- **Native reports Settings as the launcher.** Its `launcherPackageName` returns `com.android.settings` (FallbackHome). Wait for `UiDevice.currentPackageName` to change instead.

## droidsim gotchas found along the way

- `am force-stop` does nothing. The app keeps running in `apksim_engine`. Kill that process for a true cold start.
- `adb install -r` while the app is running stalls for about 30 s, and the old engine keeps running the old code. Stop the app first; install then takes 0.26 s.
- adbd is a command emulator, not a shell. `am` only knows start, instrument and force-stop. `sh -c`, `run-as`, pipes and `&&` don't work.
- Implicit intents fail with "needs -n PKG/CLASS or -p PKG when no app is running".

## Reproduce

```bash
(cd ~/AndroidStudioProjects/TestingDroidSim && ./gradlew :app:assembleDebug :app:assembleDebugAndroidTest)
bench/bench.sh native all  # with sim and the emulator stopped; uses an instance of its own, `bench`
GOOGLE=1 bench/bench.sh native all  # the same with Google Play services
bench/bench.sh sim all     # with native and the emulator stopped
bench/bench.sh emu all     # with sim and native stopped (`droidcrate down`)
```

Notes on method:
- CPU is per process: every 0.2 s, each backend process's cumulative CPU time is sampled. Host-wide `top` was useless here because macOS's `mediaanalysisd` used about 2 cores in the background.
- Memory is sampled twice a second.
- Native's prepared code was measured by hand: a new Android 15 with an empty `~/Library/Caches/droidcrate-engine`, after a start and three apps. The folder is shared by all versions of Android on the Mac.
- The emulator's perf numbers were taken after a 90 s settle following boot. Right after boot, installs took up to 9 s and starts up to 2.4 s while the Play image finished its own first-boot work.
