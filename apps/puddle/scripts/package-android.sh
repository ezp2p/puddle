#!/usr/bin/env bash
# Build the Android APK (arm64): the whole Puddle and its app. Calls are not built for Android yet.
#
#   scripts/package-android.sh [out-dir]
#
# Needs: the Android SDK and NDK (ANDROID_SDK_ROOT, ANDROID_NDK_ROOT), Qt for Android arm64 (QT_ANDROID, e.g.
# ~/Qt/6.10.3/android_arm64_v8a) with a desktop Qt of the same version beside it (QT_HOST), and Java 17 or newer. OpenSSL
# and libyaml are fetched and built the first time, into build-android/deps.
#
# With ANDROID_KEYSTORE (a keystore, alias "upload") and ANDROID_KEYSTORE_PASSWORD set, the APK is signed with that key and
# one build replaces the last in place. Without them it is signed with this machine's debug key (and named -debug): it
# installs, but one built elsewhere can't replace it without uninstalling first, which deletes its data.
#
# With PUDDLE_AAB=1 it builds the release bundle Google Play takes instead (.aab), signed when ANDROID_KEYSTORE (the upload
# key's keystore, alias "upload") and ANDROID_KEYSTORE_PASSWORD are set, and unsigned otherwise, which only shows that it
# builds. PUDDLE_VERSION and PUDDLE_BUILD_NUMBER say what either is called.
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mkdir -p "${1:-out}" && cd "${1:-out}" && pwd)
: "${ANDROID_SDK_ROOT:?}" "${ANDROID_NDK_ROOT:?}" "${QT_ANDROID:?}" "${QT_HOST:?}"
api=28
work=$PWD/build-android
deps=$work/deps
mkdir -p "$deps/src"
PATH_WAS=$PATH
export PATH=$ANDROID_NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin:$PATH

fetch() { # url sha256 file
    [ -f "$3" ] || curl -fsSL -o "$3" "$1"
    echo "$2  $3" | sha256sum -c - >/dev/null
}

# Shared, under the names Qt looks for on Android (libssl_3.so): the app's own HTTPS needs them in the APK, and Puddle
# links the same two, so there is one OpenSSL in the process.
if [ ! -f "$deps/lib/libssl_3.so" ]; then
    ( cd "$deps/src"
      fetch https://github.com/openssl/openssl/releases/download/openssl-3.0.15/openssl-3.0.15.tar.gz 23c666d0edf20f14249b3d8f0368acaee9ab585b09e1de82107c66e1f3ec9533 openssl.tar.gz
      rm -rf openssl-3.0.15 && tar xzf openssl.tar.gz && cd openssl-3.0.15
      ./Configure android-arm64 -D__ANDROID_API__=$api -Wl,-z,max-page-size=16384 shared no-tests --prefix="$deps" --openssldir="$deps/ssl"
      sed -i 's/libcrypto\.so/libcrypto_3.so/g; s/libssl\.so/libssl_3.so/g; s/-lcrypto\b/-lcrypto_3/g; s/-lssl\b/-lssl_3/g' Makefile
      make -j"$(nproc)" build_libs
      mkdir -p "$deps/lib" "$deps/include"
      cp libssl_3.so libcrypto_3.so "$deps/lib/"
      cp -r include/openssl "$deps/include/" )
fi
if [ ! -f "$deps/lib/libyaml.a" ]; then
    ( cd "$deps/src"
      fetch https://pyyaml.org/download/libyaml/yaml-0.2.5.tar.gz c642ae9b75fee120b2d96c712538bd2cf283228d2337df2cf2988e3c02678ef4 yaml.tar.gz
      tar xzf yaml.tar.gz && cd yaml-0.2.5
      CC=aarch64-linux-android$api-clang AR=llvm-ar RANLIB=llvm-ranlib CFLAGS=-fPIC \
          ./configure --host=aarch64-linux-android --disable-shared --prefix="$deps"
      make -j"$(nproc)"
      make install )
fi
export PATH=$PATH_WAS

# this computer's own libraries must not be found
export PKG_CONFIG_LIBDIR=$deps/lib/pkgconfig
version_arg=()
if [[ ${PUDDLE_VERSION:-} =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then version_arg=(-DPUDDLE_APP_VERSION="$PUDDLE_VERSION"); fi
build=$work/app
kind=()
if [ -n "${PUDDLE_AAB:-}" ]; then
    build=$work/bundle
    kind=(-DQT_ANDROID_DEPLOYMENT_TYPE=Release)
fi
"$QT_ANDROID/bin/qt-cmake" -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DQT_HOST_PATH="$QT_HOST" \
    -DANDROID_SDK_ROOT="$ANDROID_SDK_ROOT" -DANDROID_NDK_ROOT="$ANDROID_NDK_ROOT" -DANDROID_PLATFORM=android-$api \
    -DOPENSSL_ROOT_DIR="$deps" -DOPENSSL_INCLUDE_DIR="$deps/include" -DOPENSSL_CRYPTO_LIBRARY="$deps/lib/libcrypto_3.so" -DOPENSSL_SSL_LIBRARY="$deps/lib/libssl_3.so" \
    -DYAML_INCLUDE_DIR="$deps/include" -DYAML_LIBRARY="$deps/lib/libyaml.a" \
    -DPUDDLE_BUILD_TESTS=OFF -DPUDDLE_CALLS=OFF \
    -DPUDDLE_BUILD_NUMBER="${PUDDLE_BUILD_NUMBER:-1}" ${version_arg[@]+"${version_arg[@]}"} ${kind[@]+"${kind[@]}"}

if [ -n "${PUDDLE_AAB:-}" ]; then
    cmake --build "$build" --target aab --parallel "$(nproc)"
    aab=$(find "$build/android-build" -path '*bundle/release*' -name '*.aab' | head -1)
    [ -n "$aab" ] || { echo "no release bundle was built" >&2; exit 1; }
    result=$out/Puddle-${PUDDLE_VERSION:-dev}-android-arm64.aab
    cp "$aab" "$result"
    if [ -n "${ANDROID_KEYSTORE:-}" ]; then
        jarsigner -keystore "$ANDROID_KEYSTORE" -storepass:env ANDROID_KEYSTORE_PASSWORD -sigalg SHA256withRSA -digestalg SHA-256 "$result" upload
    fi
else
    cmake --build "$build" --parallel "$(nproc)"
    apk=$(find "$build/android-build" -name '*.apk' | head -1)
    # "-debug" in the name: signed with a key nothing else has, so it is never published
    result=$out/Puddle-${PUDDLE_VERSION:-dev}-android-arm64-debug.apk
    cp "$apk" "$result"
    if [ -n "${ANDROID_KEYSTORE:-}" ]; then
        signer=$(find "$ANDROID_SDK_ROOT/build-tools" -name apksigner | sort -V | tail -1)
        "$signer" sign --ks "$ANDROID_KEYSTORE" --ks-key-alias upload --ks-pass env:ANDROID_KEYSTORE_PASSWORD \
            --out "${result%-debug.apk}.apk" "$result"
        rm -f "$result" "${result%-debug.apk}.apk.idsig"
        result=${result%-debug.apk}.apk
    fi
fi
echo "$result"
