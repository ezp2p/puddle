# Test vectors

Fixed inputs and the answer every implementation must give. Load them in your tests from a checkout of this repository
beside yours (`../protocol/vectors`).

| File | Spec | What an implementation must do |
|---|---|---|
| `devices.json` | 01, device ids | from each `seed`, make the Ed25519 key: its `public_key`, device `id` and six-digit `check` must match |
| `copy.json` | 14, the copy of the history at a Levee | from `encryption_private_key`, the `copy_key`; then the `name` of the object answering (`target`, `body`) with plaintext `plain` |
| `history.json` | Storage at rest (the wiki's `protocol/storage`) | from `history_key`, make its `kid` and each `tag`; the blob key from `blob_salt`, then a blob of the header and two frames with the nonces given: the second frame must be `frame2` exactly, the first must end in `frame1_tail`, and the whole blob must hash to `blob_sha256`; wrap the history key under `wrap_key` as `wrap_kind` with `wrap_nonce` (`wrapped`); seal it to `identity_public` with `ephemeral_secret` (`enc`, `sealed`), and open that with `identity_secret`; make `passphrase_key` (scrypt, the cost given) and `secret_key` from `unlock_salt` |
| `unlock.json` | Unlocking from a device (the wiki's `protocol/unlock`) | check `certificate` (the identity's, over `unlock_public`) and `offer` (the unlock key's, over `offer_public`); open `sealed` with `offer_secret` as `kind`: it is `wrapping_key`; seal it with `ephemeral_secret`: `enc` and `sealed` |
| `pond_keys.json` | A Pond's keys (the wiki's `protocol/ponds`) | from `seeds` (the Pond's key, then each one that replaced it) and `backup_seeds`, make the chain: the first line, then each line that replaces the key, committing to the next backup key. It must be `lines` exactly, and belong to `id` |
| `join.json` | 15, joining with a passphrase | from the `passphrase`, the number `w`. The exchange itself is RFC 9382's, whose vectors `lib/tests/proto_test.cpp` checks |
| `levee.json` | 01, 06 | from the `seed`, a Levee's Ed25519 `public_key`, its `id` and its sealing key (`seal_public_key`); and `custody`: check each `header` as a custody receipt from that Levee for the Puddle `for`, the request's `nonce` and the SHA-256 of `body`; say `ok`, `missing`, `wrong_key` or `bad`; and `undelivered`: check each `sig` as one item of that Levee's notice that it gave up on the request (`POST /stream/v1/undelivered`), likewise |
| `signatures.json` | 02 | `requests`: authenticate `header` for a request with that `method`, `target` and `body`, as the Puddle `checked_by` (or, with `accepts_any`, as anyone: recipient `*`), at `now_ms`, knowing only `sender`'s key; say `ok`, `reject` (the plain `404`) or `clock_skew`. `receipts`: check `header` as the caller of a request with that `nonce`, given `status`, `body` and the certificate it saw (`seen_fp`), knowing `responder`'s key; say `ok`, `missing`, `wrong_key`, `bad` or `other_cert` |

Keys are given as hex in the files; in the headers they are as `spec/02-signatures.md` says.

They were made by Puddle (`tests/protocol_vectors_test.c`, with `PUDDLE_WRITE_VECTORS=<this folder>`), which checks
itself against them on every build. Pond checks itself against `signatures.json` too (`tests/protocol_test.cpp`). Making them again changes every signature (new nonces, a new identity), so it is
done only when the protocol changes, and every implementation then checks the new ones.

`levee.json` is made by libpuddle-proto (`lib/tests/proto_test.cpp`, with `PP_WRITE_VECTORS=<this folder>`), which also
builds key chains from fixed seeds and checks good and broken ones.

Not covered yet: key chains as a vector file, address records, Pond ids. Each needs a vector file before a second implementation relies on it.
