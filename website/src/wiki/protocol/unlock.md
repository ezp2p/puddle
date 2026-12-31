---
title: "Unlocking from a device"
nav_order: 16
---

How a paired phone, or `puddled --unlock`, opens a Puddle that started **locked**
([ezp2p/puddle#141](https://github.com/ezp2p/puddle/issues/141)). No passphrase is ever sent.

## The short version

1. The owner lets a phone unlock the Puddle. The phone makes a random key, keeps it, and gives it to the Puddle once.
2. The Puddle stores its history key wrapped under that key, as one more entry in its
   [keyring](/wiki/protocol/storage/#the-keyring). It doesn't keep the phone's key.
3. When the Puddle starts locked, it makes a fresh key, held only in memory, and proves that the key is its own.
4. The phone checks the proof, then sends its key sealed to the fresh one. The Puddle opens and starts.

The fresh key is new at each start, so a recording of one unlock is no use at the next.

## In the keyring

- `{"kind": "device", "device": "<device id>", "wrapped": "<60 bytes>"}`, one for each phone: the history key wrapped under
  32 random bytes the phone keeps, as every other way in is, with `kind` `device`.
- `{"kind": "unlock", "seed": "<32 bytes>", "cert": "<base64>"}`: not a way in. An Ed25519 key **in the clear**, so a locked
  Puddle can sign, and the identity's certificate for it. It is certified again when the identity's keys roll.

## Signatures

Base64 of Ed25519, over these texts (each line ends in `\n`; keys in hex):

| What | Text | Signed by |
|---|---|---|
| `cert` | `puddle-unlock-cert-v1`, the user id, the unlock key | the identity's signing key |
| `sig` | `puddle-unlock-offer-v1`, the user id, the history key's `kid`, the fresh key | the unlock key |

## The routes

A locked Puddle answers these and nothing else. With another id, or none, they are the plain `404`.

**`GET /unlock/v1?id=<user id>`**

    {"v":1, "kid":"…", "key":"<the fresh X25519 key>", "sig":"…", "unlock_key":"…", "cert":"…", "chain":"<its key chain>"}

The caller MUST check all of it before sending anything: the chain is that id's, the chain's current key signed `cert`, and
the unlock key signed `sig`.

**`POST /unlock/v1?id=<user id>`** `{"kind", "enc", "sealed"}`

HPKE, as [Sealing](/wiki/protocol/sealing/) uses it, to the fresh key: info `puddle-unlock-v1\n<kid>\n<fresh key, hex>`, aad
the `kind`, plaintext 32 bytes. `204` if it opened, else `404`.

| `kind` | The 32 bytes |
|---|---|
| `device` | the phone's key |
| `passphrase` | the key scrypt gives for the passphrase (`puddled --unlock` works it out itself) |
| `history` | the history key itself (`puddled --unlock` with the recovery phrase, which opens it there) |

A phone gives its key with `POST /device/v1/unlock {"key"}`, signed and sealed as all its requests are, and only once the
owner allows it. `GET /device/v1/status` says `unlock`: `no`, `allowed` (it should give a key) or `set`.

Vectors: `vectors/unlock.json`.

## A Pond

A locked [Pond](/wiki/pond/design/#a-locked-pond) is unlocked the same way
([ezp2p/pond#60](https://github.com/ezp2p/pond/issues/60)), with its own id in place of the user id. What differs:

- `kid` is the first 32 hex characters of the SHA-256 of the Pond's current public key.
- `cert` is signed by the Pond's key.
- In place of `chain`, GET's answer has `pond_key` (that public key, hex) and `keys` (its [key chain](/wiki/protocol/ponds/), or `""`).
  The caller MUST check that the chain only adds to the one it holds and ends in `pond_key`. With no chain, the id must be the hash
  of `pond_key`.
- What is wrapped is the seed of the Pond's key.

| `kind` | The 32 bytes |
|---|---|
| `puddle` | the key an operator's Puddle made and keeps |
| `passphrase`, `secret` | the key that way in gives (`pondctl unlock` works it out itself) |

A Puddle asks without signing or sealing, so the question says nothing about who asks. A Pond that proves it is locked shows as
`locked`, not `not_proven`. Either way, nothing of the owner's is sent there.

## What this doesn't protect, and what it can't do yet

- **The disk and the network together.** The unlock key is in the clear, so someone with a copy of the disk who can also
  redirect the phone's traffic can pretend to be the locked Puddle and collect the phone's key.
- **An old copy of the keyring.** Taking a phone's permission away removes its entry, but an older copy of `keyring.json` still
  opens with that phone's key.
- **Behind a Levee.** Reaching the Levee needs keys that are locked too. So the phone must be able to reach the Puddle
  directly (at home, say), at the address it already uses.
- **On the phone**, the key is in the app's private storage, beside the phone's own key, not in the system keystore.
- **The desktop app** asks for the passphrase in its window. Only `puddled` can be unlocked this way.
- **The first start** after this came in must be unlocked another way once: that start makes the unlock key.

This is also why `identity/chain.jsonl` must be readable on a locked Puddle: it is how the phone checks the certificate.
