---
title: "11. Storage at rest: the history key, blobs and tags"
nav_order: 12
---

**Status:** specified, with test vectors and the shared library's functions ([ezp2p/protocol#13](https://github.com/ezp2p/protocol/issues/13)).
Built into Puddle: unlocking ([ezp2p/puddle#136](https://github.com/ezp2p/puddle/issues/136)) and everything it keeps
written as blobs and tags below ([ezp2p/puddle#137](https://github.com/ezp2p/puddle/issues/137)). Batches are not, until
there is a Nimbus. Why, and what was decided, is
in [Encryption at rest](/wiki/encryption/at-rest/) and [Decisions: Puddle, Nimbus and Levee](/wiki/decisions/architecture/).

## Why this is in the protocol

What a Puddle keeps on its own disk is its own business. It is written down here because **a Nimbus stores the same
bytes for other people**, and a person's devices, each built on its own, must all read what the others wrote: the
desktop's storage, a phone's cache and a Nimbus hold one format.

## The history key

- One **history key**: 32 random bytes, made once, shared by all of a person's devices. Everything they keep is encrypted
  under keys made from it.
- Its **kid** names it without giving it away: the hex of 16 bytes of HKDF-SHA256(history key, no salt,
  `puddle-history-kid-v1`).
- It is separate from the identity's keys: rolling the identity's keys doesn't change it, and it never goes on the wire
  except sealed to one of the person's own keys.
- It is **never kept in the clear**. A device keeps it wrapped, once for each way it can be unlocked, in a **keyring**.

### Ways of unlocking

Each way gives a 32-byte **wrapping key**. The history key is wrapped under it: a random 12-byte nonce, then
ChaCha20-Poly1305 of the history key under the wrapping key, with the aad `puddle-history-wrap-v1\n<kind>\n<kid>`. That is
60 bytes. Unwrapping MUST check that what comes out has the kid the keyring names.

| `kind` | The wrapping key |
|---|---|
| `passphrase` | scrypt of the passphrase (UTF-8) with a random 16-byte salt. The default cost is log2 N = 17, r = 8, p = 1 (about 128 MiB, a fraction of a second); allowed: log2 N 10 to 22. |
| `secret` | a secret given to a container (a file, an environment variable; at least 16 bytes): HKDF-SHA256(secret, the random 16-byte salt, `puddle-unlock-secret-v1`) |
| `keychain` | 32 random bytes the operating system keeps for this device (macOS Keychain, Windows DPAPI, Linux Secret Service, Android Keystore), under the entry's `name` |

### Sealed to the identity

Every keyring also holds the history key **sealed to the identity's encryption key**, so the recovery phrase can always
get history back, whatever happened to the other ways in. It uses HPKE exactly as [Sealing](/wiki/protocol/sealing/) does
(DHKEM X25519, HKDF-SHA256, ChaCha20-Poly1305), with the info `puddle-history-key-v1\n<kid>` and no aad: the 32-byte `enc`,
then the 48-byte sealed key. When the identity's keys are rolled, it is sealed again to the new key.

A new device linked to the identity gets the history key the same way: sealed to it, after the owner compares a check code
on both screens.

### The keyring

`keyring.json` at the top of the data folder. It is kept in the clear (everything in it is wrapped or sealed), because it
is what is read before anything can be unlocked. Hex for bytes:

```json
{
  "v": 1,
  "kid": "af3c0bd2e56a3cce119fe169afcb0559",
  "wraps": [
    { "kind": "identity", "identity_key": "<the encryption public key sealed to>", "enc": "<32 bytes>", "sealed": "<48 bytes>" },
    { "kind": "keychain", "name": "puddle-af3c0bd2", "wrapped": "<60 bytes>" },
    { "kind": "passphrase", "salt": "<16 bytes>", "scrypt": { "log2_n": 17, "r": 8, "p": 1 }, "wrapped": "<60 bytes>" },
    { "kind": "secret", "salt": "<16 bytes>", "wrapped": "<60 bytes>" }
  ]
}
```

The `identity` entry MUST be there. Any of the others unlocks the device, and adding or removing one rewrites only this
file. An implementation MUST ignore a `kind` it doesn't know, so new ones can be added.

## Blobs

Everything kept is a **blob**: a named sequence of bytes, as Puddle's [storage layer](/wiki/puddle/design/storage/) keeps them.
Encrypted, a blob is a header and then frames.

**The header** (40 bytes): `PDLB`, a version byte `01`, three zero bytes, and 32 random bytes of **salt**, new for every blob.
The blob's key is HKDF-SHA256(history key, salt, `puddle-blob-v1`).

**A frame**:

| Bytes | What |
|---|---|
| 4 | its length after these 4 bytes, big-endian: 12 + the plaintext's length + 16 |
| 12 | a random nonce, new for every frame |
| n + 16 | the plaintext (at most 65,536 bytes) sealed with ChaCha20-Poly1305 under the blob's key, aad `puddle-blob-v1` |

- **Written whole** (a file, a record, a keys file): frames of 65,536 bytes, the last one shorter. Frame *i* then starts at
  byte 40 + *i* × 65,568, so a `Range` read decrypts only the frames it covers.
- **Appended to** (a chat log, the call history, a key chain): each append is one frame, holding one log record or
  several. Nothing already written is touched.
- **Reading**: frame by frame from the header. A last frame that is cut short (fewer bytes than its length says) was a
  write that never finished: it is dropped, as an unfinished last line is today. A frame that doesn't open, or a length
  outside 28 to 65,564, means the blob is damaged: report it, and never delete on suspicion.
- **An empty blob** is the header alone.

### Tags

Names that would tell something are replaced by **tags**: the base32 (lower case, no padding, 52 characters) of
HMAC-SHA256 under the key HKDF-SHA256(history key, no salt, `puddle-history-tag-v1`), over `<kind>\n<name>`. `kind` is
lower case letters and `-`. The kinds so far:

| Kind | Name | What it names |
|---|---|---|
| `chat` | the chat id | a chat's folder (for a direct message the id could otherwise be worked out from the two people's ids) |
| `record` | `<collection>/<key>` | a record of a device's own state (a group, a file being fetched, a Pond DM). The blob holds `<key>\n` and then the record, so a device can list them; one whose key doesn't give its name back is not read |
| `file` | the file's id, or a picture's SHA-256 (lower case hex) | a file's or picture's blobs, so someone holding a known file can't tell it is here. On the wire it is still asked for by hash |
| `pond` | the Pond's id | the folder a Puddle keeps for a Pond it follows |

A Nimbus is to keep files by the same `file` tags, so it can't tell which known files someone holds either; its format
isn't designed yet.

What stays visible: the day of each day-file (that is how a device asks for what is new), the size of each blob, and when
it changes ([ezp2p/puddle#154](https://github.com/ezp2p/puddle/issues/154)).

### Batches, for a Nimbus

*Replaced 2026-12-31:* a Levee keeps [a copy of the history](/wiki/protocol/lagoon/#the-copy-of-the-history) instead,
made of blobs as below.

A device sends a Nimbus what it appended as a **batch**: an encrypted blob, kept by the Nimbus under (the chat's tag, the
day). Its first frame starts with the line `puddle-batch-v1 <device id> <seq>\n`, where `seq` counts that device's batches
from 1 with no gaps, so a device that sees another's batch 7 without 6 knows one is missing. The rest is log records, as
in the device's own log. The Nimbus API itself is not specified yet.

## Choices made

- **scrypt, not Argon2id, for now.** Argon2id is the newer recommendation, but OpenSSL has it only from 3.2, and the Linux
  downloads are built with Ubuntu 22.04's 3.0. It is to be added once every download supports it. The keyring names the
  function, so `argon2id` can be added as a new entry without changing anything else.
- **A random nonce for every frame**, under a key made new for every blob. An append or a rewrite never reuses a
  nonce, which a counter can't promise once a blob is rewritten. With 96-bit random nonces, one blob stays safe for
  about 2³² frames (256 TiB in whole frames); no blob comes near that.
- **The path is not bound into the key.** A blob can then be moved (a folder put in place in one step, as a new
  identity is) by renaming it, without decrypting and encrypting it again.
- **Confidentiality, not integrity against someone who can write the disk.** Every frame is authenticated, so nothing
  inside a frame can be changed unnoticed. But someone who can write the data folder could drop whole frames, swap whole
  blobs, or put back an older copy, and this format would not notice. That attacker is out of scope
  ([what it protects against](/wiki/encryption/at-rest/#what-it-would-protect-against-and-what-not)). Messages stay signed by
  their authors, so a changed message would still fail its signature.

## Test vectors

`vectors/history.json` in `ezp2p/protocol`: the kid and two tags from a history key; a blob of two frames with fixed
nonces; the history key wrapped, and sealed to an identity with a fixed ephemeral key; the keys a passphrase and a
container secret give. The shared library checks itself against them on every build (`lib/tests/proto_test.cpp`), and they
were checked against a separate implementation of the same rules when they were made.
