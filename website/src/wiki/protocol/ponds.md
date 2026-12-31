---
title: "05. Ponds: a Puddle and a community server"
nav_order: 6
---

*Moved here from `ezp2p/protocol/spec/05-ponds.md` on 2026-11-25.*

A **Pond** is a community server, like a Discord server: channels, many members, history kept **on the Pond**. A
member's Puddle caches what it has seen. There is no peer to peer here: members talk to the Pond, and the Pond never calls
a Puddle. Two members may write to each other privately through it, as letters it passes on and can't read (part 10). The routes are `/pond/v1/...`; Pond's `api/pond.yaml` and
[`docs/design.md`](/wiki/pond/design/) have them in full.

## Joining and being a member

- **Invite links**: `pond://<address>?invite=<26 base32>&k=<the Pond's sealing key, 52 base32>` (part 09: the join is
  sealed to it). A used-up, expired, revoked or unknown invite is `404`. An invite without `k` is the old kind and is
  refused by the Puddle.
- **Joining** (`POST /pond/v1/join`): `{invite, chain, profile}`, signed for recipient `*` (the Puddle doesn't know the
  Pond's id yet), proven by the chain in the body. The answer carries the Pond's id, name, channels and event cursor.
- **Every other route** is signed for the Pond's id by the member's current key (part 02). A non-member gets `404`.
- **Keys**: a member that rolls its keys sends its new chain to `POST /pond/v1/keys`.
- **Events**: one request held open on `GET /pond/v1/events?after=<cursor>` (up to 25 seconds). Because the Puddle
  always makes the connection, this works from behind NAT and through a Levee.
- **What a Pond can do** is in `/pond/v1/info`: `protocol` (a number) and `features` (`files`, ...).
- **Addresses** (feature `addresses`): `pond` in `/info`, in the answer to a join and in `pond` events may carry
  `"addresses": {"seq": <n>, "list": ["host[:port]", ...]}`, 1 to 8 of them, the one to use first at the front. A Puddle takes
  a list only if its `seq` is larger than the last one's, and whole or not at all. It MUST NOT use an address until the Pond
  has answered there with a good receipt. Nothing signs the list by itself: like everything a Pond says, it is believed for
  the receipt on the answer that carried it.
- **Pictures** (protocol 6, feature `pictures`): the Pond's icon and the pictures in members' profiles are images of up to
  1 MiB, named by the SHA-256 of their bytes as `{hash, mime, size}`, exactly as a profile names a picture between
  Puddles (part 03). A member sends one with `POST /pond/v1/pictures` (the bytes) before naming it in its profile; members
  fetch one that is shown (the icon, in `pond.icon`, or one in a member's profile) with `GET /pond/v1/pictures/{hash}`, and
  check it against what named it before showing it.

- **Direct messages** (protocol 8, feature `dms`): letters between members, sealed from one Puddle to the other and
  relayed by the Pond from memory, never kept (part 10, "Through a Pond"). A member's `dms` says whether they take them.

## Proving who answers, and sealing

Protocol 5 of `/pond/v1`, the features `receipts` and `sealed`. The Pond's `pond` object in `/info` (and in a join's
answer) gives its Ed25519 public key as `key` (hex), whose SHA-256 in base32 is the Pond's id (or which its chain ends in: "Replacing the key"), and its sealing key as
`seal_key` (hex), derived from the same seed (part 09). The join's `seal_key` must be the invite's `k`.

- **Every request is sealed** to `seal_key` (part 09); one that isn't is `400 not_sealed` once it has authenticated.
- **Every answer to an authenticated member**, and the answer to a join that worked, is sealed back and carries the Pond's
  receipt (part 02, v2): a Puddle believes an answer only with it.
- **A request the Pond opened but refused** (someone who isn't a member) gets the same `404` as an unknown path, sealed
  under that request's key and unsigned. Only the Pond could seal it, so a removed member can tell it is the Pond saying
  so; a plain `404` (or one that won't open) proves nothing, and the Puddle shows the Pond as `not_proven` and keeps
  trying.
- **No certificate** is pinned, proven or compared. A Pond behind a reverse proxy, or renewing a Let's Encrypt
  certificate, needs nothing from its members or from them.

## Replacing the key

The feature `key_chain`. A Pond's id is the hash of its **first** key, and stays when the key is replaced. `pond` in `/info`, in
the answer to a join and in `pond` events may then carry `keys`: the Pond's chain, as text. It is one record per line, each line
ending in `\n`, at most 64 lines and 64 KiB.

    {"record": {"type": "pond.inception", "pond": <id>, "seq": 0, "signing": ..., "sealing": ..., "backup": ...}, "sig": ...}
    {"record": {"type": "pond.rotate", "pond": <id>, "seq": 1, "prev": ..., "signing": ..., "sealing": ..., "backup_key": ...,
      "backup": ...}, "sig": ..., "sig_prev": ..., "sig_backup": ...}

- `signing` and `sealing` are the keys from then on, in base64. The inception's `signing` hashes to the id.
- `backup` is the hex SHA-256 of the public backup key (Ed25519) that must approve the next record. `backup_key` is that key,
  shown when it is used.
- `prev` is the hex SHA-256 of the record before. `seq` goes up by one.
- All signatures are Ed25519 over the record's exact bytes: `sig` by the record's own `signing`, `sig_prev` by the key before, and
  `sig_backup` by `backup_key`.

**A Puddle MUST** check the whole chain, and take it only if the `key` and `seal_key` given with it are the ones it ends in.
It keeps the chain, and afterwards takes only one that begins with exactly what it keeps. So a copied key can't replace itself, and
no one can go back to an older key. Without a chain kept, it takes the first valid one for the Pond's id. Once it keeps one,
it refuses a Pond that gives none.

**Missed it?** A Puddle that was away seals its request to the old key. The Pond can't open it, and does nothing with it. It checks
the signature, which covers the body as sent. To a member it answers `421 {"error": "key_changed", "keys": <the chain>}`, not
sealed; to anyone else, `404`. The chain proves itself, so the Puddle needs no receipt. It takes the new keys and sends the
request again, once. Nothing in this answer is secret.

Making and checking chains is in libpuddle-proto (`pp_pond_chain_verify`), with the vectors in `pond_keys.json`.

## Editing and deleting messages

Protocol 14 of `/pond/v1`, the feature `message_edits` (Pond's [`docs/design.md`](/wiki/pond/design/), "Editing and deleting messages"). The Pond
holds the history, so it is the Pond, not the author's Puddle, that changes it; nothing here is signed by the author yet (see
"Later").

- **Edit** (`POST /pond/v1/channels/{channel}/messages/{message}/edit {text?, files?}`): only the author's, and an edit only
  drops files (`files`: the ids kept). A message gains `edited` (ms) once edited.
- **Delete** (`.../delete`): the author's own, or anyone's for a member the channel lets `manage_messages`.
- **Events**: `message_edited` (the message as it reads now) and `message_deleted` (`{id, channel}`), given like any event
  about a channel. A Puddle puts an edit in place of the message it keeps (ignoring one that names another author) and
  forgets a deleted one with its files. The Pond rewrites the earlier events about the message, so a member catching up
  never receives what was taken back: they say it as it reads now, or become `message_deleted`.
- **The message log** is the Pond's: every earlier text, and deleted messages with their files, for members the channel lets
  `view_message_log`, until it is purged (`.../purge`). Members without it see only the message as it reads now, or nothing.
  A Puddle that copied a message before it was edited or deleted may still hold it: deleting is a request to hide, not an
  erase, as between Puddles (Puddle's [`docs/storage.md`](/wiki/puddle/design/storage/)).

## Voice servers

With the feature `voice_servers`, a Pond's voice may be carried by other servers than the Pond
([design](/wiki/puddle/design/voice-servers/)). `/info` lists them as `voice_servers: [{id, address, location}]`, the id
`pond` being the Pond itself, and a voice channel has `voice_server`, its choice (`""` any, `AU`, `AU-WA`, or an id).
Joining is the same request. The answer's SDP names the server that carries the room, and it is `409 no_voice_server`
when none the channel allows is there.

**Between a Pond and its voice server.** The Pond calls; the voice server never does. They share a 32-byte secret, given
once in a link, `voice://host[:port]?secret=<64 hex>`.

`POST /voice-server/v1` over HTTPS, the certificate not checked. The body is a 12-byte nonce, then
ChaCha20-Poly1305 ciphertext and tag. The key is HKDF-SHA256 of the secret (the 64 characters) with info
`puddle-voice-server-v1`. The additional data is `request`, and for the answer `answer ` and the request's nonce. The
text is JSON with `ts` (ms) and `op`. A request more than 5 minutes off, seen before or not opening is `404`.

| `op` | Fields | Answer |
|---|---|---|
| `who` | `silenced: [member]` | `{location, here: [{channel, member, slot, muted, deafened, camera, screen, server_muted, speak, video}]}` |
| `join` | `member, channel, sdp, udp, ip, speak, video` | `{status, error, session, sdp, udp, slot}` |
| `state`, `watch`, `leave` | `member, session`, and as the member's request | `{ok}` |
| `allow`, `remove` | `member, channel` (and `speak, video`) | `{ok}` |
| `mute` | `member, muted` | `{ok}` |
| `disconnect` | `member` | `{ok}` |

A voice server lets everyone go when its Pond has said nothing for 60 s.

## Later (protocol, not built)

- **Messages signed by their authors**, so a Pond can't forge what a member said (members trust the Pond for what it
  shows today, as they trust a Discord server). The event format would be a Puddle event (part 03): the author's
  signature over exact bytes, naming `kid`. An edit or deletion would then be the author's own `edit` or `redact` event, as
  between Puddles (Puddle's [`docs/storage.md`](/wiki/puddle/design/storage/)), and a moderator's deletion the Pond's.
- **Roles and moderation** travel as Pond events like any other.
