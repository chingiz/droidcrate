<h1 align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.svg">
    <img alt="droidcrate" src="docs/logo-light.svg" width="416">
  </picture>
</h1>

<p align="center">
  <b>Real Android on Apple Silicon. No VM, no emulator.</b><br>
  Android 10 to 16, or Android 7, runs as ordinary macOS processes, on about a quarter of the Android Emulator's RAM.<br>
  One command runs your APK or your tests.
</p>

<p align="center">
  <img alt="macOS on Apple Silicon" src="https://img.shields.io/badge/macOS-Apple%20Silicon-111?logo=apple&logoColor=white">
  <img alt="No virtual machine" src="https://img.shields.io/badge/virtual%20machine-none-257de0">
  <img alt="Android 7.0 and 10 to 16" src="https://img.shields.io/badge/Android-7.0%20%7C%2010%20to%2016-3ddc84?logo=android&logoColor=white">
  <img alt="Version 0.4.2, experimental" src="https://img.shields.io/badge/version-0.4.2%20experimental-e8912d">
  <a href="#license"><img alt="License: Apache 2.0, engine free for personal use" src="https://img.shields.io/badge/license-Apache%202.0%20%2B%20personal%20use%20engine-d22128"></a>
</p>

```bash
curl -fsSL https://raw.githubusercontent.com/chingiz/droidcrate/main/install.sh | bash
droidcrate up                      # opens Android in a window (first: a 769 MB download)
droidcrate run app.apk --native    # installs and opens your app
```

<p align="center">
  <img alt="Two Android phones on a Mac's screen, each with a dark frame, buttons at its side and a floating bar above it. One shows the camera app, the other Android's settings." src="docs/window.png" width="620">
</p>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/benchmark-dark.svg">
    <img alt="droidcrate vs the Android Emulator. RAM used on the Mac when idle: native 1.9 GB, sim 0.31 GB, emulator 7.1 GB. CPU to run a 15-test suite: native 34, sim 8, emulator 190 core-seconds. Time until adb works: native 2.5 s, sim 0.6 s, emulator 2.8 s from a snapshot or 14.0 s cold. Features that work, of the 15 tested: native 15 with Google Play services switched on and 14 without, sim 3, emulator 15." src="docs/benchmark-light.svg" width="920">
  </picture>
</p>

## Why

The Android Emulator boots a virtual machine. On a 16 GB Mac it takes about 7 GB of RAM, and it keeps three cores busy while your tests run.

An Apple Silicon Mac has the same kind of CPU as an Android phone, so no VM is needed to run Android's code. droidcrate's **native** backend leaves it out:

- **Real Android.** The real `system_server`, permission dialogs, deep links, WebView, multi-process apps and a camera. It passes 14 of the [15 probes below](#what-each-backend-can-do), and all 15 with Google Play services switched on.
- **Light.** 1.9 GB of RAM when idle, against 7.1 GB for the emulator, and less than a fifth of its CPU for the same test suite.
- **Quick.** adb answers after 2.5 seconds, and apps install in less than 0.1 seconds. The emulator needs 14 seconds from cold, or 2.8 from a snapshot.
- **Google Play services, if you want them.** `droidcrate google on` adds [microG](https://microg.org), the open replacement: push messages, maps, location and Google sign-in ([see below](#google-play-services)).
- **The version you need.** Android 15 comes by itself; `--api N` adds 10, 11, 12, 12L, 13, 14, 16 or 7.0 next to it, each with its own data ([see below](#android-versions)).
- **Works with your tools.** It is an adb device called "droidcrate native", so Android Studio, Gradle and instrumented tests see it like any other.

It is **experimental**: rendering is in software, and so far it has only been tested on one Mac.

### How it works

Android's programs are arm64 code that expects a Linux kernel. [droidcrate-engine](https://github.com/chingiz/droidcrate-engine) loads them into ordinary macOS processes, about 80 of them, and answers their Linux system calls itself: files, memory, threads, binder, sockets. The code runs directly on the CPU, without translation and without Apple's Hypervisor framework.
Android's runtime, ART, keeps its heap below 4 GB, a range that macOS doesn't give to arm64 programs, so the engine brings a patched build of it.

## Two backends, one command

Native is real Android. **Sim** is [droidsim](https://developer.android.com/tools/agents/android-cli) (`android apksim`), Google's own tool: even lighter, but it fakes the system services.

| | **native** (experimental) | **sim**: droidsim |
|---|---|---|
| What it is | Full Android as macOS processes (real `system_server`) | Real framework on the host's ART, fake system services, one process |
| Android | 15 (API 35), or 7.0, 10 to 14, 16 | 17 (API 37) |
| Ready in | ~3 s | ~0.6 s |
| Memory on the Mac | ~1.9–2.1 GB | ~0.3–0.4 GB |
| Permission dialogs, `pm revoke` | ✅ | – |
| Deep links, cross-app UI Automator, lifecycle | ✅ | – |
| WebView, `android:process`, tablet sizes | ✅ | – |
| Mock location, network on/off | ✅ | – |
| Camera | ✅ back and front: a test picture, or your Mac's camera; photos and video ([see below](#camera)) | – |
| Google Play services | ✅ microG, with `droidcrate google on` ([see below](#google-play-services)) | – |
| Name in Android Studio | droidcrate native | droidsim (set by Google's tool) |

## Install

You need an Apple Silicon Mac with [Homebrew](https://brew.sh), and macOS 14.4 or newer for native.

**One-line installer.** It installs adb and the Android CLI (for sim) if you don't have them, then runs `droidcrate doctor`:

```bash
curl -fsSL https://raw.githubusercontent.com/chingiz/droidcrate/main/install.sh | bash
```

**Homebrew:**

```bash
brew tap chingiz/droidcrate https://github.com/chingiz/droidcrate
brew install chingiz/droidcrate/droidcrate   # the full name also marks it trusted (Homebrew 6 and newer)
brew install --cask android-platform-tools android-cli
```

**From a clone:**

```bash
git clone https://github.com/chingiz/droidcrate && cd droidcrate
ln -s "$PWD/droidcrate" "$(brew --prefix)/bin/droidcrate"
brew install --cask android-platform-tools android-cli
```

Then start native:

```bash
droidcrate up
```

The first time, this downloads the engine (40 MB) and Android 15 (769 MB from Google), and prepares them, which takes about 10 seconds. Android comes under the [license of the Android SDK](https://developer.android.com/studio/terms): `droidcrate up` asks whether you accept it, unless you did so in Android Studio (in scripts: `--accept-license`). An interrupted download continues when you run it again. Afterwards it takes 2.7 GB on disk.

Then Android starts and its window opens. From then on, `droidcrate up` is the way to start it: that takes a few seconds. Closing the window leaves Android running, until `droidcrate stop`.

Sim needs no setup.

### Updating

Update droidcrate the way you installed it: run the one-line installer again, `brew update && brew upgrade droidcrate`, or `git pull` in your clone. Then run `droidcrate up`. It updates the engine, restarts Android with it, and keeps your apps and data.

**Coming from 0.3 or older:** native now runs Android 15 as Google publishes it. Before, it was the build of the [redroid](https://github.com/remote-android/redroid-doc) project. `droidcrate up` tells you so and asks before it downloads the new one; until that is ready, your device keeps running. Then your apps move over with their data and permissions, and so do the files in `/sdcard` and the registration of Google Play services. Settings, accounts and contacts can't move, and apps that keep keys in Android's key store start anew. The old device and the old Android stay on your Mac until you say they can go.

**Coming from 0.1:** version 0.2.0 dropped the third backend, `box`, and its Linux VM, because native runs the same Android without one. If that VM is still on your Mac, `droidcrate up` asks whether to delete it, with the apps and data inside it. It also clears Lima's download cache, unless you have other Lima VMs. Nothing is deleted without a yes.

droidcrate doesn't need Lima and scrcpy any more either. If you don't use them for anything else:

```bash
brew uninstall lima scrcpy
```

## Use

```bash
droidcrate up                                      # starts Android and opens its window; --headless: no window
droidcrate run app.apk --native                    # installs and opens the app in its own Mac window
droidcrate run app.apk --native --profile tablet   # phone | phone-small | tablet | foldable | tv
droidcrate run app.apk --native --headless --timeout 15   # CI launch check: exit 124 = still running = pass
droidcrate run app.apk --sim                       # the same on droidsim
droidcrate run app.apk --api 24                    # on Android 7.0; the other commands take --api, too
droidcrate versions                                # the versions of Android there are, and which are on this Mac
droidcrate serial native                           # prints 127.0.0.1:56xx for adb / Android Studio

droidcrate window                                  # reopen the window
droidcrate screenshot out.png
droidcrate input tap 500 900
droidcrate location 52.2297 21.0122                # mock GPS fix (only foreground apps receive it)
droidcrate camera on                               # apps see what your Mac's camera sees; `camera off` ends it
droidcrate google on                               # Google Play services (microG); `google off` takes them out
droidcrate network off                             # take it offline; `network on` brings it back
droidcrate netcheck                                # no internet? shows where it stops
droidcrate certificates add                        # on a company's network that opens HTTPS: trust its certificate, as your Mac does
droidcrate logs                                    # Android's and the engine's logs
droidcrate stop                                    # its data is kept
droidcrate status
droidcrate down                                    # stop all instances
```

Native's window is the phone itself. Drag its frame or the bar to move it, and a corner to change its size. The buttons at the side are Power and the volume; hold them as on a real phone. The bar has Home, a screenshot button (it saves to your Desktop) and Rotate. ⌘4 makes it as large as your screen allows, and Window > Show Frame takes the frame away.

`run` uses the same exit codes as apksim: `0` ok, `1` crashed, `2` couldn't start, `3` ANR, `124` still running at the timeout (the pass case for a launch check).

### How `run` picks a backend

```bash
droidcrate run app.apk                          # auto: sim, or native if the APK uses Play services
droidcrate run app.apk --needs permissions      # native, clean install, real permission dialogs
```

```mermaid
flowchart LR
  run["droidcrate run app.apk"] --> flag{"--native or --sim?"}
  flag -- "--native" --> native
  flag -- "--sim" --> sim
  flag -- neither --> needs{"--needs …, or Play services<br/>in the manifest?"}
  needs -- yes --> native["native<br/>Android 15 as macOS processes<br/>real system_server"]
  needs -- no --> sim["sim<br/>droidsim on host ART<br/>~0.6 s, ~0.3 GB"]
```

The manifest check uses `aapt2` from the Android SDK's build-tools, if it's installed. Without it, everything goes to sim unless you pass `--needs` or `--native`. On native, switch Play services on with `droidcrate google on`.

## Android versions

Native runs Android 15 unless you ask for another version:

```bash
droidcrate up --api 33                 # starts Android 13 in a window of its own
droidcrate run app.apk --api 33        # runs your app on it
droidcrate test --only native --api 33 --annotation com.yourapp.testing.NeedsFullAndroid
droidcrate versions                    # what there is, its size, and what is on this Mac
droidcrate versions remove 33          # deletes that version's files, after a yes
```

Each version is a device of its own, here `api33`, with its own data and adb port. They can run at the same time. A version is downloaded from Google when you first ask for it. A device can't change its version later, but you can have several devices of one version: `--api 33 --instance NAME`.

| Android | 7.0 | 10, 11 | 12, 12L | 13, 14 | 15 | 16 |
|---|:-:|:-:|:-:|:-:|:-:|:-:|
| `--api` | 24 | 29, 30 | 31, 32 | 33, 34 | 35, or nothing | 36 |
| Download, in MB | 306 | 498, 548 | 635, 643 | 672, 705 | 769 | 811 |
| On disk, in GB | 1.0 | 1.2, 1.5 | 1.6 | 1.7, 2.0 | 2.0 | 2.2 |
| Apps, window, adb, internet, `/sdcard`, sound | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| Permissions, deep links, location, rotation, going offline | ✅ | ✅ | ✅ | ✅ | ✅ | ✅ |
| Camera | not yet | not yet | not yet | ✅ | ✅ | ✅ |
| Google Play services (microG) | not yet | not yet | not yet | not yet | ✅ | not yet |
| Recording H.264 video | ❌ | ✅ | ✅ | ✅ | ✅ | ✅ |
| Screenshots of `FLAG_SECURE` screens | ❌ | ❌ | ❌ | ❌ | ✅ | ✅ |
| Version of WebView | 52 | 74, 83 | 91, 95 | 101, 113 | 124 | 133 |
| [Probes](#what-each-backend-can-do) passed, of 15 | 13 | 13 | 13 | 14 | 14, or 15 with Play services | 14 |

- **Android 12 to 14** run with the newer runtime of Android 15, so the first `up` also downloads that version if it isn't on your Mac. Phones get newer runtimes in the same way, as updates from Google.
- **`FLAG_SECURE` screens** (bank apps use them) can't be taken as a screenshot up to Android 14. The window shows them on every version.
- **Android 10** has a bug of its own that newer versions don't have: `am start -W` never returns for an activity that ends at once.
- **Android 7.0** is as Google left it in 2017, which is what your users with old phones have, too. It doesn't know the certificate authority of Let's Encrypt, so apps can't open sites that use it (wikipedia.org is one), unless they bring that certificate themselves. `droidcrate certificates add letsencrypt.org` gives it to Android. Its own H.264 encoder crashes; VP8 works.

Android 7.1 to 9, and 17, aren't there yet. What else is missing or broken is [below](#what-still-needs-fixing).

## More about native

- Android's `localhost` is your Mac's `localhost`, and so is `10.0.2.2`, as on the emulator.
- It renders in software. An app that checks its own code in memory can notice that the engine changed it.
- Shared storage (`/sdcard`) works with `adb push`, the file picker and the gallery. Every app can see and change all files there, which a phone wouldn't allow.
- Instances live in `~/.droidcrate/native/`, each with its data and the window's size and place, and about 400 MB of prepared code in `~/Library/Caches/droidcrate-engine` (twice that with Google Play services).
- The engine isn't signed by Apple yet. `droidcrate up` checks the download's checksum instead. If you download the engine with a browser, macOS warns about it, and Macs managed by a company may refuse to run it.
- To build the engine yourself, clone [droidcrate-engine](https://github.com/chingiz/droidcrate-engine) next to your clone of droidcrate; `droidcrate up` then builds and uses that one.

## What still needs fixing

**Broken**

- **There is no Bluetooth**, and some pages of Android's Settings crash because of that: "Developer options" on Android 14 and 15, "Accessibility" on 13 to 16, and "Connected devices" on 12 to 14 and 16. Until that is fixed, developer settings can be changed with adb, for example `adb shell setprop debug.layout true`.
- On Android 11, "Power off" in the power menu hangs at "Shutting down…"; `droidcrate stop api30` ends it.
- Settings shows a wrong size for the storage on Android 14 and older.
- Android 7.0 has no OpenGL ES 1, and no WebGL in WebView.

**Missing**

- The camera on Android 7.0 to 12L, and Google Play services on every version but 15.
- Debugging native code: `lldb` can't attach. Java and Kotlin debugging works.
- Phones with 16 KB pages: native always has 4 KB pages, `--sim` has 16.
- Drawing with the Mac's graphics chip. The CPU does it for now, which is slow for games.
- Apple's signature for the engine ([more](#more-about-native)).

**Not tried yet**

- A sign-in with a Google account, real bank apps, and other Macs than an M5 MacBook Air.

The engine's own list goes into more detail: [known gaps](https://github.com/chingiz/droidcrate-engine#known-gaps). If you find something else, please open an [issue](https://github.com/chingiz/droidcrate/issues).

## Is your app ready for 16 KB pages?

Newer phones can have memory pages of 16 KB instead of 4, and Google Play [asks for support](https://developer.android.com/guide/practices/page-sizes) from apps that target Android 15 or newer. Only native libraries (`.so` files) can have a problem with it. `droidcrate run` looks at those in your APK and tells you which ones aren't ready:

```
droidcrate: this app isn't ready for phones with 16 KB pages, and Google Play asks for that if it targets Android 15 or newer:
droidcrate:   built for 4 KB: libfoo.so (take a newer version of the library, or build it with NDK r28 or newer)
droidcrate:   native has 4 KB pages, so it runs here; sim has 16 KB. More: https://developer.android.com/guide/practices/page-sizes
```

It is only a hint: the app starts all the same, and the exit code doesn't change. The check sees how a library was built and packed, but not whether its code expects pages of 4 KB. To try that, run the app with `--sim`, which has 16 KB pages.

## Split your instrumented tests

1. Copy [`testing/NeedsFullAndroid.kt`](testing/NeedsFullAndroid.kt) into your test sources and fix its package.
2. Put `@NeedsFullAndroid` on tests that need real Android.
3. From the project root:

```bash
droidcrate test --annotation com.yourapp.testing.NeedsFullAndroid
```

Tests without the annotation run on sim, and annotated ones on native. This uses AndroidJUnitRunner's own `annotation` and `notAnnotation` arguments, so nothing else in your project changes.

## Benchmarks

Measured on an M5 MacBook Air (10 cores, 16 GB, macOS 27) against the Android Emulator 37.3 running an API 37 Google Play image. Native (Android 15, version 0.4.0) was measured on 2026-12-29, sim on 2026-12-26, the emulator on 2026-12-15 and 16.
The full write-up is in [bench/RESULTS.md](bench/RESULTS.md), and the raw numbers are in [`bench/results/`](bench/results).

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/latency-dark.svg">
  <img alt="Day-to-day latency, median seconds. adb install: native 0.07, sim 0.26, emulator 0.43. Cold app start: native 0.46, sim 0.54, emulator 0.87. One-test round trip: native 0.48, sim 0.48, emulator 0.58." src="docs/latency-light.svg" width="920">
</picture>

| | native (experimental) | sim | emulator |
|---|---|---|---|
| RAM on the Mac, idle and during tests | 1.9–2.1 GB ([how it's counted](bench/RESULTS.md#memory-of-native)) | **0.3–0.4 GB** | 7.1–7.5 GB |
| CPU idle (% of one core) | 1.6 % | **1.1 %** | 13.9 % |
| CPU for the 15-test suite | 34 core-s | **8 core-s** | 190 core-s |
| Ready in, warm / cold | 2.5 s | **0.6 s** | 2.8 / 14.0 s |
| Disk | 2.6 GB | 0.6 GB | 10 GB |

### What each backend can do

The probes are instrumentation tests for the items in droidsim's ["when not to use it"](https://gist.github.com/tajchert/ccc05e87d94c3ab19b3e986afd504d0a#4-when-not-to-use-it) list.
Their sources are in [`bench/probes/`](bench/probes).

| Probe | native | sim | emulator |
|---|:-:|:-:|:-:|
| Instrumentation runs | ✅ | ✅ | ✅ |
| Compose `performClick()` (Espresso ≥ 3.6) | ✅ | ✅ | ✅ |
| Deep link with `-p <package>` | ✅ | ✅ | ✅ |
| Implicit deep link | ✅ | ❌ | ✅ |
| WebView inside a test | ✅ | ❌ | ✅ |
| UI Automator across apps | ✅ | ❌ | ✅ |
| `android:process=":remote"` service | ✅ | ❌ | ✅ |
| Mock location reaches the app | ✅ | ❌ | ✅ |
| Activity stops when you go HOME | ✅ | ❌ | ✅ |
| App sees the network drop | ✅ | ❌ | ✅ |
| `pm revoke` takes effect | ✅ | ❌ | ✅ |
| Runtime permission dialog | ✅ | ❌ | ✅ |
| Tablet size via `wm size` / `wm density` | ✅ | ❌ | ✅ |
| Google Play services | ✅ with `droidcrate google on` | ❌ | ✅ |
| Camera | ✅ | ❌ | ✅ |
| **Passed** | **15**, or 14 without Play services | **3** | **15** |

Reproduce with `bench/bench.sh sim|native|emu all`, then `python3 bench/charts.py` to redraw the charts.

## Configuration

| Env var | Default |
|---|---|
| `DROIDCRATE_SHOW_SECURE` | `1`: screens an app marks secure (`FLAG_SECURE`, common in bank apps) show in the window and in screenshots; `0` leaves them black, as Android does. Only on Android 15 and 16 |
| `DROIDCRATE_ANNOTATION` | none (or pass `--annotation`) |
| `DROIDCRATE_BOOT_TIMEOUT` | `120` seconds |
| `DROIDCRATE_DNS` | none: macOS looks names up for Android, by the VPN's rules, too. Or a DNS server that Android asks itself (comma-separate several) |
| `DROIDCRATE_PROXY` | none; `host:port` for Android's HTTP proxy (`127.0.0.1` means the Mac) |
| `DROIDCRATE_PROXY_PAC` | none; a PAC URL instead of `DROIDCRATE_PROXY` |
| `DROIDCRATE_PROXY_EXCLUDE` | none; comma-separated hosts that skip the proxy |
| `DROIDCRATE_ENGINE` | none; another droidcrate-engine program to use |
| `DROIDCRATE_NATIVE_BASE_PORT` | `5650`; native instances use this port and the 39 after it |
| `DROIDCRATE_STATE` | `~/.droidcrate`; where the engine, the instances and their logs are kept |

All of them are for native, except `DROIDCRATE_ANNOTATION` and `DROIDCRATE_STATE`, which are for both.

## On a corporate VPN (GlobalProtect and the like)

Native uses the Mac's own network, and since 0.4.1 macOS itself looks names up for Android, so both follow the VPN.

If an app has no internet, run `droidcrate netcheck`. It checks the Mac and Android in turn, names the step that fails, and says what to do about it.

**Your company's firewall opens HTTPS.** Many do: they read the traffic and sign it again with a certificate of the company. Your Mac was set up to trust that one, Android wasn't, so its apps refuse every connection. Let Android trust it, too:

```bash
droidcrate certificates add                 # takes the authority behind your network's HTTPS, if your Mac trusts it
droidcrate certificates add git.corp:8443   # or the one behind another server
droidcrate certificates add company-ca.pem  # or one from a file
droidcrate certificates                     # shows what you have added
droidcrate certificates remove              # Android trusts its own list only
```

This goes for all your native Androids, and restarts those that run; their data is kept. Whoever holds the key of such an authority can read what apps send over HTTPS, so only add one that you would trust on your Mac. Apps that accept nothing but their own certificate, as some bank apps do, still refuse the connection.

**Your network only allows certain DNS servers or a proxy:**

```bash
DROIDCRATE_DNS=10.0.0.53 droidcrate serial native          # a DNS server your network allows
DROIDCRATE_PROXY=proxy.corp:8080 droidcrate serial native  # if traffic may only leave through a proxy
```

When these settings change, Android restarts with them on its next start; its data is kept.

The first `droidcrate up` needs `dl.google.com`. If your company network blocks it, run that once off the VPN.

## Google Play services

Many apps need Google Play services. Native can have, on Android 15, [microG](https://microg.org), an open-source replacement for them that [LineageOS](https://wiki.lineageos.org/) supports, too:

```bash
droidcrate google on       # downloads microG once (113 MB, from GitHub) and restarts Android in some 7 seconds
droidcrate google          # on or off?
droidcrate google off
```

Your apps and data stay. The setting is kept for each instance (`--instance N`), and off to begin with. It takes 0.7 GB of disk and about 80 MB more memory. The very first start of an Android with it takes some 3 seconds longer, until Google knows it: apps that ask for push messages before that are refused.

| Checked with Google's own libraries | |
|---|---|
| Google's test whether Play services are there (`GoogleApiAvailability`) | ✅ |
| Location (`FusedLocationProviderClient`), also from `droidcrate location` | ✅ |
| Google Maps in apps | ✅ about 28 pictures a second; the map is OpenStreetMap's |
| Addresses of places (`Geocoder`) | ✅ from OpenStreetMap |
| Security provider (`ProviderInstaller`) | ✅ |
| Push messages (Firebase) | ✅ sent from the Firebase console, without a Google account on Android; also if the app is closed or Android was restarted |
| Google sign-in | opens Google's sign-in page; not tried with an account yet |
| Play Store, buying in apps | – |
| Play Integrity | – so apps that insist on it, many bank apps among them, still refuse |

While it is on, Android introduces itself to Google's servers, as every phone does. microG's own settings are in the app "microG Settings". Install apps after switching it on, or install them again: many only ask for push messages at their first start.

## Camera

Native has, on Android 15, a back and a front camera. They show a test picture, the word "droidcrate" with a moving line, until you switch on your Mac's camera:

```bash
droidcrate camera on       # apps see what the Mac's camera sees
droidcrate camera          # on or off?
droidcrate camera off      # back to the test picture
```

This works while an app is open. The first time, macOS asks whether "droidcrate" may use the camera. The Mac's camera only runs while an Android app uses the camera, so its green light goes off when you leave the app. The setting is kept for each instance (`--instance N`), also when Android restarts.

Apps get the streams a phone camera offers: preview, YUV frames and JPEG photos, up to three streams plus a photo at once. Android's camera app takes photos and records videos. CameraX `Preview`, `ImageAnalysis` and `ImageCapture` bind together, so the camera screen of an identity check (KYC) opens, receives frames and takes its photo.

What it doesn't do:

- Focus, zoom, flash and exposure don't change anything.
- A phone that is held upright sees the middle of the Mac's wide picture. Both cameras show the same one.
- macOS may ask for the camera again after an update, because the engine isn't signed by Apple yet.
- Bank apps often refuse rooted or debuggable devices and check Play Integrity. Native passes neither, camera or not.

## Known limits

- **Tested on one Mac** so far (M5, macOS 27).
- **Not run yet:** `droidcrate test` with a split between sim and native. `test --only native` ran a project's tests through Gradle.
- **Google Play services are microG's,** not Google's: some features are missing, and Google can break others at any time.
- **No GPU.** Rendering is in software: fine for tests, too slow for games.
- **Android 17 and Espresso:** tests need Espresso ≥ 3.6 (3.7.0 is current). 3.5.x calls `InputManager.getInstance()`, which API 37 removed, so Compose clicks fail on droidsim and on the emulator alike.
- **UI Automator on native:** `launcherPackageName` reports `com.android.settings` (FallbackHome). Wait on `currentPackageName` instead.
- **Location is foreground-only:** fixes only reach foreground apps. A location test has to put an activity on screen first.
- **16 KB pages:** native has 4 KB pages, as most phones do. For phones with 16 KB, see [above](#is-your-app-ready-for-16-kb-pages).
- **No Bluetooth.** Android's own Settings doesn't expect that: its page "Accessibility" closes with an error on Android 13 and newer, and "Connected devices" on 12 to 14.
- **Native libraries:** apps that ship only x86_64 or 32-bit Arm `.so` files won't run, on any version of Android. arm64 libraries are fine.
- The engine has its own list of [known gaps](https://github.com/chingiz/droidcrate-engine#known-gaps).

## Uninstall

```bash
droidcrate down
brew uninstall droidcrate                           # if installed with Homebrew
rm -f "$(brew --prefix)/bin/droidcrate"             # if installed with install.sh
rm -rf ~/.droidcrate ~/Library/Caches/droidcrate-engine
```

## Credits

The Android that native runs is [AOSP](https://source.android.com), as Google builds and publishes it for its emulator, with a patched build of AOSP's ART and drivers of its own; drawing is done by Google's [SwiftShader](https://github.com/google/swiftshader). Sim is Google's [droidsim](https://developer.android.com/tools/agents/android-cli), part of the Android CLI.

## License

This repo is under the [Apache License 2.0](LICENSE).
[droidcrate-engine](https://github.com/chingiz/droidcrate-engine), which `droidcrate up` installs, is free for personal use under [its own license](https://github.com/chingiz/droidcrate-engine/blob/main/LICENSE). Android and droidsim aren't part of either; they have their own licenses.
