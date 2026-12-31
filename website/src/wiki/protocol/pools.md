---
title: "13. Pools: a community without a server"
nav_order: 17
---

**Status:** built in Puddle's `dev` branch ([ezp2p/puddle#52](https://github.com/ezp2p/puddle/issues/52)), not
released. It may still change. There are no test vectors yet ([ezp2p/protocol#6](https://github.com/ezp2p/protocol/issues/6)).

A **Pool** is a community (channels, members) that no one server holds. Its members' Puddles keep and sync it between
them, much as BitTorrent peers share a file.

## Who takes part

| | What it is | Its address |
|---|---|---|
| **Founder** | One of those who made the Pool: an Auth Puddle above all the others | only if it seeds |
| **Auth Puddle** | A member who administers the Pool | only if it seeds |
| **Seeder** | A member who opted in: keeps the Pool's content, serves it and passes new events on | shown to members |
| **Member** | Anyone else in it. Calls out to seeders, is never called | never shown to other members |
| **Pool node** | A daemon that only seeds, so that members' own Puddles are spared. It holds no Pool keys | shown to members |

Seeding is always opt-in. A seeder sees the network address of whoever connects to it.

## Ids

Each is the base32 of a SHA-256, 52 characters, as user ids are.

| Id | Hash over |
|---|---|
| Pool | `puddle-pool-v1\n<creator>\n<ts>\n<nonce>` |
| Channel | `puddle-pool-channel-v1\n<pool>\n<ts>\n<nonce>` |
| Pool node | `puddle-pool-node-v1\n` and the node's 32-byte Ed25519 key |

## Events

One compact JSON object, at most 32 KiB, kept and sent byte for byte. Its id is the SHA-256 of those bytes. The
signature, outside them, is `<kid>:<base64>`: Ed25519 over `puddle-pool-event-v1\n` and the bytes.

    {"type":..,"chat":<log>,"pool":<pool>,"sender":<id>,"ts":<ms>, ...}

`chat` names the log: the Pool's id for the **admin log**, a channel's id for its messages.

| Type | Log | Fields | Who it counts from |
|---|---|---|---|
| `pool.create` | admin | `k`, `enc` (the name), `nonce`, `chain` | the creator |
| `member.join` | admin | `chain`, `invite`, `invite_sig` | the joiner |
| `member.keys` | admin | `chain` | a member, after rolling their keys |
| `member.leave` | admin | | that member |
| `seeder.on`, `seeder.off` | admin | `address` (on) | that member |
| `member.remove`, `member.ban`, `member.unban` | admin | `member` | an Auth Puddle |
| `auth.add`, `auth.remove` | admin | `member` | an Auth Puddle |
| `pool.rename` | admin | `k`, `enc` | an Auth Puddle |
| `channel.create`, `channel.rename`, `channel.delete` | admin | `channel`, `k`, `enc` (the name), `nonce` (create) | an Auth Puddle |
| `node.add`, `node.remove` | admin | `node`, `key`, `seal`, `address` (add) | an Auth Puddle |
| `lagoon.add`, `lagoon.remove` | admin | as `node.add`, `node.remove` | any member (remove: only their own) |
| `lagoons.allow` | admin | `on` (1 or 0) | a founder |
| `channel.voice` | admin | `channel`, `voice` (a choice, see [Voice rooms](#voice-rooms)) | an Auth Puddle |
| `voice.add`, `voice.remove` | admin | `node`, `key`, `seal`, `address`, `location` (add) | as [Voice rooms](#voice-rooms) says |
| `key.new` | admin | `k`, `prev` | an Auth Puddle |
| `key.grant` | admin | `k`, `to` | an Auth Puddle |
| `founder.add` | admin | `member` | a founder |
| `message` | channel | `k`, `enc`, `blobs` | a member |
| `redact` | channel | `ref` | the message's author, or an Auth Puddle |

A node listed by `node.add` or `lagoon.add` counts only while whoever added it is in the Pool, and is a founder or the last
`lagoons.allow` says `on: 1` (it starts off). One member's node can't be taken over by another, except by a founder. An
Auth Puddle adds with `node.add`, which builds from before `lagoon.add` also read; those keep `lagoon.add` and pass it on,
and don't call that node or answer it.

Keys for signing come with the Pool: a member's chain (part 01) is in their `member.join`, so any peer can check any event
without asking anyone. An event signed by any key in its author's chain verifies.

Every admin event but `pool.create` also has `seen`: the ids of the newest admin events its author had, those nothing
else had followed yet (at most 64). A peer keeps an event only once it has everything in its `seen`. A `member.join`'s
`seen` is the invite's.

## State

Everyone folds the admin log in the same order, each event after those it says it has seen, and otherwise by (`ts`, `id`).
Each counts only if its sender could do it at that point. The same events therefore give the same members, roles, channels
and nodes everywhere. The last Auth Puddle can't leave, be removed or step down.

A new event is stamped later than the newest admin event its author has seen. A peer refuses an event stamped more than
five minutes ahead.

### Who is above whom

**Founders** are above everyone. The creator is the first. Any founder makes anyone else one with `founder.add`, a member
or someone not yet joined (who is a founder from the moment they join), as many as they like, at any time. A founder is
an Auth Puddle above every appointed one.

Nobody can remove, ban or demote a founder, another founder included, and a founder can't demote themselves. So
`founder.add` can't be taken back. A founder can leave, and gives it up: joining again, they are an ordinary member until
added again. The last founder in a Pool can't leave.

Founders are the Pool's authority in that what they sign can't be overruled by anyone below them, and nothing is decided
by vote. Each peer checks this itself. There is no central copy: a founder's event counts from when a peer has it.

Every other Auth Puddle is below whoever appointed them, and below those appointed before by the same one. An Auth Puddle
removes, bans or demotes another only from above, and lifts a ban only if they are as high as whoever set it.

### Removals and dates

A removed Auth Puddle still holds its signing key, and can date an event however it likes. So when an Auth Puddle is
removed, banned or demoted, everything they did as one that the removal **had not seen** (not in its `seen`, directly or
through others, and not itself following the removal) is undone, along with joins their invites let in. What they did that
the remover had already received stands. The cost: something honest they did in the moment before, not yet received, is
undone too. The same applies to an Auth Puddle who leaves.

## Encryption

Names, message words and files are encrypted end to end: a seeder keeps and passes them on, and only members can read
them. **A pool node holds no key.**

- A **Pool key** is 32 random bytes. Its id `k` is HKDF-SHA256 of it (salt `puddle-pool-key-id`), in hex.
- An event's `enc` is a frame of ChaCha20-Poly1305 (as part 10 seals stored files), base64, under HKDF-SHA256 of the Pool
  key (salt `puddle-pool-content-v1`, info `<pool>\n<log>\n<sender>\n<ts>`), so it can't be moved elsewhere. For names it
  holds the name; for a message, `{body, ref, files}`. The body is at most 16,000 bytes.
- `pool.create` announces the first key. `key.new` announces the next, and `prev` (`[{k, enc}]`) holds the keys before it
  sealed under it (info `<pool>\nprev\n<new k>`), so whoever has the newest reads everything older.
- `key.grant` gives a key to members: `to` is `[{id, seq, box}]`, at most 100, `box` being the key sealed with HPKE to the
  member's encryption key (info `puddle-pool-key-v1\n<pool>\n<k>`), `seq` the length of the chain that key came from.
  An online Auth Puddle grants the current key to whoever lacks it, and again after they roll their keys.
- When someone is removed, banned or leaves, an online Auth Puddle makes a new key with `key.new`. What is written after
  that is closed to them.

An invite link carries the current key, so a newcomer can read with no Auth Puddle online. **A link is therefore as
secret as the Pool's content.**

Still visible to anyone holding the events, pool nodes included: who is a member, who wrote when and in which channel,
sizes, and seeders' addresses.

## Invites and joining

An invite is a JSON object signed by an Auth Puddle over `puddle-pool-invite-v1\n` and its bytes:

    {"pool":..,"by":<id>,"ts":<ms>,"expires":<ms or 0>,"uses":<count or 0>,"nonce":..,"seen":[..]}

The link names one seeder, by address, signing key and sealing key (both base32):

    pool://<address>?pool=<id>&seed=<id>&key=<key>&k=<key>&invite=<base32 of "<sig>\n<invite>">&c=<the Pool key, base32>

The joiner sends `{chain, event, sig}` with its `member.join` to `POST /pool/v1/<pool>/join`. **Any** seeder can admit
them: the Auth Puddle need not be online.

An event whose `type` a peer doesn't know, from a member, is kept, passed on and named in `seen` like any
other, and changes nothing there: it is from a newer build ([upgrades](/wiki/puddle/design/upgrades/)).

## Changing keys

A member who rolls their keys publishes, in the admin log:

1. `member.sealed` (`chain`, `ids`: at most 300 per event, as many events as it takes): every message and `redact` of
   theirs, in every channel, that an earlier key signed.
2. `member.keys` (`chain`, `strict: 1`), signed with the newest key. It follows the lists through `seen`, so nobody holds it
   without them.

Once it is held, of what an earlier key of theirs signed: an admin event counts only if `member.keys` follows it, a message
or `redact` only if listed, and an invite only for a join it follows. Times are not consulted. `member.keys` without
`strict` (from before this) changes nothing about old keys.

## Routes

Every request is signed and sealed, and every answer to an admitted caller carries a receipt (parts 02 and 09). Only
seeders answer. Anyone who is not a member or a listed node gets `404`, the removed and banned included.

| Route | What it does |
|---|---|
| `POST /pool/v1/{pool}/join` | join, or show rolled keys; proven by the chain in the body |
| `GET /pool/v1/{pool}/summary` | `{logs: [{log, hash}]}` |
| `GET /pool/v1/{pool}/logs/{log}` | `{days: [{day, hash}]}`; `day` is `ts / 86400000` |
| `POST /pool/v1/{pool}/events/pull` | `{log, day, have}` to `{events, more, want}`; `have` and `want` are the first 16 hex of ids |
| `POST /pool/v1/{pool}/events/push` | `{events: [{event, sig}]}`, at most 100 |
| `POST /pool/v1/{pool}/bad` | `{blob, n}` or `{event}`: what you sent didn't check out. A hint: the peer checks its own copy |
| `GET /pool/v1/{pool}/files/{blob}` | a file's manifest |
| `GET /pool/v1/{pool}/files/{blob}/{n}` | one sealed chunk, `application/octet-stream` |
| `POST /pool/v1/{pool}/files/{blob}` | offer a file (the manifest), answered by `{want: [n]}` |
| `POST /pool/v1/{pool}/files/{blob}/{n}` | hand over a wanted chunk |

A day's hash is the SHA-256 of its event ids, sorted, each followed by `\n`. A log's hash is the SHA-256 of
`<day> <hash>\n` for its days in order.

## Spreading events

- **Gossip.** A seeder passes each new event it is pushed to 4 other seeders at random. A member who doesn't seed pushes
  theirs to 2, pool nodes first.
- **Anti-entropy.** A seeder compares summaries with one other seeder every 15 s, a member with theirs every 5 s, and
  pulls the days that differ. What the other side lacks, it asks for in `want` and is pushed. A lost push needs no queue.
- **Several at once.** A peer that doesn't seed shares the days it is missing among up to 3 seeders. A damaged or forged
  event fails its signature and is taken from someone else.
- **Catching up.** Each peer takes the days it lacks in an order of its own, so those catching up together hold different
  ones and can serve each other. A seeder with a channel it holds nothing of asks several seeders.
- **Bad data.** A seeder checks a chunk against the manifest before serving it, and drops and refetches one that fails.
- **Choosing.** Members go to pool nodes before members' Puddles, stay with one, and move when it stops answering.

## What is kept

A peer keeps only what an honest Puddle could have written:

- An admin event, if what it follows includes what made its sender a member (`member.join`, or `pool.create`), and, for a
  kind only an Auth Puddle may write, what made them one (`auth.add`, `founder.add`, `pool.create`). A `member.join` needs
  its inviter to have been one. This depends only on the events themselves, so every peer agrees. A kind a peer doesn't
  know needs membership only.
- A message or `redact`, if its sender was a member at its time. Otherwise it is set aside and may be offered again.

## What is passed on

Every admin event, and in each channel the messages of those who were members when they wrote them, less those taken
back. A banned member gets nothing more from anyone, and a deleted message goes no further. Nothing can take back what
a peer already holds.

## Files

A file has a random key of its own. It is cut into 256 KiB chunks, chunk `n` sealed as piece `n` of part 06's files
(status 0). The **manifest** is `{"size":<sealed bytes>,"chunks":["<SHA-256 of each sealed chunk>",..]}`, and the **blob
id** is the SHA-256 of the manifest's bytes. So anyone can keep and check a file without reading it. A file is at most
2 GiB sealed, a message carries at most 10.

The message lists them in the clear as `blobs: [{id, size}]`; name, type, size and key are in its sealed `files`:
`[{blob, key, name, mime, size}]`.

- **Who keeps what.** Auth Puddles and pool nodes fetch every file. An Auth Puddle can turn that off (with a node doing
  it, say). Everyone else fetches a file when they open it, and can choose to keep them all.
- **Fetching.** Chunks come from up to 3 seeders at once, each checked against the manifest.
- **A sender who doesn't seed** hands the file to a seeder (pool nodes first) once the message has reached it.
- **Serving.** A seeder serves and accepts only files of messages it passes on, so a deleted message's file goes no
  further, and peers drop their copy.

## Voice rooms

A **voice channel** is a `channel.create` with `"kind":"voice"` and `"voice"`, its choice of server. It takes messages
like any channel, so a build that doesn't know the field shows a text channel.

A **voice server** (a Lagoon carrying voice) forwards a room's media. It is listed by `voice.add`, not as a node: nobody
syncs from it for being listed there. `node` is its id (as a pool node's), `key` and `seal` its keys, `address` where it
is reached, and `location` an ISO 3166-2 code for a country (`AU`) or a country and state or region (`AU-WA`), or empty.
Who may add one follows the rule for adding a pool node. Its id may read the Pool's admin log, so it knows who is a
member; it need keep no messages or files.

| Choice | Servers it allows |
|---|---|
| `""` | every one listed |
| `AU` | those whose location is in that country |
| `AU-WA` | those with that location |
| a server id | that one |

**Meeting.** Nobody assigns a server. A member orders the allowed ones by the SHA-256 of `<channel>\n<server id>`, joins
the first that says someone is in the room, or else the first that answers. While in a room they look again about every
10 s, move to an earlier one that has people, and move if theirs is no longer allowed. A room is on one server.

**Routes**, signed and sealed like the others. The server answers `404` to anyone it doesn't admit (not a member, not a
voice channel, or a channel whose choice doesn't allow it), and lets go of someone who no longer is admitted.

| Route under `/pool/v1/{pool}/voice/` | Body | Answer |
|---|---|---|
| `who` | `{channel}` | `{here: [{member, slot, muted, deafened, camera, screen}]}`, flags `0` or `1` |
| `join` | `{channel, sdp, udp}` | `{session, sdp, udp, slot}`, or `409 {"error":"full"}` |
| `state` | `{session, muted?, deafened?, camera?, screen?}` | `204` |
| `watch` | `{session, tracks: {v1: member, "<member>/screen" or null, ..}}` | `204` |
| `leave` | `{session}` | `204` |

The connection is the one a Pond's voice channel uses ([Voice channels](/wiki/pond/design/voice/)): an Opus track, H.264
`video` and `screen` tracks, `v1` to `v16` for those watched, and a `frames` data channel carrying every other voice.

**Sealed frames.** Every Opus frame and every H.264 access unit is sealed before it is sent, in the manner of SFrame
([RFC 9605](https://www.rfc-editor.org/rfc/rfc9605)):

    ciphertext || tag (16) || counter (4, big-endian) || salt (8) || kid (8)

- `kid` is the first 8 bytes of the Pool key's id (HKDF-SHA256 of the key, info `puddle-pool-key-id`).
- The frame key is HKDF-SHA256 of the Pool key with info `puddle-pool-voice-v1`, then salt
  `<pool>\n<channel>\n<sender id>\n<salt in hex>`, as the library's `pp_hkdf_sha256` takes them.
- ChaCha20-Poly1305; the nonce is 8 zero bytes and the counter; the additional data is one byte: `a` voice, `c`
  camera, `s` screen. A sender draws a new salt for every connection, and the counter never repeats under it.
- A voice frame goes as it is sealed. A sealed video unit goes as one H.264 unit: `00 00 00 01`, then `65` if a decoder
  can start there and `61` if not, the sealed bytes with emulation prevention, and `80`.

The server sees who is in a room, when, how much they send and their addresses.

A listener MUST open a frame only under the Pool's current key, or the one before it for up to 15 s after it moves on,
and MUST NOT play a counter twice for the same sender, salt and kind. It keeps a window of recent counters (4096) and
drops anything older. A frame it never heard, from an earlier session under the same key, can still be played to it.

## Not yet

- Nothing yet needs a founder's signature but `founder.add`, and founders don't sign a statement of the Pool's current
  state: a peer that is shown only part of the log can't tell that it is behind.
- Profiles; a room over two voice servers; who may speak in a Pool's room; roles and permissions; partial history and a disk cap; rate limits; a Levee that seeds by
  itself (a Puddle behind a Levee can seed: see the Levee design); upgrades between versions.
- No forward secrecy within a key: whoever gets a Pool key reads all it covers, and everything older.
- A key changes only once an Auth Puddle is online after a removal. Until then messages use the old one, which the removed
  member holds (though no seeder will serve them).
- If an Auth Puddle's new key is undone by a removal, messages already written under it can be read only by those it
  reached.
