#!/usr/bin/env bash
# Upload a signed .ipa with fastlane.
#
#   scripts/publish-ios.sh testflight|appstore path/to/Puddle.ipa
#
# Needs APPSTORE_API_KEY_P8, APPSTORE_API_KEY_ID and APPSTORE_API_ISSUER_ID. TESTFLIGHT_GROUPS (comma-separated) also
# hands a TestFlight build to those external testers. "appstore" with STORE_SUBMIT=true sends the version for review and
# releases it to everyone once Apple approves; otherwise it is only uploaded, to be submitted by hand (the first version
# has to be, since its screenshots and description are filled in on App Store Connect).
set -euo pipefail
track=$1
ipa=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
cd "$(dirname "$0")/.."
: "${APPSTORE_API_KEY_P8:?}" "${APPSTORE_API_KEY_ID:?}" "${APPSTORE_API_ISSUER_ID:?}" "${PUDDLE_VERSION:?}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
jq -n --arg id "$APPSTORE_API_KEY_ID" --arg issuer "$APPSTORE_API_ISSUER_ID" --arg key "$APPSTORE_API_KEY_P8" \
    '{key_id: $id, issuer_id: $issuer, key: $key, in_house: false}' > "$tmp/key.json"
export FASTLANE_SKIP_UPDATE_CHECK=1 FASTLANE_HIDE_CHANGELOG=1

testflight() {
    if [ -n "${TESTFLIGHT_GROUPS:-}" ] && [ "$track" = testflight ]; then
        fastlane pilot upload --api_key_path "$tmp/key.json" --ipa "$ipa" --distribute_external true \
            --groups "$TESTFLIGHT_GROUPS" --changelog "$(cat store/release_notes.txt)"
    else
        fastlane pilot upload --api_key_path "$tmp/key.json" --ipa "$ipa" --skip_waiting_for_build_processing true
    fi
}

case "$track" in
    testflight) testflight ;;
    appstore)
        if [ "${STORE_SUBMIT:-}" != true ]; then testflight; exit; fi
        mkdir -p "$tmp/metadata/en-US"
        cp store/release_notes.txt "$tmp/metadata/en-US/release_notes.txt"
        fastlane deliver --api_key_path "$tmp/key.json" --ipa "$ipa" --app_version "$PUDDLE_VERSION" \
            --metadata_path "$tmp/metadata" --skip_screenshots true --submit_for_review true --automatic_release true \
            --run_precheck_before_submit false --force true ;;
    *) echo "unknown track: $track" >&2; exit 2 ;;
esac
