#!/usr/bin/env bash
# Builds the debug APK for ObjectForest IME (arm64-v8a only).
# Requirements: JDK 17, Android SDK with platform 34 + build-tools + NDK + CMake.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

: "${ANDROID_HOME:=${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}"
export ANDROID_HOME
export ANDROID_SDK_ROOT="$ANDROID_HOME"

# --- JDK 17 check -----------------------------------------------------------
if [[ -z "${JAVA_HOME:-}" ]]; then
  for cand in \
      "$HOME/.local/jdk/jdk-17"* \
      "/usr/lib/jvm/java-17-openjdk" \
      "/usr/lib/jvm/java-17-openjdk-amd64" \
      "/usr/lib/jvm/java-17" \
      "/usr/lib/jvm/temurin-17-jdk" \
      "$HOME/.jdks/temurin-17" \
      "$HOME/.jdks/corretto-17"; do
    if [[ -x "$cand/bin/javac" ]]; then JAVA_HOME="$cand"; break; fi
  done
fi
if [[ -z "${JAVA_HOME:-}" || ! -x "$JAVA_HOME/bin/javac" ]]; then
  echo "ERROR: JDK 17 not found. Set JAVA_HOME to a JDK 17 installation." >&2
  echo "  (AGP 8.5 requires JDK 17; e.g. 'sudo dnf install java-17-openjdk-devel')" >&2
  exit 1
fi
export JAVA_HOME
export PATH="$JAVA_HOME/bin:$PATH"

JAVA_MAJOR="$("$JAVA_HOME/bin/java" -version 2>&1 | sed -n 's/.*version "\([0-9]*\).*/\1/p' | head -1)"
if [[ "$JAVA_MAJOR" != "17" ]]; then
  echo "ERROR: JAVA_HOME ($JAVA_HOME) is JDK $JAVA_MAJOR, need JDK 17." >&2
  exit 1
fi
echo "[build] JAVA_HOME=$JAVA_HOME (JDK $JAVA_MAJOR)"

# --- Android SDK check ------------------------------------------------------
if [[ ! -d "$ANDROID_HOME" ]]; then
  echo "ERROR: Android SDK not found at ANDROID_HOME=$ANDROID_HOME" >&2
  echo "  Set ANDROID_HOME or install the SDK (cmdline-tools, platform-34, build-tools, ndk, cmake)." >&2
  exit 1
fi
export PATH="$ANDROID_HOME/cmdline-tools/latest/bin:$ANDROID_HOME/platform-tools:$PATH"

if ! find "$ANDROID_HOME/ndk" -maxdepth 1 -mindepth 1 -type d 2>/dev/null | grep -q .; then
  echo "WARN: no NDK found under $ANDROID_HOME/ndk. Install one via sdkmanager, e.g.:" >&2
  echo "  sdkmanager 'ndk;26.1.10909125' 'cmake;3.22.1'" >&2
fi
if [[ -d "$ANDROID_HOME/platforms/android-34" ]]; then :; else
  echo "WARN: platform android-34 not found under $ANDROID_HOME/platforms." >&2
fi

# --- Assets + CMake inputs --------------------------------------------------
"$SCRIPT_DIR/prepare_assets.sh"

# --- Gradle build -----------------------------------------------------------
cd "$SCRIPT_DIR"
if [[ -x "./gradlew" ]]; then
  GRADLE="./gradlew"
elif command -v gradle >/dev/null 2>&1; then
  GRADLE="gradle"
else
  echo "ERROR: no Gradle wrapper (./gradlew) or system gradle found." >&2
  exit 1
fi

echo "[build] running $GRADLE :app:assembleDebug ..."
"$GRADLE" --no-daemon :app:assembleDebug

APK="$SCRIPT_DIR/app/build/outputs/apk/debug/app-debug.apk"
if [[ -f "$APK" ]]; then
  echo "[build] APK ready: $APK ($(du -h "$APK" | cut -f1))"
else
  echo "ERROR: build finished but APK not found at $APK" >&2
  exit 1
fi
