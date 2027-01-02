#!/usr/bin/env bash
# Sign Puddle.app with a Developer ID and have Apple notarize it, so that it opens on any Mac without a warning.
#
#   scripts/sign-macos.sh path/to/Puddle.app
#
# Needs: MACOS_DEVELOPER_ID_P12_BASE64 and MACOS_DEVELOPER_ID_PASSWORD (the certificate), and APPSTORE_API_KEY_P8,
# APPSTORE_API_KEY_ID and APPSTORE_API_ISSUER_ID (an App Store Connect API key, which notarizing signs in with).
set -euo pipefail
app=$1
: "${MACOS_DEVELOPER_ID_P12_BASE64:?}" "${MACOS_DEVELOPER_ID_PASSWORD:?}" "${APPSTORE_API_KEY_P8:?}" "${APPSTORE_API_KEY_ID:?}" "${APPSTORE_API_ISSUER_ID:?}"
tmp=$(mktemp -d)
keychain=$tmp/signing.keychain-db
trap 'security delete-keychain "$keychain" 2>/dev/null || true; rm -rf "$tmp"' EXIT

pass=$(openssl rand -hex 24)
security create-keychain -p "$pass" "$keychain"
security set-keychain-settings -lut 3600 "$keychain"
security unlock-keychain -p "$pass" "$keychain"
base64 --decode <<<"$MACOS_DEVELOPER_ID_P12_BASE64" > "$tmp/cert.p12"
security import "$tmp/cert.p12" -k "$keychain" -P "$MACOS_DEVELOPER_ID_PASSWORD" -T /usr/bin/codesign
security set-key-partition-list -S apple-tool:,apple: -s -k "$pass" "$keychain" >/dev/null
# shellcheck disable=SC2046
security list-keychains -d user -s "$keychain" $(security list-keychains -d user | tr -d '"')
identity=$(security find-identity -v -p codesigning "$keychain" | awk -F'"' '/Developer ID Application/ { print $2; exit }')
[ -n "$identity" ] || { echo "no Developer ID Application certificate in MACOS_DEVELOPER_ID_P12_BASE64" >&2; exit 1; }

cat > "$tmp/entitlements.plist" <<END
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
  <key>com.apple.security.device.audio-input</key><true/>
  <key>com.apple.security.device.camera</key><true/>
  <key>com.apple.security.cs.allow-jit</key><true/>
</dict></plist>
END

sign() { codesign --force --timestamp --options runtime --keychain "$keychain" --sign "$identity" "$@"; }
# from the inside out: every library and helper, then the frameworks, then the app with what it may use
find "$app/Contents" -type f ! -path "$app/Contents/MacOS/Puddle" -print0 | while IFS= read -r -d '' f; do
    case "$(file -b "$f")" in *Mach-O*) sign "$f" ;; esac
done
find "$app/Contents" -type d -name '*.framework' -print0 | while IFS= read -r -d '' f; do sign "$f"; done
sign --entitlements "$tmp/entitlements.plist" "$app"
codesign --verify --deep --strict "$app"

printf '%s\n' "$APPSTORE_API_KEY_P8" > "$tmp/key.p8"
ditto -c -k --keepParent "$app" "$tmp/notarize.zip"
xcrun notarytool submit "$tmp/notarize.zip" --key "$tmp/key.p8" --key-id "$APPSTORE_API_KEY_ID" \
    --issuer "$APPSTORE_API_ISSUER_ID" --wait --timeout 30m | tee "$tmp/notary.log"
if ! grep -q 'status: Accepted' "$tmp/notary.log"; then
    id=$(awk '/  id:/ { print $2; exit }' "$tmp/notary.log")
    xcrun notarytool log "$id" --key "$tmp/key.p8" --key-id "$APPSTORE_API_KEY_ID" --issuer "$APPSTORE_API_ISSUER_ID" >&2
    exit 1
fi
xcrun stapler staple "$app"
