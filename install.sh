#!/usr/bin/env bash
# droidcrate installer for Apple Silicon Macs.
#
#   curl -fsSL https://raw.githubusercontent.com/chingiz/droidcrate/main/install.sh | bash
#   curl -fsSL https://raw.githubusercontent.com/chingiz/droidcrate/main/install.sh | bash -s -- --up
#
# What it does (re-run it any time to update):
#   1. installs the dependencies with Homebrew, skipping any you already have:
#      lima, scrcpy (formulae), android-platform-tools (adb), android-cli (droidsim),
#      android-ndk (casks)
#   2. puts droidcrate in ~/.droidcrate/src and links it into Homebrew's bin directory
#   3. runs `droidcrate doctor`; with --up it also creates the VM (a few minutes, ~1.5 GB download)
#
# Env: DROIDCRATE_REPO (owner/name), DROIDCRATE_REF (branch or tag), DROIDCRATE_SRC (install dir)
set -euo pipefail

REPO="${DROIDCRATE_REPO:-chingiz/droidcrate}"
REF="${DROIDCRATE_REF:-main}"
SRC="${DROIDCRATE_SRC:-$HOME/.droidcrate/src}"

if [[ -t 1 ]]; then B=$'\033[1m'; G=$'\033[32m'; Y=$'\033[33m'; R=$'\033[31m'; N=$'\033[0m'; else B=; G=; Y=; R=; N=; fi
step() { echo "${B}==>${N} ${B}$*${N}"; }
ok()   { echo "  ${G}✓${N} $*"; }
warn() { echo "  ${Y}!${N} $*"; }
fail() { echo "${R}error:${N} $*" >&2; exit 1; }

main() {
  local up=0 arg
  for arg in "$@"; do
    case "$arg" in
      --up) up=1 ;;
      -h|--help) echo "usage: install.sh [--up]   (--up also creates the VM for the box backend)"; return 0 ;;
      *) fail "unknown option: $arg" ;;
    esac
  done

  step "Checking this Mac"
  [[ "$(uname -s)" == Darwin && "$(uname -m)" == arm64 ]] || fail "droidcrate needs an Apple Silicon Mac (macOS on arm64)."
  ok "macOS $(sw_vers -productVersion) on $(sysctl -n machdep.cpu.brand_string 2>/dev/null || echo arm64)"

  local brew; brew="$(command -v brew || true)"
  [[ -z "$brew" && -x /opt/homebrew/bin/brew ]] && brew=/opt/homebrew/bin/brew
  if [[ -z "$brew" ]]; then
    fail "Homebrew is needed. Install it first, then re-run this script:
  /bin/bash -c \"\$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)\""
  fi
  eval "$("$brew" shellenv)"
  ok "Homebrew $("$brew" --version | head -1 | awk '{print $2}')"

  step "Installing dependencies"
  local f c
  for f in lima scrcpy; do
    if brew list --formula "$f" >/dev/null 2>&1; then ok "$f (already installed)"
    else brew install "$f" </dev/null && ok "$f"; fi
  done
  # Casks; skipped when the tool is already on PATH (e.g. adb from Android Studio's SDK)
  for c in android-platform-tools:adb android-cli:android; do
    if command -v "${c#*:}" >/dev/null 2>&1; then ok "${c%%:*} (${c#*:} already on PATH)"
    else brew install --cask "${c%%:*}" </dev/null && ok "${c%%:*}"; fi
  done
  if [[ -n "${ANDROID_NDK_HOME:-}" && -x "${ANDROID_NDK_HOME}/ndk-build" ]] \
     || [[ -x /opt/homebrew/share/android-ndk/ndk-build ]] \
     || [[ -x /usr/local/share/android-ndk/ndk-build ]] \
     || command -v ndk-build >/dev/null 2>&1; then
    ok "android-ndk (already installed)"
  else
    brew install --cask android-ndk </dev/null && ok "android-ndk"
  fi

  step "Installing droidcrate"
  if brew list --formula droidcrate >/dev/null 2>&1; then
    ok "droidcrate is installed with Homebrew; update it with: brew upgrade droidcrate"
  else
    if [[ -d "$SRC/.git" ]]; then
      git -C "$SRC" fetch --quiet --depth 1 origin "$REF" </dev/null
      git -C "$SRC" reset --quiet --hard FETCH_HEAD
      ok "updated $SRC to $REF ($(git -C "$SRC" rev-parse --short HEAD))"
    else
      mkdir -p "$(dirname "$SRC")"
      if command -v gh >/dev/null 2>&1 && gh auth status >/dev/null 2>&1; then
        gh repo clone "$REPO" "$SRC" -- --quiet --depth 1 --branch "$REF" </dev/null   # also works while the repo is private
      else
        git clone --quiet --depth 1 --branch "$REF" "https://github.com/$REPO.git" "$SRC" </dev/null
      fi
      ok "cloned $REPO ($REF) into $SRC"
    fi
    local bin; bin="$(brew --prefix)/bin"
    if [[ -e "$bin/droidcrate" && ! -L "$bin/droidcrate" ]]; then
      warn "$bin/droidcrate exists and isn't a link; leaving it alone"
    else
      ln -sf "$SRC/droidcrate" "$bin/droidcrate"
      ok "linked $bin/droidcrate"
    fi
  fi

  step "Checking the setup"
  droidcrate doctor || warn "doctor found something missing (see above)"

  if [[ $up -eq 1 ]]; then
    step "Creating the VM for the box backend"
    droidcrate up
  fi

  echo
  echo "${G}${B}droidcrate $(droidcrate version) is installed.${N}"
  limactl list -q 2>/dev/null | grep -qx "${DROIDCRATE_VM:-droidcrate}" \
    || echo "  droidcrate up            # once: create the VM for the box backend (a few minutes)"
  echo "  droidcrate run app.apk   # run an APK (droidsim, or the box when it needs real Android)"
  echo "  droidcrate help          # everything else"
}

main "$@"   # everything is inside main, so `curl | bash` reads the whole script before running it
