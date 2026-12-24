<h1 align="center">droidcrate</h1>

<p align="center">
  <b>Run Android apps and tests on an Apple Silicon Mac, without the Android Emulator.</b><br>
  One CLI: droidsim when it's enough, real Android in a container when it isn't.<br>
  Experimental: the same real Android with no VM at all.
</p>

<p align="center">
  <img alt="macOS on Apple Silicon" src="https://img.shields.io/badge/macOS-Apple%20Silicon-111?logo=apple&logoColor=white">
  <img alt="Android 15 and 17" src="https://img.shields.io/badge/Android-15%20%C2%B7%2017-3ddc84?logo=android&logoColor=white">
  <img alt="Written in bash" src="https://img.shields.io/badge/written%20in-bash-4eaa25?logo=gnubash&logoColor=white">
  <img alt="Version 0.1.7" src="https://img.shields.io/badge/version-0.1.7-257de0">
  <a href="LICENSE"><img alt="License: Apache 2.0" src="https://img.shields.io/badge/license-Apache%202.0-d22128"></a>
</p>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/benchmark-dark.svg">
    <img alt="droidcrate vs the Android Emulator. RAM used on the Mac when idle: sim 0.33 GB, native 1.7 GB, box 3.7 GB, emulator 7.1 GB. CPU to run a 15-test suite: sim 7, native 29, box 21, emulator 190 core-seconds. Time until adb works: sim 0.6 s, native 5.5 s, box 5.7 s with the VM running or 15.3 s with it stopped, emulator 2.8 s from a snapshot or 14.0 s cold. droidsim limits covered: sim 3 of 15, native 14 of 15, box 14 of 15, emulator 15 of 15." src="docs/benchmark-light.svg" width="920">
  </picture>
</p>

## Why

The Android Emulator runs everything, but on a 16 GB Mac it takes about 7 GB of RAM, and it keeps three cores busy while your tests run.
[droidsim](https://developer.android.com/tools/agents/android-cli) (`android apksim`) starts an app in half a second with a third of a GB.
The catch: it fakes the system services, so permission dialogs, deep links, WebView, multi-process apps, network changes and more don't work. It passes 3 of the 15 probes below.

droidcrate puts both behind one command and adds a second backend, the **box**: [redroid](https://github.com/remote-android/redroid-doc) (Android 15 in Docker) inside a small [Lima](https://lima-vm.io) VM.
The box has a real `system_server` and passes 14 of the 15 probes, using half the emulator's RAM and a ninth of its CPU.
`droidcrate run` sends each APK to droidsim unless the APK needs real Android.

A third backend, **native**, is experimental: the box's Android 15 as ordinary macOS processes, without a VM. It passes the same 14 probes with less than half the box's RAM. Its engine is closed source with [its own license](#the-engines-license): free for personal use, students and open-source projects ([see below](#native-real-android-without-a-vm-experimental)).

| | **sim**: droidsim (`android apksim`) | **box**: redroid in a Lima VM | **native**: no VM (experimental) |
|---|---|---|---|
| What it is | Real framework on the host's ART, fake system services, one process | Full Android userspace in a container (real `system_server`) | The box's Android as macOS processes (real `system_server`) |
| Android | 17 (API 37) | 15 (API 35) | 15 (API 35) |
| Ready in | ~0.6 s | ~6 s with the VM up, ~15 s from cold | ~6 s |
| Memory on the Mac | ~0.3–0.4 GB | ~3.4–3.7 GB (VM capped at 4 GB) | ~1.7–2.0 GB |
| Permission dialogs, `pm revoke` | – | ✅ | ✅ |
| Deep links, cross-app UI Automator, lifecycle | – | ✅ | ✅ |
| WebView, `android:process`, tablet sizes | – | ✅ | ✅ |
| Mock location, network on/off | – | ✅ `droidcrate location`, `droidcrate network` | ✅ the same commands with `--native` |
| Google Play services | – | with a GApps image ([see below](#google-play-services)) | – |
| Camera | – | ✅ test-pattern back and front cameras; CameraX preview, analysis and photos work ([see below](#camera)) | ✅ the same cameras; the same CameraX checks pass |

## Install

You need an Apple Silicon Mac with [Homebrew](https://brew.sh).

**One-line installer.** It installs everything droidcrate needs (lima, scrcpy, adb, the Android CLI), skips what you already have, then runs `droidcrate doctor`:

```bash
curl -fsSL https://raw.githubusercontent.com/chingiz/droidcrate/main/install.sh | bash
```

Add `-s -- --up` after `bash` to also create the VM (a few minutes, about 1.5 GB of downloads). Re-run the installer any time to update.

**Homebrew:**

```bash
brew tap chingiz/droidcrate https://github.com/chingiz/droidcrate
brew install chingiz/droidcrate/droidcrate   # the full name also marks it trusted (Homebrew 7)
brew install --cask android-platform-tools android-cli
```

**From a clone:**

```bash
git clone https://github.com/chingiz/droidcrate && cd droidcrate
ln -s "$PWD/droidcrate" "$(brew --prefix)/bin/droidcrate"
brew install lima scrcpy && brew install --cask android-platform-tools android-cli
```

Then, once:

```bash
droidcrate doctor    # checks the tools
droidcrate up        # creates the VM: Ubuntu 24.04 + Docker + the binder module
```

## Use

```bash
droidcrate run app.apk                          # auto: droidsim, or the box if the APK uses Play services
droidcrate run app.apk --needs permissions      # box, clean install, real permission dialogs
droidcrate run app.apk --box --profile tablet   # phone | phone-small | tablet | foldable | tv
droidcrate run app.apk --headless --timeout 15  # CI launch check: exit 124 = still running = pass

droidcrate serial box                           # prints 127.0.0.1:56xx for adb / Android Studio
droidcrate window                               # reopen the window on a running box (scrcpy)
droidcrate stop a1                              # stop one instance; its data is kept
droidcrate screenshot out.png
droidcrate input tap 500 900
droidcrate location 52.2297 21.0122             # mock GPS fix (only foreground apps receive it)
droidcrate network off                          # take the box offline; `network on` brings it back
droidcrate netcheck                             # box has no internet? shows where it stops (Mac, VM, Android)
droidcrate status
droidcrate down                                 # stop all instances and the VM
```

`run` uses the same exit codes as apksim: `0` ok, `1` crashed, `2` couldn't start, `3` ANR, `124` still running at the timeout (the pass case for a launch check).

### How `run` picks a backend

```mermaid
flowchart LR
  run["droidcrate run app.apk"] --> flag{"--sim or --box?"}
  flag -- "--sim" --> sim
  flag -- "--box" --> box
  flag -- neither --> needs{"--needs …, or Play services<br/>in the manifest?"}
  needs -- yes --> box["box<br/>redroid 15 in a Lima VM<br/>real system_server"]
  needs -- no --> sim["sim<br/>droidsim on host ART<br/>~0.6 s, ~0.3 GB"]
```

The manifest check uses `aapt2` from the Android SDK's build-tools, if it's installed. Without it, everything goes to sim unless you pass `--needs` or `--box`.

## Native: real Android without a VM (experimental)

`--native` runs the same Android 15 as the box, with its real `system_server`, as ordinary macOS processes. There is no VM and no emulator: a separate program, droidcrate-engine, answers Android's Linux system calls on macOS and shows the screen in its own window, so scrcpy isn't needed either.

```bash
droidcrate up --native                          # downloads the engine (5 MB), asks about its license, copies Android's files out of the box (2 GB)
droidcrate run app.apk --native                 # own window; --headless, --timeout, --profile, --fresh work as on the box
droidcrate serial native                        # prints 127.0.0.1:56xx for adb / Android Studio
droidcrate screenshot --native out.png          # also input, logcat, location, window, network, netcheck, logs, stop
droidcrate test --annotation FQCN --native      # annotated tests on native instead of the box
```

| Measured 2026-12-24 (box: 2026-12-16) | box | native |
|---|---|---|
| Ready in | 5.7 s with the VM up, 15.3 s from cold | 5.5 s |
| Memory on the Mac, idle | 3.7 GB | 1.7 GB; stopping it gives back 1.2 GB ([why they differ](bench/RESULTS.md#native-backend)) |
| CPU idle (% of one core) | 3.5 % | 1.2 % |
| Cold app start | 0.40 s | 0.46 s |
| CPU for the 15-test suite | 21 core-s | 29 core-s |
| Disk | 5.2 GB | 2.7 GB |
| Probes passed, of 15 | 14 | 14 (the same ones) |

- `run` never picks native by itself; you ask for it with `--native`.
- It needs macOS 14.4 or newer. After you update droidcrate, run `droidcrate up --native` again: it updates the engine and keeps your instances.
- Android's `localhost` is your Mac's `localhost`, and so is `10.0.2.2`, as on the emulator.
- Its internet is the Mac's own, and names are looked up at the first DNS server in the Mac's `/etc/resolv.conf`. `DROIDCRATE_DNS` and `DROIDCRATE_PROXY` work as on the box. It hasn't been tried on a corporate VPN yet.
- Like the box, it has no Play services and renders in software. Video playback, which is black on the box, hasn't been tried. An app that checks its own code in memory can also notice that the engine changed it.
- Instances live in `~/.droidcrate/native/`, and about 400 MB of prepared code in `~/Library/Caches/droidcrate-engine`.

### The engine's license

droidcrate is open source, but droidcrate-engine isn't. It is a compiled program under its own [license agreement](docs/ENGINE-EULA.txt):

- **Free** for personal use, students and teachers, and work on open-source projects (their CI too).
- **At work** it is free for 30 days. After that your company needs a paid license: [open an issue](https://github.com/chingiz/droidcrate/issues) to ask for one, without confidential details.
- You may not pass it on, change it or reverse engineer it. What you make with it is yours, and you may publish benchmarks.

`droidcrate up --native` asks whether you accept it; in scripts, use `droidcrate up --native --accept-eula`.
The parts of Android's runtime in the download keep their own open-source licenses, and the source of the GPL parts is included.
The sim and box backends don't use the engine.

Version 0.1.0 isn't signed by Apple yet. `droidcrate up --native` checks the download's checksum instead. If you download the engine with a browser, macOS warns about it, and Macs managed by a company may refuse to run it.

## Split your instrumented tests

1. Copy [`testing/NeedsFullAndroid.kt`](testing/NeedsFullAndroid.kt) into your test sources and fix its package.
2. Put `@NeedsFullAndroid` on tests that need real Android.
3. From the project root:

```bash
droidcrate test --annotation com.yourapp.testing.NeedsFullAndroid
```

Tests without the annotation run on droidsim, and annotated ones run on the box. This uses AndroidJUnitRunner's own `annotation` and `notAnnotation` arguments, so nothing else in your project changes.

## Benchmarks

Measured on an M5 MacBook Air (10 cores, 16 GB, macOS 27) with one backend running at a time, against the Android Emulator 37.3 running an API 37 Google Play image. Native was measured on 2026-12-24 with the box's VM still running, the rest on 2026-12-15 and 16.
The full write-up is in [bench/RESULTS.md](bench/RESULTS.md), and the raw numbers are in [`bench/results/`](bench/results).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/latency-dark.svg">
  <img alt="Day-to-day latency, median seconds. adb install: sim 0.25, native 0.05, box 0.09, emulator 0.43. Cold app start: sim 0.53, native 0.46, box 0.40, emulator 0.87. One-test round trip: sim 0.49, native 0.47, box 0.40, emulator 0.58." src="docs/latency-light.svg" width="920">
</picture>

| | sim | box | native (experimental) | emulator |
|---|---|---|---|---|
| RAM on the Mac, idle and during tests | **0.3–0.4 GB** | 3.4–3.7 GB | 1.7–2.0 GB | 7.1–7.5 GB |
| CPU idle (% of one core) | **0.5 %** | 3.5 % | 1.2 % | 13.9 % |
| CPU for the 15-test suite | **7 core-s** | 21 core-s | 29 core-s | 190 core-s |
| Ready in, warm / cold | **0.6 s** | 5.7 / 15.3 s | 5.5 s | 2.8 / 14.0 s |
| Disk | 0.6 GB | 5.2 GB | 2.7 GB | 10 GB |

### What each backend can do

The probes are instrumentation tests for the items in droidsim's ["when not to use it"](https://gist.github.com/tajchert/ccc05e87d94c3ab19b3e986afd504d0a#4-when-not-to-use-it) list.
Their sources are in [`bench/probes/`](bench/probes).

| Probe | sim | box | native | emulator |
|---|:-:|:-:|:-:|:-:|
| Instrumentation runs | ✅ | ✅ | ✅ | ✅ |
| Compose `performClick()` (Espresso ≥ 3.6) | ✅ | ✅ | ✅ | ✅ |
| Deep link with `-p <package>` | ✅ | ✅ | ✅ | ✅ |
| Implicit deep link | ❌ | ✅ | ✅ | ✅ |
| WebView inside a test | ❌ | ✅ | ✅ | ✅ |
| UI Automator across apps | ❌ | ✅ | ✅ | ✅ |
| `android:process=":remote"` service | ❌ | ✅ | ✅ | ✅ |
| Mock location reaches the app | ❌ | ✅ | ✅ | ✅ |
| Activity stops when you go HOME | ❌ | ✅ | ✅ | ✅ |
| App sees the network drop | ❌ | ✅ | ✅ | ✅ |
| `pm revoke` takes effect | ❌ | ✅ | ✅ | ✅ |
| Runtime permission dialog | ❌ | ✅ | ✅ | ✅ |
| Tablet size via `wm size` / `wm density` | ❌ | ✅ | ✅ | ✅ |
| Google Play services | ❌ | ❌ | ❌ | ✅ |
| Camera (box and native: test pattern) | ❌ | ✅ | ✅ | ✅ |
| **Passed** | **3** | **14** | **14** | **15** |

Reproduce with `bench/bench.sh sim|box|native|emu all`, then `python3 bench/charts.py` to redraw the charts.

## Configuration

| Env var | Default |
|---|---|
| `DROIDCRATE_IMAGE` | `redroid/redroid:15.0.0_64only-latest` |
| `DROIDCRATE_CAMERA` | `1`; `0` runs the image without droidcrate's camera HAL |
| `DROIDCRATE_SHOW_SECURE` | `1`: screens an app marks secure (`FLAG_SECURE`, common in bank apps) show in the box's window and screenshots; `0` leaves them black, as Android does |
| `DROIDCRATE_ANNOTATION` | none (or pass `--annotation`) |
| `DROIDCRATE_VM` | `droidcrate` |
| `DROIDCRATE_BOOT_TIMEOUT` | `120` seconds |
| `DROIDCRATE_DNS` | the VM's resolver, which follows the Mac's DNS (comma-separate several) |
| `DROIDCRATE_PROXY` | none; `host:port` for Android's HTTP proxy (`127.0.0.1` means the Mac) |
| `DROIDCRATE_PROXY_PAC` | none; a PAC URL instead of `DROIDCRATE_PROXY` |
| `DROIDCRATE_PROXY_EXCLUDE` | none; comma-separated hosts that skip the proxy |
| `DROIDCRATE_ENGINE` | none; another droidcrate-engine program to use for `--native` |
| `DROIDCRATE_NATIVE_BASE_PORT` | `5650`; native instances use this port and the 19 after it |

To change the VM's CPUs or memory, edit [`lima/droidcrate.yaml`](lima/droidcrate.yaml) before `droidcrate up`.

## On a corporate VPN (GlobalProtect and the like)

The box follows the Mac's network: its traffic leaves through the Mac, and Android's DNS goes to the VM's resolver, which uses the Mac's DNS, VPN included. If the box still has no internet, run `droidcrate netcheck`. It checks the Mac, the VM and Android in turn and says what to set:

```bash
DROIDCRATE_DNS=10.0.0.53 droidcrate serial box          # a DNS server your network allows
DROIDCRATE_PROXY=proxy.corp:8080 droidcrate serial box  # if traffic may only leave through a proxy
```

When these settings change, the box restarts with them on its next start; its data is kept.

## Camera

redroid ships no camera, so droidcrate adds two: a small camera HAL ([`camera/hal/`](camera/hal)) gives the box a back and a front camera that show a test pattern (a face-sized oval and a moving bar). The first `droidcrate up` or box start builds it into the box image inside the VM, in a few seconds. Nothing gets compiled on your Mac.

Apps get the streams a phone camera offers: preview, YUV frames and JPEG photos, up to three streams plus a photo at once. CameraX `Preview`, `ImageAnalysis` and `ImageCapture` bind together, so the camera screen of an identity check (KYC) opens, receives frames and takes its photo. redroid's graphics allocator can't make YUV or JPEG buffers, so a small wrapper ([`dc_gralloc.c`](camera/hal/dc_gralloc.c)) sits in front of it and makes them.

What it doesn't do:

- It shows a test pattern, not your Mac's webcam. A step that needs a real face or document (face detection, liveness, card scanning) won't pass.
- Bank apps often refuse rooted or debuggable devices and check Play Integrity. The box passes neither, camera or not.

`DROIDCRATE_CAMERA=0` turns it off. To rebuild the HAL (only if you change it), run `camera/hal/build.sh`; it needs the Android NDK and the Android 15 camera AIDL sources.

## Google Play services

The stock redroid images have no GMS. Build an image with MindTheGapps or LiteGapps for arm64 (for example with `ayasa520/redroid-script`, which goes up to Android 13), then:

```bash
DROIDCRATE_CAMERA=0 DROIDCRATE_IMAGE=my-redroid:13-gapps droidcrate run app.apk --box
```

The camera HAL is built for Android 15, hence `DROIDCRATE_CAMERA=0` on other versions.

You also need to sign in with a Google account inside it. This part is the least tested.

## Known limits

- **Verified:** on an M-series Mac (macOS 27, Lima 2.3, scrcpy 5.1): `doctor`, `up`, `serial box|sim`, `run --box` with a window, `run --sim --headless`, `--headless --timeout`, `location` and `network`, and the same commands with `--native`.
- **Not run yet:** `droidcrate test` with a sim and box split. `test --only native` ran a project's tests through Gradle.
- **No GPU passthrough.** Rendering is software (`redroid_gpu_mode=guest`): fine for tests, too slow for games.
- **Video playback in apps shows black** on the box (stock redroid too): the software decoder can't map its output buffers. Recording the screen works.
- **The camera is a test pattern**, not your webcam: preview, YUV frames and JPEG photos work, but a step that needs a real face or document won't pass. See [Camera](#camera).
- **Android 17 and Espresso:** tests need Espresso ≥ 3.6 (3.7.0 is current). 3.5.x calls `InputManager.getInstance()`, which API 37 removed, so Compose clicks fail on droidsim and on the emulator alike.
- **UI Automator on redroid:** `launcherPackageName` reports `com.android.settings` (FallbackHome). Wait on `currentPackageName` instead.
- **Location is foreground-only:** fixes only reach foreground apps. A location test has to put an activity on screen first.
- **Native libraries:** apps that ship only x86_64 `.so` files won't run. arm64 libraries are fine.
- **Windows:** `run` reuses an open window for the same instance. scrcpy's output goes to `~/.droidcrate/scrcpy-<instance>.log`.
- **Boot problems:** if Android 15 doesn't boot on your VM's kernel, try `DROIDCRATE_IMAGE=redroid/redroid:14.0.0_64only-latest`.

## Uninstall

```bash
droidcrate down && limactl delete droidcrate        # the VM and everything in it
brew uninstall droidcrate                           # if installed with Homebrew
rm -f "$(brew --prefix)/bin/droidcrate"             # if installed with install.sh
rm -rf ~/.droidcrate
rm -rf ~/Library/Caches/droidcrate-engine           # if you used --native
```

## Credits

droidcrate is glue. The work is done by [droidsim / the Android CLI](https://developer.android.com/tools/agents/android-cli), [redroid](https://github.com/remote-android/redroid-doc), [Lima](https://lima-vm.io) and [scrcpy](https://github.com/Genymobile/scrcpy).

## License

[Apache License 2.0](LICENSE). [NOTICE](NOTICE) lists the third-party code inside the prebuilt camera HAL.
The optional droidcrate-engine, which `up --native` downloads, is closed source under [its own license](docs/ENGINE-EULA.txt).
droidsim, redroid, Lima and scrcpy aren't part of this repo; each has its own license.
