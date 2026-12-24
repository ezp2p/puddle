---
title: Encryption Explained
nav_order: 0
---

How ezp2p keeps what you say private, in three layers. Each one guards against something different, and none of them
stands in for another.

| Layer | Protects | Against | Status |
|---|---|---|---|
| [TLS](/wiki/encryption/tls/) | the connection | someone on the network who isn't at either end | built; transport only |
| [End to end](/wiki/encryption/end-to-end/) | each request, answer, letter and file | anyone who carries it: a reverse proxy, a Levee, a Pond passing on a direct message | built (sealing, letters) |
| [At rest](/wiki/encryption/at-rest/) | what a Puddle keeps on disk | someone who gets the disk, a copy of the data folder, or a server's snapshots | built |

The short version:

- **Who** someone is rests on their signing keys, never on a certificate.
- **Privacy on the wire** rests on their encryption key: everything is sealed to the far end, so TLS only carries the
  bytes.
- **Privacy on disk** rests on a history key: a Puddle encrypts what it keeps
  ([At rest](/wiki/encryption/at-rest/)).

Some stronger protections were considered and left out:
[what they were, and why](/wiki/encryption/considered/).

**No RSA.** Signatures and keys are Ed25519 and X25519, ciphers ChaCha20-Poly1305, hashes SHA-256; the full list, and
what would and wouldn't break them, is on [Algorithms](/wiki/encryption/algorithms/).

The exact rules, byte for byte, are in the Protocol section: [Sealing](/wiki/protocol/sealing/),
[Letters](/wiki/protocol/letters/), [Identity](/wiki/protocol/identity/). These pages explain them and how they fit
together.
