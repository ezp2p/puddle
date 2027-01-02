#!/usr/bin/env bash
# Upload a signed .aab to Google Play with fastlane.
#
#   scripts/publish-android.sh internal|production path/to/Puddle.aab
#
# Needs GOOGLE_PLAY_SERVICE_ACCOUNT_JSON. With STORE_SUBMIT=true the release is rolled out; otherwise it is left as a
# draft to release by hand in the Play Console, which is all Google accepts until the app has been published once.
set -euo pipefail
track=$1
aab=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
cd "$(dirname "$0")/.."
: "${GOOGLE_PLAY_SERVICE_ACCOUNT_JSON:?}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
printf '%s' "$GOOGLE_PLAY_SERVICE_ACCOUNT_JSON" > "$tmp/account.json"
mkdir -p "$tmp/metadata/en-US/changelogs"
cp store/release_notes.txt "$tmp/metadata/en-US/changelogs/default.txt"
status=draft
if [ "${STORE_SUBMIT:-}" = true ]; then status=completed; fi
export FASTLANE_SKIP_UPDATE_CHECK=1 FASTLANE_HIDE_CHANGELOG=1
fastlane supply --json_key "$tmp/account.json" --package_name io.github.ezp2p.puddle --aab "$aab" --track "$track" \
    --release_status "$status" --metadata_path "$tmp/metadata" \
    --skip_upload_apk true --skip_upload_metadata true --skip_upload_images true --skip_upload_screenshots true
