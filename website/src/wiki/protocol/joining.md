---
title: "15. Joining with a passphrase"
nav_order: 19
---

**Status:** being built ([ezp2p/puddle#225](https://github.com/ezp2p/puddle/issues/225)): libpuddle-proto, Pond
(protocol 18) and Puddle. Not released, and it may still change. Not audited. Vector: `vectors/join.json`.

Someone with the address of a Pond, or of a Pool's seeding admin, and a passphrase or a one-time code is given an invite,
and then joins with it as with any other. Anyone else learns nothing: nothing sent can be tried against a dictionary, each
attempt is one guess, and a place with no passphrase looks the same as a wrong one.

## The method

SPAKE2 with P-256, SHA-256, HKDF and HMAC, as [RFC 9382](https://www.rfc-editor.org/rfc/rfc9382) writes it
(SPAKE2-P256-SHA256-HKDF-HMAC). Shares are uncompressed points, 65 bytes.

- `w`: scrypt (N = 2^15, r = 8, p = 1, 40 bytes out, salt `puddle-join-v1`) of the passphrase's UTF-8 bytes, taken as a
  big-endian number modulo the group's order. Whoever sends it trims space, tab and newline from both ends first.
- Identities: `puddle-join-v1 client` and `puddle-join-v1 server`.
- The invite is sealed with AES-256-GCM under `HKDF-SHA256(Ke, "puddle-join-v1", "invite")`, with a nonce of twelve zero
  bytes (the key is used once). The tag follows the text.

## The requests

Both are `POST`, neither signed nor sealed, over TLS whose certificate is not checked. Bytes are lowercase hex.

`/join/v1/start`: `{"pa": "<share>", "hint": ""}` gives `{"s": "<attempt>", "offers": ["<share>", ...]}`, one offer for
each passphrase that may be meant. A one-time code is `xxxx-xxxx-xxxx` (of `0123456789abcdefghjkmnpqrstvwxyz`, so 60
bits); `hint` is then its first group, which says which code is meant, and `""` for anything else. At most 16 offers, and
the caller refuses more: each is a guess an impostor could make of the caller's passphrase.

`/join/v1/finish`: `{"s": "<attempt>", "proofs": ["<cA>", ...]}`, one for each offer in order, gives
`{"offer": i, "cb": "<cB>", "invite": "<sealed>"}`. The caller checks `cb` before opening `invite`. An attempt is good
once, and for a minute.

Everything that is not a right proof is answered as an unknown path, `404`. `start` is limited (10 at once, then one each
10 seconds).

## The invite

A `pond://` or `pool://` link. It is made when the proof holds: one use, good for a day. A one-time code is gone once it
has been used, and lasts a week unused. Whoever serves keeps `w`, never the passphrase's text.

A Puddle behind a Levee cannot be asked yet: the Levee does not pass `/join/v1/` on.
