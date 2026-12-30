#!/usr/bin/env bash
# Run once, on your own computer: makes the key the Linux repositories are signed with and stores it as the
# PACKAGE_SIGNING_KEY secret of the repository (needs gpg, and gh signed in with access to it).
#   scripts/packages/signing-key.sh [owner/repo]
# The secret key is also written to ezp2p-signing-key.asc: move it somewhere safe and offline. Whoever has it can sign
# packages your users will install, and if it is lost every user has to add a new key by hand.
set -euo pipefail
repo=${1:-ezp2p/puddle}
backup=ezp2p-signing-key.asc
if [ -e "$backup" ]; then echo "$backup is already here; not making another key" >&2; exit 1; fi
gh auth status >/dev/null 2>&1 || { echo "install gh and sign in first: gh auth login" >&2; exit 1; }
GNUPGHOME=$(mktemp -d)
export GNUPGHOME
trap 'gpgconf --kill all 2>/dev/null || true; rm -rf "${GNUPGHOME:?}"' EXIT
gpg --batch --quiet --passphrase '' --quick-gen-key 'ezp2p packages' rsa4096 sign never
(umask 077; gpg --batch --armor --export-secret-keys > "$backup")
gh secret set PACKAGE_SIGNING_KEY --repo "$repo" < "$backup"
echo "Stored as PACKAGE_SIGNING_KEY in $repo. Backup: $PWD/$backup"
