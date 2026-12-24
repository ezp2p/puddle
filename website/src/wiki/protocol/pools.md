---
title: "14. Pools: a community without a server"
nav_order: 17
---

**Status:** built in Puddle on its `dev-pools` branch ([ezp2p/puddle#52](https://github.com/ezp2p/puddle/issues/52)), not
released. It may still change. There are no test vectors yet ([ezp2p/protocol#6](https://github.com/ezp2p/protocol/issues/6)).

A **Pool** is a community (channels, members) that no one server holds. Its members' Puddles keep and sync it between
them, much as BitTorrent peers share a file.

## Who takes part

| | What it is | Its address |
|---|---|---|
| **Auth Puddle** | A member who administers the Pool. The creator is the first | only if it seeds |
| **Seeder** | A member who opted in: keeps the Pool's content, serves it and passes new events on | shown to members |
| **Member** | Anyone else in it. Calls out to seeders, is never called | never shown to other members |
| **Pool node** | A daemon that only seeds, so that members' own Puddles are spared | shown to members |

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
| `pool.create` | admin | `name`, `nonce`, `chain` | the creator |
| `member.join` | admin | `chain`, `invite`, `invite_sig` | the joiner |
| `member.keys` | admin | `chain` | a member, after rolling their keys |
| `member.leave` | admin | | that member |
| `seeder.on`, `seeder.off` | admin | `address` (on) | that member |
| `member.remove`, `member.ban`, `member.unban` | admin | `member` | an Auth Puddle |
| `auth.add`, `auth.remove` | admin | `member` | an Auth Puddle |
| `pool.rename` | admin | `name` | an Auth Puddle |
| `channel.create`, `channel.rename`, `channel.delete` | admin | `channel`, `name`, `nonce` (create) | an Auth Puddle |
| `node.add`, `node.remove` | admin | `node`, `key`, `seal`, `address` (add) | an Auth Puddle |
| `message` | channel | `body` (at most 16,000 bytes), `ref` | a member |
| `redact` | channel | `ref` | the message's author, or an Auth Puddle |

Keys come with the Pool: a member's chain (part 01) is in their `member.join`, so any peer can check any event without
asking anyone. An event signed by any key in its author's chain verifies.

## State

Everyone folds the admin log in (`ts`, `id`) order, and each event counts only if its sender could do it at that point.
The same events therefore give the same members, roles, channels and nodes everywhere. The last Auth Puddle can't leave,
be removed or step down.

A new event is stamped later than the newest admin event its author has seen, so a join sorts after the invite it used
whatever the two clocks say. A peer refuses an event stamped more than five minutes ahead.

## Invites and joining

An invite is a JSON object signed by an Auth Puddle over `puddle-pool-invite-v1\n` and its bytes:

    {"pool":..,"by":<id>,"ts":<ms>,"expires":<ms or 0>,"uses":<count or 0>,"nonce":..}

The link names one seeder, by address, signing key and sealing key (both base32):

    pool://<address>?pool=<id>&seed=<id>&key=<key>&k=<key>&invite=<base32 of "<sig>\n<invite>">

The joiner sends `{chain, event, sig}` with its `member.join` to `POST /pool/v1/<pool>/join`. **Any** seeder can admit
them: the Auth Puddle need not be online.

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

A day's hash is the SHA-256 of its event ids, sorted, each followed by `\n`. A log's hash is the SHA-256 of
`<day> <hash>\n` for its days in order.

## Spreading events

- **Gossip.** A seeder passes each new event it is pushed to 4 other seeders at random. A member who doesn't seed pushes
  theirs to 2, pool nodes first.
- **Anti-entropy.** A seeder compares summaries with one other seeder every 15 s, a member with theirs every 5 s, and
  pulls the days that differ. What the other side lacks, it asks for in `want` and is pushed. A lost push needs no queue.
- **Several at once.** A peer that doesn't seed shares the days it is missing among up to 3 seeders. A damaged or forged
  event fails its signature and is taken from someone else.
- **Choosing.** Members go to pool nodes before members' Puddles, stay with one, and move when it stops answering.

## What is passed on

Every admin event, and in each channel the messages of those who were members when they wrote them, less those taken
back. A banned member gets nothing more from anyone, and a deleted message goes no further. Nothing can take back what
a peer already holds.

## Not yet

- **Content is not encrypted end to end.** Sealing protects it on the wire, but every seeder, pool nodes included, can
  read it ([ezp2p/puddle#41](https://github.com/ezp2p/puddle/issues/41)).
- **Backdating.** A removed Auth Puddle still holds its key, and can sign an admin event stamped before its removal.
- Files, pictures and profiles; voice; roles and permissions; partial history and a disk cap; rate limits; seeding from
  behind a Levee; upgrades between versions.
