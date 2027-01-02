#!/usr/bin/env bash
# Make the signing keys the pipelines need, on Linux or a Mac. Keep what it writes somewhere safe and never commit it.
#
#   scripts/store-keys.sh android                 an upload key for Google Play
#   scripts/store-keys.sh apple-request NAME      a key and a request to upload at developer.apple.com > Certificates
#   scripts/store-keys.sh apple-p12 NAME x.cer    the certificate Apple gave back, with that key, as a .p12
#
# NAME is any name for the pair, such as "ios" (an Apple Distribution certificate) or "macos" (Developer ID Application).
# Each command prints the values to put in GitHub's secrets.
set -euo pipefail
umask 077
secret() { printf '\n%s:\n' "$1"; base64 < "$2" | tr -d '\n'; echo; }
case "${1:-}" in
    android)
        pass=$(openssl rand -hex 24)
        STORE_PASS=$pass keytool -genkeypair -keystore puddle-upload.keystore -storetype PKCS12 -alias upload -keyalg RSA \
            -keysize 4096 -validity 10000 -storepass:env STORE_PASS -dname "CN=Puddle"
        secret ANDROID_UPLOAD_KEYSTORE_BASE64 puddle-upload.keystore
        printf '\nANDROID_UPLOAD_KEYSTORE_PASSWORD:\n%s\n' "$pass" ;;
    apple-request)
        openssl req -new -newkey rsa:2048 -nodes -keyout "${2:?name}.key" -out "$2.csr" -subj "/CN=Puddle"
        echo "Upload $2.csr at developer.apple.com, download the certificate, then: $0 apple-p12 $2 <file>.cer" ;;
    apple-p12)
        pass=$(openssl rand -hex 24)
        openssl x509 -inform DER -in "${3:?certificate}" -out "${2:?name}.pem"
        # macOS reads only the older PKCS12 encryption, which OpenSSL 3 calls "legacy"
        legacy=(); if openssl version | grep -q '^OpenSSL 3'; then legacy=(-legacy); fi
        P12_PASS=$pass openssl pkcs12 -export ${legacy[@]+"${legacy[@]}"} -inkey "$2.key" -in "$2.pem" -out "$2.p12" -passout env:P12_PASS
        secret "the certificate (..._P12_BASE64)" "$2.p12"
        printf '\nits password (..._PASSWORD):\n%s\n' "$pass" ;;
    *) sed -n '2,11p' "$0"; exit 2 ;;
esac
