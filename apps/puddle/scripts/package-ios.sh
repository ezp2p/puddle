#!/usr/bin/env bash
# Build the iPhone and iPad app (arm64): the whole Puddle and its app, on a Mac with Xcode. Calls are not built for iOS yet.
#
#   scripts/package-ios.sh [out-dir]
#
# Needs: Qt for iOS (QT_IOS, e.g. ~/Qt/6.10.3/ios) with a desktop Qt of the same version beside it (QT_HOST). OpenSSL and
# libyaml are fetched and built the first time, into build-ios/deps.
#
# Without a certificate the app is built unsigned, into an .ipa to be signed by whoever installs it. With IOS_DIST_CERT_P12_BASE64 and
# IOS_DIST_CERT_PASSWORD (an Apple Distribution certificate) and IOS_PROVISIONING_PROFILE_BASE64 (an App Store profile
# for org.ezp2p.puddle made with it) the result is a signed .ipa, ready to upload.
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mkdir -p "${1:-out}" && cd "${1:-out}" && pwd)
: "${QT_IOS:?}" "${QT_HOST:?}"
min=17.0
version=${PUDDLE_VERSION:-0.0.1}
work=$PWD/build-ios
deps=$work/deps
mkdir -p "$deps/src" "$deps/lib" "$deps/include"

fetch() { # url sha256 file
    [ -f "$3" ] || curl -fsSL -o "$3" "$1"
    echo "$2  $3" | shasum -a 256 -c - >/dev/null
}

if [ ! -f "$deps/lib/libssl.a" ]; then
    ( cd "$deps/src"
      fetch https://github.com/openssl/openssl/releases/download/openssl-3.0.15/openssl-3.0.15.tar.gz 23c666d0edf20f14249b3d8f0368acaee9ab585b09e1de82107c66e1f3ec9533 openssl.tar.gz
      rm -rf openssl-3.0.15 && tar xzf openssl.tar.gz && cd openssl-3.0.15
      ./Configure ios64-xcrun no-shared no-tests -miphoneos-version-min=$min --prefix="$deps" --libdir=lib
      make -j"$(sysctl -n hw.ncpu)" build_libs
      cp libssl.a libcrypto.a "$deps/lib/"
      cp -R include/openssl "$deps/include/" )
fi
if [ ! -f "$deps/lib/libyaml.a" ]; then
    ( cd "$deps/src"
      fetch https://pyyaml.org/download/libyaml/yaml-0.2.5.tar.gz c642ae9b75fee120b2d96c712538bd2cf283228d2337df2cf2988e3c02678ef4 yaml.tar.gz
      tar xzf yaml.tar.gz && cd yaml-0.2.5
      CC="$(xcrun -sdk iphoneos -f clang) -arch arm64 -isysroot $(xcrun -sdk iphoneos --show-sdk-path) -miphoneos-version-min=$min" \
          ./configure --host=aarch64-apple-darwin --disable-shared --prefix="$deps"
      make -j"$(sysctl -n hw.ncpu)"
      make install )
fi

sign=()
signed=
if [ -n "${IOS_DIST_CERT_P12_BASE64:-}" ]; then
    : "${IOS_DIST_CERT_PASSWORD:?}" "${IOS_PROVISIONING_PROFILE_BASE64:?}"
    signed=1
    tmp=$(mktemp -d)
    keychain=$tmp/signing.keychain-db
    trap 'security delete-keychain "$keychain" 2>/dev/null || true; rm -rf "$tmp"' EXIT
    pass=$(openssl rand -hex 24)
    security create-keychain -p "$pass" "$keychain"
    security set-keychain-settings -lut 7200 "$keychain"
    security unlock-keychain -p "$pass" "$keychain"
    base64 --decode <<<"$IOS_DIST_CERT_P12_BASE64" > "$tmp/cert.p12"
    security import "$tmp/cert.p12" -k "$keychain" -P "$IOS_DIST_CERT_PASSWORD" -T /usr/bin/codesign
    security set-key-partition-list -S apple-tool:,apple: -s -k "$pass" "$keychain" >/dev/null
    # shellcheck disable=SC2046
    security list-keychains -d user -s "$keychain" $(security list-keychains -d user | tr -d '"')

    # the profile says its own name and team; Xcode looks for it in this folder
    base64 --decode <<<"$IOS_PROVISIONING_PROFILE_BASE64" > "$tmp/profile.mobileprovision"
    security cms -D -i "$tmp/profile.mobileprovision" > "$tmp/profile.plist"
    profile=$(/usr/libexec/PlistBuddy -c 'Print :Name' "$tmp/profile.plist")
    uuid=$(/usr/libexec/PlistBuddy -c 'Print :UUID' "$tmp/profile.plist")
    team=$(/usr/libexec/PlistBuddy -c 'Print :TeamIdentifier:0' "$tmp/profile.plist")
    for dir in "$HOME/Library/MobileDevice/Provisioning Profiles" "$HOME/Library/Developer/Xcode/UserData/Provisioning Profiles"; do
        mkdir -p "$dir" && cp "$tmp/profile.mobileprovision" "$dir/$uuid.mobileprovision"
    done
    sign=(-DPUDDLE_IOS_PROFILE="$profile" -DPUDDLE_IOS_TEAM="$team")
fi

# this computer's own libraries must not be found
export PKG_CONFIG_LIBDIR=$deps/lib/pkgconfig
"$QT_IOS/bin/qt-cmake" -S . -B "$work/app" -G Xcode -DQT_HOST_PATH="$QT_HOST" -DCMAKE_OSX_DEPLOYMENT_TARGET=$min \
    -DCMAKE_XCODE_GENERATE_SCHEME=ON \
    -DOPENSSL_ROOT_DIR="$deps" -DOPENSSL_INCLUDE_DIR="$deps/include" -DOPENSSL_CRYPTO_LIBRARY="$deps/lib/libcrypto.a" -DOPENSSL_SSL_LIBRARY="$deps/lib/libssl.a" \
    -DYAML_INCLUDE_DIR="$deps/include" -DYAML_LIBRARY="$deps/lib/libyaml.a" \
    -DPUDDLE_APP_VERSION="$version" -DPUDDLE_BUILD_NUMBER="${PUDDLE_BUILD_NUMBER:-1}" \
    -DAPPLE_USES_NON_EXEMPT_ENCRYPTION="${APPLE_USES_NON_EXEMPT_ENCRYPTION:-}" \
    -DPUDDLE_BUILD_TESTS=OFF -DPUDDLE_CALLS=OFF ${sign[@]+"${sign[@]}"}

xc=(-project "$work/app/puddle.xcodeproj" -scheme puddle -configuration Release -destination 'generic/platform=iOS')
if [ -z "$signed" ]; then
    xcodebuild "${xc[@]}" -quiet build CODE_SIGNING_ALLOWED=NO
    # an .ipa for whoever installs it to sign with their own Apple account
    app=$(find "$work/app" -path '*Release-iphoneos*' -name '*.app' -type d | head -1)
    [ -n "$app" ] || { echo "no app was built" >&2; exit 1; }
    rm -rf "$work/unsigned" && mkdir -p "$work/unsigned/Payload"
    cp -R "$app" "$work/unsigned/Payload/"
    (cd "$work/unsigned" && zip -qry "$out/Puddle-$version-ios-unsigned.ipa" Payload)
    echo "$out/Puddle-$version-ios-unsigned.ipa"
    exit 0
fi
rm -rf "$work/Puddle.xcarchive" "$work/export"
xcodebuild "${xc[@]}" -quiet -archivePath "$work/Puddle.xcarchive" archive
cat > "$work/export.plist" <<END
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
  <key>method</key><string>app-store-connect</string>
  <key>teamID</key><string>$team</string>
  <key>signingStyle</key><string>manual</string>
  <key>provisioningProfiles</key><dict><key>org.ezp2p.puddle</key><string>$profile</string></dict>
</dict></plist>
END
xcodebuild -exportArchive -archivePath "$work/Puddle.xcarchive" -exportPath "$work/export" -exportOptionsPlist "$work/export.plist"
cp "$work"/export/*.ipa "$out/Puddle-$version-ios.ipa"
echo "$out/Puddle-$version-ios.ipa"
