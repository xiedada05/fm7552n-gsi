#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Build the FMRadio APK, libfmjni.so and the Magisk module from source.
#
# Inputs (environment variables):
#   ANDROID_SDK_ROOT / ANDROID_HOME   Android SDK root (required)
#   Rust toolchain (cargo + aarch64-linux-android target) for libfmjni.so
#   (rustup target add aarch64-linux-android); CARGO selects the cargo binary.
#   ANDROID_API                     Android platform / NDK API level (default 35)
#   ANDROID_NDK_HOME                  NDK root (default: $SDK/ndk/26.1.10909125)
#   BUILD_DIR                         scratch dir (default: <repo>/build)
#   DIST_DIR                          output dir (default: <repo>/dist)
#   FMRADIO_REPO / FMRADIO_REF        upstream LineageOS FMRadio source
#   FM_KEYSTORE                       path to a PKCS12/JKS keystore, or
#   FM_KEYSTORE_BASE64                base64-encoded keystore (CI secret)
#   FM_KEYSTORE_PASSWORD              keystore password (required with above)
#   FM_KEY_ALIAS                      key alias (default: fm)
#   FM_KEY_PASSWORD                   key password (default: keystore password)
#
# If no keystore is supplied, an ephemeral key is generated for this build.
# module/customize.sh.in is rendered with the matching certificate, so the
# resulting module is always self-consistent.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${BUILD_DIR:-$ROOT/build}"
DIST_DIR="${DIST_DIR:-$ROOT/dist}"
FMRADIO_REPO="${FMRADIO_REPO:-https://github.com/LineageOS/android_packages_apps_FMRadio.git}"
FMRADIO_REF="${FMRADIO_REF:-2aff74f96daa9461281534329d75234ba2418a69}"
FMRADIO_BRANCH="${FMRADIO_BRANCH:-lineage-22.2}"
ANDROID_API="${ANDROID_API:-35}"
BUILD_TOOLS_VERSION="${BUILD_TOOLS_VERSION:-35.0.0}"
NDK_VERSION="${NDK_VERSION:-26.1.10909125}"

log() { printf '[build] %s\n' "$*"; }
die() { printf '[build] ERROR: %s\n' "$*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "missing required tool: $1"; }

for t in git javac keytool jar zip base64 od openssl sed find sort tr sha256sum; do
    need "$t"
done

SDK_ROOT="${ANDROID_SDK_ROOT:-${ANDROID_HOME:-}}"
[ -n "$SDK_ROOT" ] || die "ANDROID_SDK_ROOT / ANDROID_HOME is not set"
ANDROID_JAR="$SDK_ROOT/platforms/android-$ANDROID_API/android.jar"
BUILD_TOOLS="$SDK_ROOT/build-tools/$BUILD_TOOLS_VERSION"
NDK_HOME="${ANDROID_NDK_HOME:-$SDK_ROOT/ndk/$NDK_VERSION}"

[ -f "$ANDROID_JAR" ] || die "missing $ANDROID_JAR"
# build-tools executables are extension-less on Linux and .exe/.bat on Windows
bt_tool() {
    for cand in "$BUILD_TOOLS/$1" "$BUILD_TOOLS/$1.exe" "$BUILD_TOOLS/$1.bat"; do
        if [ -e "$cand" ]; then printf '%s\n' "$cand"; return 0; fi
    done
    return 1
}
AAPT2="$(bt_tool aapt2 || true)"
D8="$(bt_tool d8 || true)"
ZIPALIGN="$(bt_tool zipalign || true)"
APKSIGNER="$(bt_tool apksigner || true)"
[ -n "$AAPT2" ] || die "missing aapt2 in $BUILD_TOOLS"
[ -n "$D8" ] || die "missing d8 in $BUILD_TOOLS"
[ -n "$ZIPALIGN" ] || die "missing zipalign in $BUILD_TOOLS"
[ -n "$APKSIGNER" ] || die "missing apksigner in $BUILD_TOOLS"
# MSYS/Git Bash paths are not understood by JVM tools that read response files
native_path() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s\n' "$1"; fi
}
join_paths() {
    if command -v cygpath >/dev/null 2>&1; then
        local out="" p
        for p in "$@"; do
            out="${out:+$out;}$(cygpath -w "$p")"
        done
        printf '%s\n' "$out"
    else
        local IFS=:
        printf '%s\n' "$*"
    fi
}
[ -d "$NDK_HOME" ] || die "missing NDK at $NDK_HOME (set ANDROID_NDK_HOME)"

CLANGXX="$(find "$NDK_HOME/toolchains/llvm/prebuilt" -maxdepth 3 \
    \( -name 'aarch64-linux-android26-clang++' -o -name 'aarch64-linux-android26-clang++.cmd' \) \
    -print -quit 2>/dev/null || true)"
[ -n "${CLANGXX:-}" ] && [ -f "$CLANGXX" ] || die "aarch64-linux-android26-clang++ not found in $NDK_HOME"

mkdir -p "$BUILD_DIR" "$DIST_DIR"
rm -rf "$BUILD_DIR"/{gen,classes,stubclasses,dexout,upstream,signing,module,jack-module,cargo}
mkdir -p "$BUILD_DIR"/{gen,classes,stubclasses,dexout,upstream,signing}

# ---------------------------------------------------------------------------
# Signing key
# ---------------------------------------------------------------------------
KEYSTORE="${FM_KEYSTORE:-}"
KEY_ALIAS="${FM_KEY_ALIAS:-fm}"
if [ -n "${FM_KEYSTORE_BASE64:-}" ]; then
    log "Using keystore from FM_KEYSTORE_BASE64"
    printf '%s' "$FM_KEYSTORE_BASE64" | base64 -d > "$BUILD_DIR/signing/fm.keystore"
    KEYSTORE="$BUILD_DIR/signing/fm.keystore"
    STORE_PASS="${FM_KEYSTORE_PASSWORD:?FM_KEYSTORE_PASSWORD is required with FM_KEYSTORE_BASE64}"
    KEY_PASS="${FM_KEY_PASSWORD:-$STORE_PASS}"
elif [ -n "$KEYSTORE" ]; then
    [ -f "$KEYSTORE" ] || die "keystore not found: $KEYSTORE"
    STORE_PASS="${FM_KEYSTORE_PASSWORD:?FM_KEYSTORE_PASSWORD is required with FM_KEYSTORE}"
    KEY_PASS="${FM_KEY_PASSWORD:-$STORE_PASS}"
else
    log "No signing key configured; generating an ephemeral key for this build"
    STORE_PASS="$(openssl rand -hex 16)"
    KEY_PASS="$STORE_PASS"
    KEY_ALIAS="fm"
    KEYSTORE="$BUILD_DIR/signing/fm.keystore"
    keytool -genkeypair -keystore "$KEYSTORE" -alias "$KEY_ALIAS" \
        -storepass "$STORE_PASS" -keypass "$KEY_PASS" \
        -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=FM7552N, OU=GSI, O=GSI, L=Local, ST=Local, C=CN" >/dev/null 2>&1
fi

SIGNER_HEX="$(keytool -exportcert -keystore "$KEYSTORE" -storepass "$STORE_PASS" \
    -alias "$KEY_ALIAS" 2>/dev/null | od -An -tx1 -v | tr -d ' \n')"
[ -n "$SIGNER_HEX" ] || die "failed to export signing certificate from $KEYSTORE (alias $KEY_ALIAS)"

# ---------------------------------------------------------------------------
# Fetched third-party source: LineageOS FMRadio at a pinned commit
# ---------------------------------------------------------------------------
log "Fetching LineageOS FMRadio @ $FMRADIO_REF"
git -C "$BUILD_DIR/upstream" init -q
git -C "$BUILD_DIR/upstream" remote add origin "$FMRADIO_REPO"
if ! git -C "$BUILD_DIR/upstream" fetch -q --depth 1 origin "$FMRADIO_REF" 2>/dev/null; then
    log "Direct commit fetch failed; fetching branch $FMRADIO_BRANCH history"
    git -C "$BUILD_DIR/upstream" fetch -q origin "+refs/heads/$FMRADIO_BRANCH:refs/remotes/origin/$FMRADIO_BRANCH"
fi
git -C "$BUILD_DIR/upstream" checkout -q --detach "$FMRADIO_REF"
git -C "$BUILD_DIR/upstream" apply --check "$ROOT/patches/0001-FMRadio-gsi-fixes.patch" \
    || die "failed to apply patches/0001-FMRadio-gsi-fixes.patch"
git -C "$BUILD_DIR/upstream" apply --whitespace=nowarn "$ROOT/patches/0001-FMRadio-gsi-fixes.patch"

# ---------------------------------------------------------------------------
# APK: resources
# ---------------------------------------------------------------------------
log "Compiling resources"
(
    cd "$BUILD_DIR/upstream"
    "$AAPT2" compile --dir res -o "$BUILD_DIR/compiled_res.zip"
    "$AAPT2" link \
        -o "$BUILD_DIR/resources.apk" \
        -I "$ANDROID_JAR" \
        --manifest AndroidManifest.xml \
        -R "$BUILD_DIR/compiled_res.zip" \
        --java "$BUILD_DIR/gen" \
        --min-sdk-version 26 \
        --target-sdk-version 30 \
        --auto-add-overlay
)

# ---------------------------------------------------------------------------
# APK: compile-time framework stubs + Java sources
# ---------------------------------------------------------------------------
log "Compiling framework stubs"
find "$ROOT/stubs/src" -name '*.java' | LC_ALL=C sort \
    | while IFS= read -r f; do native_path "$f"; done > "$BUILD_DIR/stub-sources.txt"
javac -encoding UTF-8 -nowarn -source 8 -target 8 \
    -bootclasspath "$(join_paths "$ANDROID_JAR")" \
    -d "$BUILD_DIR/stubclasses" @"$BUILD_DIR/stub-sources.txt"
(cd "$BUILD_DIR/stubclasses" && jar cf "$BUILD_DIR/stubs.jar" .)

log "Compiling FMRadio sources"
{
    find "$BUILD_DIR/upstream/src" -name '*.java'
    echo "$BUILD_DIR/gen/com/android/fmradio/R.java"
} | LC_ALL=C sort | while IFS= read -r f; do native_path "$f"; done > "$BUILD_DIR/sources.txt"
javac -encoding UTF-8 -nowarn -source 8 -target 8 \
    -bootclasspath "$(join_paths "$BUILD_DIR/stubs.jar" "$ANDROID_JAR")" \
    -d "$BUILD_DIR/classes" @"$BUILD_DIR/sources.txt"

log "Dexing"
find "$BUILD_DIR/classes" -name '*.class' | LC_ALL=C sort \
    | while IFS= read -r f; do native_path "$f"; done > "$BUILD_DIR/d8-sources.txt"
# Pass the (possibly very long) class list through a d8 @argfile to stay
# below the platform command-line length limit (32 KiB on Windows).
{
    echo "--release"
    echo "--lib"
    printf '%s\n' "$(native_path "$ANDROID_JAR")"
    echo "--min-api"
    echo "26"
    echo "--output"
    printf '%s\n' "$(native_path "$BUILD_DIR/dexout")"
    cat "$BUILD_DIR/d8-sources.txt"
} > "$BUILD_DIR/d8-args.txt"
"$D8" @"$(native_path "$BUILD_DIR/d8-args.txt")"

# ---------------------------------------------------------------------------
# APK: package, align, sign
# ---------------------------------------------------------------------------
log "Packaging and signing FMRadio.apk"
cp "$BUILD_DIR/resources.apk" "$BUILD_DIR/unaligned.apk"
(cd "$BUILD_DIR/dexout" && zip -q -j "$BUILD_DIR/unaligned.apk" classes.dex)
"$ZIPALIGN" -f 4 "$BUILD_DIR/unaligned.apk" "$BUILD_DIR/aligned.apk"

export FM_APKSIGNER_KS_PASS="$STORE_PASS"
export FM_APKSIGNER_KEY_PASS="$KEY_PASS"
"$APKSIGNER" sign \
    --ks "$KEYSTORE" \
    --ks-key-alias "$KEY_ALIAS" \
    --ks-pass env:FM_APKSIGNER_KS_PASS \
    --key-pass env:FM_APKSIGNER_KEY_PASS \
    --v1-signing-enabled true \
    --v2-signing-enabled true \
    --out "$BUILD_DIR/FMRadio.apk" \
    "$BUILD_DIR/aligned.apk"
unset FM_APKSIGNER_KS_PASS FM_APKSIGNER_KEY_PASS

# ---------------------------------------------------------------------------
# JNI library
# ---------------------------------------------------------------------------
STAGE="$BUILD_DIR/module"
mkdir -p "$STAGE/system/priv-app/FMRadio/lib/arm64" \
         "$STAGE/system/etc/permissions" \
         "$STAGE/system/etc/selinux"

log "Building libfmjni.so (Rust)"
CARGO="${CARGO:-cargo}"
command -v "$CARGO" >/dev/null 2>&1 \
    || die "missing cargo; install rustup and run: rustup target add aarch64-linux-android"
# On Windows NDK ships an extension-less POSIX wrapper next to the .cmd one;
# Rust must exec the real Windows launcher.
[ -f "$CLANGXX.cmd" ] && CLANGXX="$CLANGXX.cmd"
case "$CLANGXX" in
    *++.cmd) CLANG_CC="${CLANGXX%++.cmd}.cmd" ;;
    *++)     CLANG_CC="${CLANGXX%++}" ;;
    *)       CLANG_CC="$CLANGXX" ;;
esac
[ -f "$CLANG_CC" ] || die "aarch64-linux-android26-clang not found next to $CLANGXX"

# Cargo uses the NDK clang as linker; the crate itself is in rust/.
CARGO_TARGET_DIR="$BUILD_DIR/cargo" \
CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER="$CLANG_CC" \
RUSTFLAGS="-C link-arg=-Wl,-soname,libfmjni.so -C link-arg=-Wl,-z,now" \
    "$CARGO" build --release --locked --target aarch64-linux-android \
    --manifest-path "$ROOT/rust/Cargo.toml"

cp "$BUILD_DIR/cargo/aarch64-linux-android/release/libfmjni.so" \
   "$STAGE/system/priv-app/FMRadio/lib/arm64/libfmjni.so"

# ---------------------------------------------------------------------------
# Stage the Magisk module
# ---------------------------------------------------------------------------
log "Staging Magisk module"
cp "$BUILD_DIR/FMRadio.apk" "$STAGE/system/priv-app/FMRadio/FMRadio.apk"
cp "$BUILD_DIR/upstream/privapp_whitelist_com.android.fmradio.xml" \
   "$STAGE/system/etc/permissions/privapp-permissions-com.android.fmradio.xml"
cp "$ROOT/module/module.prop" "$STAGE/module.prop"
cp "$ROOT/module/service.sh" "$STAGE/service.sh"
# Only substitute the assignment line: the template also uses the literal
# "@FM_SIGNER_HEX@" as an "unrendered" sentinel in its sanity check, which
# must stay as-is.
sed "s|^FM_SIGNER_HEX=\"@FM_SIGNER_HEX@\"\$|FM_SIGNER_HEX=\"$SIGNER_HEX\"|" \
    "$ROOT/module/customize.sh.in" > "$STAGE/customize.sh"
chmod 0755 "$STAGE/service.sh" "$STAGE/customize.sh"

# Companion module: enable the GSI devinputjack overlay so the 3.5mm
# headset switch input device is used for wired-headset detection.
log "Staging 3.5mm jack detection module"
JACK_STAGE="$BUILD_DIR/jack-module"
mkdir -p "$JACK_STAGE"
cp "$ROOT/jack-module/module.prop" "$JACK_STAGE/module.prop"
cp "$ROOT/jack-module/system.prop" "$JACK_STAGE/system.prop"

# ---------------------------------------------------------------------------
# Outputs
# ---------------------------------------------------------------------------
rm -f "$DIST_DIR/fm7552n-gsi.zip" "$DIST_DIR/fm7552n-3.5mm-jack.zip" \
      "$DIST_DIR/FMRadio.apk" "$DIST_DIR/libfmjni.so" "$DIST_DIR/SHA256SUMS"
(
    cd "$STAGE"
    zip -q -r -X "$DIST_DIR/fm7552n-gsi.zip" module.prop service.sh customize.sh system
)
(
    cd "$JACK_STAGE"
    zip -q -r -X "$DIST_DIR/fm7552n-3.5mm-jack.zip" module.prop system.prop
)
cp "$BUILD_DIR/FMRadio.apk" "$DIST_DIR/FMRadio.apk"
cp "$STAGE/system/priv-app/FMRadio/lib/arm64/libfmjni.so" "$DIST_DIR/libfmjni.so"
(
    cd "$DIST_DIR"
    sha256sum fm7552n-gsi.zip fm7552n-3.5mm-jack.zip FMRadio.apk libfmjni.so > SHA256SUMS
)

log "Done. Outputs in $DIST_DIR:"
ls -l "$DIST_DIR"
cat "$DIST_DIR/SHA256SUMS"
