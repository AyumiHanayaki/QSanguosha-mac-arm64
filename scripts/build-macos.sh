#!/usr/bin/env bash
#
# One-shot macOS (Apple Silicon) build for QSanguosha.
#
#   bash scripts/build-macos.sh                 # install deps if needed, build, package, install
#   bash scripts/build-macos.sh --clean         # same, but start from a clean build dir
#   bash scripts/build-macos.sh --no-install    # never run "brew install"; only check
#   bash scripts/build-macos.sh --skip-install  # build dist/ only; don't copy to Applications
#
# Result: dist/QSanguosha.app (self-contained, ad-hoc signed), then copied to
# /Applications/QSanguosha.app (or ~/Applications if /Applications is not
# writable; never uses sudo). If the game is running, the copy is skipped.
# Full log: build-macos.log in the repository root. If something fails, the
# last 50 lines are printed; please send the whole log file back.
#
# Safe to run repeatedly: the CMake build dir is reused (incremental), and the
# app is assembled in a staging dir and only moved to dist/ once it is complete
# and signed, so a failed run never leaves a half-built app behind. The
# installed copy is likewise replaced only after the new one is fully copied.

set -Eeuo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LOG_FILE="$REPO_ROOT/build-macos.log"
BUILD_DIR="$REPO_ROOT/build-macos"
DIST_DIR="$REPO_ROOT/dist"
STAGE_DIR="$DIST_DIR/.staging"
APP_NAME="QSanguosha"
FINAL_APP="$DIST_DIR/$APP_NAME.app"
STAGE_APP="$STAGE_DIR/$APP_NAME.app"
# Deployment target = this Mac's major version, matching the Homebrew Qt bottles
# (avoids "built for newer macOS" linker warnings). Set in check_platform.
MIN_MACOS=""
BREW_FORMULAE=(qt cmake swig freetype)

# Game data copied into Contents/Resources (the app chdirs there at startup;
# see src/main.cpp). Same set as the upstream Linux install (linux.mk), plus
# qss/ and ui-script/ which the code also reads.
DATA_DIRS=(audio diy etc font image lang lua qss scenarios skins ui-script)
OPTIONAL_DATA_DIRS=(extensions)
DATA_FILES=(sanguosha.qm qt_zh_CN.qm)

OPT_CLEAN=0
OPT_INSTALL=1
OPT_SKIP_INSTALL=0

# Install destinations. Overridable via environment (used by tests).
SYSTEM_APPS_DIR="${QSGS_SYSTEM_APPS_DIR:-/Applications}"
USER_APPS_DIR="${QSGS_USER_APPS_DIR:-$HOME/Applications}"
INSTALLED_APP=""
INSTALL_NOTE=""

usage() {
    sed -n '3,20p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

for arg in "$@"; do
    case "$arg" in
        --clean) OPT_CLEAN=1 ;;
        --no-install) OPT_INSTALL=0 ;;
        --skip-install) OPT_SKIP_INSTALL=1 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown option: $arg" >&2; usage >&2; exit 2 ;;
    esac
done

step() { printf '\n==> %s\n' "$*"; }
info() { printf '    %s\n' "$*"; }
warn() { printf '!!! WARNING: %s\n' "$*"; }
die()  { printf '\n!!! ERROR: %s\n' "$*"; exit 1; }

cleanup_stage() { rm -rf "$STAGE_DIR"; }

# ---------------------------------------------------------------------------
check_platform() {
    step "Checking platform"
    [[ "$(uname -s)" == "Darwin" ]] || die "This script only runs on macOS (found $(uname -s))."
    info "macOS $(sw_vers -productVersion) ($(sw_vers -buildVersion))"
    MIN_MACOS="$(sw_vers -productVersion | cut -d. -f1).0"

    local arch translated
    arch="$(uname -m)"
    translated="$(sysctl -n sysctl.proc_translated 2>/dev/null || echo 0)"
    if [[ "$translated" == "1" ]]; then
        die "This shell runs under Rosetta (x86_64 emulation). Open Terminal natively
       (Finder > Applications > Utilities > Terminal > Get Info > untick
       'Open using Rosetta') and run the script again."
    fi
    [[ "$arch" == "arm64" ]] || die "Expected an Apple Silicon Mac (arm64), found $arch."
    info "Architecture: arm64 (native)"

    if ! xcode-select -p >/dev/null 2>&1; then
        die "Xcode Command Line Tools are not installed. Run:
           xcode-select --install
       finish the installer that pops up, then run this script again."
    fi
    command -v clang++ >/dev/null || die "clang++ not found although Command Line Tools seem installed. Try: xcode-select --install"
    info "Compiler: $(clang++ --version | head -n1)"
}

# ---------------------------------------------------------------------------
setup_brew() {
    step "Checking Homebrew"
    local brew_bin=""
    if command -v brew >/dev/null 2>&1; then
        brew_bin="$(command -v brew)"
    elif [[ -x /opt/homebrew/bin/brew ]]; then
        brew_bin=/opt/homebrew/bin/brew
    fi
    if [[ -z "$brew_bin" ]]; then
        die "Homebrew is not installed. This script does not install Homebrew itself.
       Install it by following https://brew.sh (one command, pasted into Terminal),
       then follow the 'Next steps' it prints to add brew to your PATH,
       open a new Terminal window, and run this script again."
    fi
    local brew_env
    brew_env="$("$brew_bin" shellenv)" || die "'$brew_bin shellenv' failed; Homebrew looks broken. Try: brew doctor"
    eval "$brew_env"
    BREW_PREFIX="$(brew --prefix)"
    info "brew: $brew_bin ($(brew --version | head -n1)), prefix $BREW_PREFIX"
    if [[ "$BREW_PREFIX" != "/opt/homebrew" ]]; then
        warn "Homebrew prefix is $BREW_PREFIX, not /opt/homebrew. An Intel (x86_64) Homebrew
         cannot be used to build an arm64 app; install the native one from https://brew.sh."
    fi

    step "Checking build dependencies: ${BREW_FORMULAE[*]}"
    local missing=() f
    for f in "${BREW_FORMULAE[@]}"; do
        if brew list --formula --versions "$f" >/dev/null 2>&1; then
            info "$f: $(brew list --formula --versions "$f")"
        else
            missing+=("$f")
        fi
    done
    if ((${#missing[@]})); then
        if ((OPT_INSTALL)); then
            info "Installing: ${missing[*]} (this can take a while the first time)"
            brew install "${missing[@]}"
        else
            die "Missing Homebrew packages: ${missing[*]}. Run: brew install ${missing[*]}"
        fi
    fi

    QT_PREFIX="$(brew --prefix qt)"
    FREETYPE_PREFIX="$(brew --prefix freetype)"
    [[ -f "$QT_PREFIX/lib/cmake/Qt6/Qt6Config.cmake" ]] || die "Qt 6 CMake files not found under $QT_PREFIX. Try: brew reinstall qt"
    MACDEPLOYQT="$QT_PREFIX/bin/macdeployqt"
    [[ -x "$MACDEPLOYQT" ]] || die "macdeployqt not found at $MACDEPLOYQT. Try: brew reinstall qt"
    LRELEASE="$QT_PREFIX/bin/lrelease"
    [[ -x "$LRELEASE" ]] || die "lrelease not found at $LRELEASE (needed for the Chinese UI text). Try: brew reinstall qt"
    info "Qt: $QT_PREFIX ($(brew list --formula --versions qt))"
}

# ---------------------------------------------------------------------------
build() {
    if ((OPT_CLEAN)); then
        step "Removing previous build (--clean)"
        rm -rf "$BUILD_DIR" "$FINAL_APP"
    fi

    # A cache from another machine/location would make CMake abort; start over.
    if [[ -f "$BUILD_DIR/CMakeCache.txt" ]] &&
       ! grep -qFx "CMAKE_HOME_DIRECTORY:INTERNAL=$REPO_ROOT" "$BUILD_DIR/CMakeCache.txt"; then
        info "Existing $BUILD_DIR was configured for another source dir; recreating it"
        rm -rf "$BUILD_DIR"
    fi

    step "Configuring (CMake, Release, arm64)"
    cmake -S "$REPO_ROOT" -B "$BUILD_DIR" \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_OSX_ARCHITECTURES=arm64 \
        -DCMAKE_OSX_DEPLOYMENT_TARGET="$MIN_MACOS" \
        -DCMAKE_PREFIX_PATH="$QT_PREFIX;$FREETYPE_PREFIX" \
        -DQSGS_LRELEASE="$LRELEASE"

    step "Building"
    cmake --build "$BUILD_DIR" --parallel "$(sysctl -n hw.ncpu)"

    BUILT_APP="$BUILD_DIR/$APP_NAME.app"
    [[ -x "$BUILT_APP/Contents/MacOS/$APP_NAME" ]] || die "Build finished but $BUILT_APP/Contents/MacOS/$APP_NAME is missing."
    [[ -f "$REPO_ROOT/sanguosha.qm" ]] || die "sanguosha.qm was not generated (lrelease step); the UI would not be in Chinese."
    info "Binary: $(file -b "$BUILT_APP/Contents/MacOS/$APP_NAME")"
}

# ---------------------------------------------------------------------------
package() {
    step "Assembling $APP_NAME.app"
    cleanup_stage
    mkdir -p "$STAGE_DIR"
    trap cleanup_stage EXIT
    # ditto copies bundles faithfully (no resource forks lost, no symlink surprises)
    ditto "$BUILT_APP" "$STAGE_APP"

    local res="$STAGE_APP/Contents/Resources" d f
    mkdir -p "$res"
    for d in "${DATA_DIRS[@]}"; do
        [[ -d "$REPO_ROOT/$d" ]] || die "Data directory $d/ is missing from the repository."
        ditto "$REPO_ROOT/$d" "$res/$d"
    done
    for d in "${OPTIONAL_DATA_DIRS[@]}"; do
        if [[ -d "$REPO_ROOT/$d" ]]; then ditto "$REPO_ROOT/$d" "$res/$d"; fi
    done
    for f in "${DATA_FILES[@]}"; do
        [[ -f "$REPO_ROOT/$f" ]] || die "Data file $f is missing."
        cp "$REPO_ROOT/$f" "$res/$f"
    done
    # Strip Finder metadata that would otherwise be sealed into the signature
    find "$STAGE_APP" -name .DS_Store -delete
    info "Data copied: $(du -sh "$res" | cut -f1)"

    step "Bundling Qt frameworks and plugins (macdeployqt)"
    "$MACDEPLOYQT" "$STAGE_APP" -verbose=1

    local exe="$STAGE_APP/Contents/MacOS/$APP_NAME"
    info "Linked libraries of the executable:"
    otool -L "$exe" | sed 's/^/      /'

    # Anything still pointing into Homebrew works on this Mac but means the app
    # is not self-contained; report it so the log shows it.
    local leaks
    leaks="$(find "$STAGE_APP/Contents/MacOS" "$STAGE_APP/Contents/Frameworks" "$STAGE_APP/Contents/PlugIns" \
                  -type f \( -name '*.dylib' -o -perm -u+x \) -print0 2>/dev/null |
             xargs -0 otool -L 2>/dev/null | grep -E "^[[:space:]]+$BREW_PREFIX/" | sort -u || true)"
    if [[ -n "$leaks" ]]; then
        warn "Some libraries still reference Homebrew paths (app works on this Mac only):"
        printf '%s\n' "$leaks" | sed 's/^/      /'
    else
        info "No references to $BREW_PREFIX remain (bundle is self-contained)"
    fi

    if ls "$STAGE_APP/Contents/PlugIns/multimedia/"*ffmpeg* >/dev/null 2>&1; then
        info "Multimedia backend: FFmpeg plugin bundled (needed for the .ogg game audio)"
    else
        warn "No FFmpeg multimedia plugin in the bundle; game audio (.ogg) will probably be silent.
         Found: $(ls "$STAGE_APP/Contents/PlugIns/multimedia" 2>/dev/null | tr '\n' ' ')"
    fi
    [[ -e "$STAGE_APP/Contents/PlugIns/platforms/libqcocoa.dylib" ]] ||
        die "Cocoa platform plugin missing after macdeployqt; the app could not start."

    step "Ad-hoc code signing"
    codesign --force --deep --sign - "$STAGE_APP"
    codesign --verify --deep --strict --verbose=2 "$STAGE_APP"

    step "Moving finished app to $FINAL_APP"
    rm -rf "$FINAL_APP"
    mv "$STAGE_APP" "$FINAL_APP"
    cleanup_stage
    trap - EXIT
}

# ---------------------------------------------------------------------------
# Copy dist/QSanguosha.app into an Applications folder. Never fatal: the build
# itself has succeeded at this point, so problems are reported (and shown in
# the summary) but the script still exits 0. An existing installation is only
# removed after the new copy is complete.
install_app() {
    if ((OPT_SKIP_INSTALL)); then
        INSTALL_NOTE="skipped (--skip-install)"
        return 0
    fi
    step "Installing to Applications"

    if pgrep -x "$APP_NAME" >/dev/null 2>&1; then
        warn "$APP_NAME is running, so the installed copy was NOT replaced.
         Quit the game (Cmd+Q) and run this script again, or copy it by hand:
           ditto \"$FINAL_APP\" \"$SYSTEM_APPS_DIR/$APP_NAME.app\""
        INSTALL_NOTE="SKIPPED: $APP_NAME was running (quit it and re-run, or copy by hand)"
        return 0
    fi

    local dir="$SYSTEM_APPS_DIR"
    if [[ ! -d "$dir" || ! -w "$dir" ]]; then
        warn "$dir is not writable by $(id -un); installing to $USER_APPS_DIR instead (no sudo used)."
        dir="$USER_APPS_DIR"
        if ! mkdir -p "$dir" 2>/dev/null || [[ ! -w "$dir" ]]; then
            warn "$dir is not writable either; app not installed. It is still at $FINAL_APP"
            INSTALL_NOTE="FAILED: neither $SYSTEM_APPS_DIR nor $USER_APPS_DIR is writable"
            return 0
        fi
    fi

    local target="$dir/$APP_NAME.app"
    local tmp="$dir/.$APP_NAME.app.installing"
    local old="$dir/.$APP_NAME.app.old"
    # Leftovers from an interrupted earlier run
    rm -rf "$tmp" "$old" 2>/dev/null || true

    info "Copying to $tmp"
    if ! ditto "$FINAL_APP" "$tmp"; then
        rm -rf "$tmp" 2>/dev/null || true
        warn "Copying to $dir failed (disk full?). Existing installation left untouched."
        INSTALL_NOTE="FAILED: copy to $dir failed; existing installation untouched"
        return 0
    fi
    if [[ -e "$target" ]] && ! mv "$target" "$old"; then
        rm -rf "$tmp" 2>/dev/null || true
        warn "Could not move the old $target out of the way; it was left untouched.
         If macOS says 'Operation not permitted', allow Terminal under
         System Settings > Privacy & Security > App Management, or delete the
         old app in Finder and run this script again."
        INSTALL_NOTE="FAILED: could not replace $target; existing installation untouched"
        return 0
    fi
    if ! mv "$tmp" "$target"; then
        [[ -e "$old" ]] && mv "$old" "$target" 2>/dev/null || true
        rm -rf "$tmp" 2>/dev/null || true
        warn "Could not put the new app in place; the previous installation was restored."
        INSTALL_NOTE="FAILED: could not move new app into $dir; previous installation restored"
        return 0
    fi
    rm -rf "$old" 2>/dev/null || warn "Could not delete $old; you can remove it in Finder."
    INSTALLED_APP="$target"
    info "Installed: $target"
    if [[ "$dir" != "$SYSTEM_APPS_DIR" ]]; then
        INSTALL_NOTE="installed to $target (fallback: $SYSTEM_APPS_DIR not writable)"
    else
        INSTALL_NOTE="installed to $target"
    fi
}

# ---------------------------------------------------------------------------
main() {
    echo "QSanguosha macOS build -- $(date '+%Y-%m-%d %H:%M:%S')"
    echo "Repository: $REPO_ROOT ($(git -C "$REPO_ROOT" rev-parse --short HEAD 2>/dev/null || echo 'not a git checkout'))"
    check_platform
    setup_brew
    build
    package
    install_app
    step "Done"
    info "Built app:     $FINAL_APP ($(du -sh "$FINAL_APP" | cut -f1))"
    info "Installed app: $INSTALL_NOTE"
    if [[ -n "$INSTALLED_APP" ]]; then
        info "Open:          open \"$INSTALLED_APP\"   (or from Launchpad / Applications)"
    else
        info "Open:          open \"$FINAL_APP\""
    fi
}

# Run main in a subshell with all output going to the terminal and the log
# file; its exit status ends up in PIPESTATUS[0]. errexit is re-enabled inside
# the subshell explicitly (it is off out here so we can report the failure).
: >"$LOG_FILE"
set +e
(
    set -Eeuo pipefail
    trap 'echo "!!! Command failed (exit $?) at line $LINENO: $BASH_COMMAND"' ERR
    main
) 2>&1 | tee -a "$LOG_FILE"
status=${PIPESTATUS[0]}
set -e
if ((status != 0)); then
    {
        echo
        echo "================ BUILD FAILED (exit $status) -- last 50 log lines ================"
        tail -n 50 "$LOG_FILE"
        echo "==================================================================================="
        echo "Full log: $LOG_FILE  -- please send this file back."
    } >&2
    exit "$status"
fi
echo "Log: $LOG_FILE"
