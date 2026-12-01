---
title: Algorithms
nav_order: 40
---

**ezp2p doesn't use RSA**, at any key size: not for identities, sealing, signatures, certificates, stored data or
calls. Puddle, Pond, Levee and the protocol library make no RSA keys and check no RSA signatures. If RSA-2048 were
broken, nothing on this page would change.

*(2026-12-01)* In late November 2026 a rumour that an AI lab had cracked RSA-2048 spread widely. Nothing has been
published to back it: no factored number, no method, no paper, and cryptographers quoted in the press didn't believe
it. The largest RSA challenge numbers factored in public are well short of 2048 bits. This page lists what ezp2p
uses, so the question can be answered quickly the next time it comes up.

## What is used where

| What | Algorithm | Where it's specified |
|---|---|---|
| Identity signing key, key rolls, paired phones | **Ed25519** | [Identity](/wiki/protocol/identity/), [Devices](/wiki/protocol/devices/) |
| Signing requests, receipts, events, letters | **Ed25519** | [Signatures](/wiki/protocol/signatures/) |
| Encryption key, sealing to another Puddle, Pond or Levee | **HPKE** (RFC 9180): **X25519**, HKDF-SHA256, **ChaCha20-Poly1305** | [Sealing](/wiki/protocol/sealing/) |
| Ids, key ids, key chains | **SHA-256**, written in base32 or hex | [Identity](/wiki/protocol/identity/) |
| History kept on disk and on a Nimbus | **ChaCha20-Poly1305** in 64 KiB frames, keys from **HKDF-SHA256** | [Storage at rest](/wiki/protocol/storage/) |
| Tags a Nimbus files history under | **HMAC-SHA256** | [Storage at rest](/wiki/protocol/storage/) |
| The history key, for each way in | sealed with HPKE to the identity's X25519 key, or wrapped with ChaCha20-Poly1305 | [Storage at rest](/wiki/protocol/storage/) |
| Passphrase → key | **scrypt** (N = 2¹⁷, r = 8, p = 1); Argon2id being assessed ([ezp2p/protocol#16](https://github.com/ezp2p/protocol/issues/16)) | [Storage at rest](/wiki/protocol/storage/) |
| Backups | sealed to the identity's key, as above | [Backup](/wiki/puddle/design/backup/) |
| TLS certificate a Puddle, Pond or Levee makes for itself | **ECDSA P-256**, self-signed | [TLS](/wiki/encryption/tls/) |
| Voice and video calls (WebRTC: DTLS-SRTP) | ECDSA P-256 certificates, libdatachannel's default | [Calls](/wiki/protocol/calls/) |
| Levee's TURN relay for calls | HMAC-SHA1 and MD5, as the TURN standard (RFC 8489, RFC 8656) requires | [Levee](/wiki/protocol/levee/) |

Notes:

- **TLS is transport only**, so a certificate's algorithm doesn't decide who anyone is or who can read anything. A
  Puddle behind a reverse proxy may present an RSA certificate from Let's Encrypt; that's fine, because everything inside
  the connection is sealed and signed with the keys above ([TLS](/wiki/encryption/tls/)).
- **TURN's HMAC-SHA1 and MD5** only check that someone may use the relay, and the standard fixes those algorithms. The
  call itself is encrypted end to end by DTLS-SRTP; the relay only passes packets along.
- **Keychains:** when a Puddle keeps its unlock key in the operating system's keychain (macOS Keychain, Windows DPAPI,
  the Secret Service on Linux), that keychain's own encryption protects it. It's the operating system's, not ours.
- Everything is OpenSSL 3.0's implementation. Nothing here is our own cryptography, and each construction is checked
  against published test vectors in [ezp2p/protocol](https://github.com/ezp2p/protocol).

## What would break it

- **A classical attack on factoring** (the kind of break the RSA-2048 rumour was about) doesn't affect any of this:
  elliptic curves, hashes and ciphers rest on different problems.
- **A large quantum computer** would. Shor's algorithm breaks elliptic-curve keys (X25519, Ed25519, P-256) as surely as
  RSA, and probably with fewer qubits. None exists today. The risk to plan for is *record now, decrypt later*: someone
  keeping sealed traffic or a copy of a Nimbus today, to open once one does. The symmetric parts (ChaCha20-Poly1305,
  SHA-256, HMAC) stay safe at their key sizes. Moving sealing to a post-quantum hybrid (X25519 with ML-KEM, as TLS has
  started to) isn't planned yet.
