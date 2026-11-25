---
title: End to end encryption
nav_order: 20
---

Everything one Puddle says to another is **sealed** to the other's encryption key before it leaves, so only the two ends
can read it, whatever carries it: the network, a reverse proxy, a Levee. This is the protocol's
[Sealing](/wiki/protocol/sealing/) part; between members of a Pond who aren't friends, the same thing is done as a
[letter](/wiki/protocol/letters/).

## The keys

Every Puddle has three keys, all made from its recovery phrase ([Identity](/wiki/protocol/identity/)):

| Key | Kind | Used for | Kept |
|---|---|---|---|
| signing | Ed25519 | signing requests, answers (receipts), events, letters | on the machine, `identity/keys` |
| encryption | X25519 | others seal to it; it opens what they sealed | on the machine, `identity/keys` |
| roll | Ed25519 | only authorises changing the other two | nowhere: it exists while the phrase is typed in |

Others learn a Puddle's keys from its **key chain**, which its id is the hash of, so a chain can't be swapped for
someone else's. On first contact the key comes in the link: `puddle://home.example.org:8443?k=<key>`, and the chain that
arrives later must match it. Ponds and Levees have a sealing key too, derived from their own key's seed.

## Sealing a request and its answer

The construction is **HPKE** (RFC 9180): X25519, HKDF-SHA256, ChaCha20-Poly1305. A standard one, not our own,
implemented over OpenSSL 3.0's primitives and checked against the RFC's published test vectors.

1. The caller sets up an HPKE context to the recipient's encryption key. The context's `info` names the sender, the
   recipient and the request signature's one-time nonce, so a sealed body can't be moved to another request or replayed.
2. The body is sealed and sent with a `X-Puddle-Seal` header; the request is signed over the sealed bytes.
3. The recipient checks the signature **first**. A stranger gets the same plain `404` as a path that doesn't exist,
   and nothing is opened.
4. The answer is sealed under a key exported from the same context, in 64 KiB records, the last one marked so an answer
   cut short is noticed. Only the caller (who made the context) and the recipient (who opened it) can derive that key.
   A phone needs no encryption key of its own for this reason.
5. The answer carries the recipient's **receipt**, signed by its current key: proof of who answered, and what.

Files are sealed record by record as they are read, so a `Range` request is answered with the whole records that
cover it.

## What is end to end, and between which ends

| Conversation | Sealed between | Who in the middle can read it |
|---|---|---|
| Direct message between friends | your Puddle and theirs | nobody |
| Group chat | your Puddle and each member's, one sealed request per member | nobody |
| Files in a chat | as the message carrying them | nobody |
| Phone and its Puddle | the phone and its Puddle | nobody |
| Anything through a Levee | the far end and the Puddle behind the Levee | nobody: the Levee carries and spools sealed bytes |
| Direct message between Pond members (a letter) | the author's Puddle and the reader's | nobody: the Pond carries it and keeps nothing |
| A Pond's channels | each member's Puddle and **the Pond** | the Pond, by design (below) |
| Calls between Puddles | DTLS-SRTP between the two Puddles | nobody; a Levee's relay sees sizes and timing |
| A Pond's voice channels | each member and the Pond | the Pond, for now |

### Ponds

A Pond is like a Discord server: its channels live on it, so it reads what members post there, keeps it in its database,
and moderates it. Sealing to the Pond stops a proxy or anyone else in between from reading it, not the Pond itself.
Channels only members can read, and voice only members can hear, are later work
([ezp2p/pond#48](https://github.com/ezp2p/pond/issues/48)).

Direct messages through a Pond are different: a **letter** is signed by its author and sealed to its reader with the
same HPKE suite, so the Pond carries something it can neither read nor forge. It sees who writes to whom, when, and how
much, so it can limit the rate. Files in a letter are sealed under a key only the two hold, and pass through the Pond
piece by piece without being kept.

## What it doesn't hide

- **Metadata from carriers.** Whoever carries a request sees who it is from (the signature header), the route, when,
  and how big. A Pond sees who sends letters to whom. Hiding the sender from the carrier ("sealed sender") would cost
  the carrier its rate limits.
- **What the ends keep.** Sealing protects the trip. Once a message arrives, the Puddle opens it and keeps it as the
  signed event, **in the clear, in its data folder**, as does every friend's Puddle that received it. That is what
  [Encryption at rest](/wiki/encryption/at-rest/) is about.
- **A stolen key.** Someone holding a Puddle's `identity/keys` can open what is sealed to it and sign as it, until the
  owner rolls the keys with the recovery phrase.

## Choices made, and what's left

- **One encryption key per Puddle**, not one per chat or group, and no new key when a group's members change. A member
  can always forward what they read, so per-chat keys would only limit the harm of one stolen key
  ([Decisions: Identity](/wiki/decisions/identity/)).
- **No forward secrecy yet.** Each request gets a fresh ephemeral key (HPKE), but it is sealed to the Puddle's long-lived
  encryption key; someone who later steals that key, and recorded the sealed bodies where TLS ends (a proxy, a Levee's
  spool), can open them. Rolling keys limits this
  to what was sealed to the stolen generation.
- **A key rolled while a letter is on its way** can't be opened; the author tries again with the new chain. Keeping the
  previous key for a few days would close that gap ([Letters](/wiki/protocol/letters/#not-yet)).
