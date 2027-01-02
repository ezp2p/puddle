---
title: "14. Levee nodes: seeding, voice and backups"
nav_order: 18
---

**Status:** built into Levee (`apps/levee` in [`ezp2p/puddle`](https://github.com/ezp2p/puddle)). Not released, and it may
still change. No test vectors yet. The routes and the `lagoon://` link keep the name of the program this came from.

A Levee with the `seed` or `voice` role is a [pool node](/wiki/protocol/pools/) that one Puddle, its **owner**, looks
after; with `store` it keeps that owner's backups and a copy of their history. Towards a Pool's members it is a pool node and nothing more: it answers
`/pool/v1/`, holds no Pool key, and counts only in Pools where it has been listed. This part is what it says with its
owner, under `/lagoon/v1/`.

## The node's keys

Its signing key is an Ed25519 key of its own, with no chain. Its id is the pool node id of that key (part 13, "Ids"). It
has a sealing key too. `node.add` names all of them, with its address.

## Requests

Every request is signed (part 02), with the owner's user id as sender and the node's id as recipient, and sealed to the
node's sealing key (part 09). Every answer is sealed back and carries the node's receipt. A request that isn't the
owner's (but for `claim`) is answered `404`, as an unknown path.

## Registering

The Levee gives its operator a link, to paste into their Puddle. With the roles for it, one link also joins the relay
(part 06):

    levee://<host[:port]>?id=..&k=..&token=..&node=<node id>&key=<signing key, base32>&seal=<sealing key, base32>&code=<32 hex>

A link without `id`, `k` and `token` offers no relay. Puddle also takes a Lagoon's old link,
`lagoon://<host>?id=<node id>&key=..&seal=..&code=..`.

No port means 443, the default. The scheme may be left off. The code works once, and a new link
ends the one before.

`POST /lagoon/v1/claim` with `{chain, code}` makes the sender the owner: the chain is theirs and proves the signature.
A node has one owner. The owner, having changed keys, sends `claim` again with the longer chain and no code: it is
accepted only if it starts with the chain the node holds.

## Routes

| Route | What it does |
|---|---|
| `POST /lagoon/v1/claim` | become the owner, or show a longer chain |
| `GET /lagoon/v1/status` | what it is, and what it holds |
| `POST /lagoon/v1/pools/add` | hold a Pool |
| `POST /lagoon/v1/pools/remove` | `{pool}`: stop holding it, and delete what was kept |
| `POST /lagoon/v1/release` | the owner gives it up: every Pool and backup is deleted, and it has no owner |
| `POST /lagoon/v1/relay` | with the `relay` role, a join link for the owner |
| `POST /lagoon/v1/backups/put?name=&at=&total=` | a piece of a backup, in order, at most 512 KiB; `409 {have}` if out of order |
| `GET /lagoon/v1/backups` | `{backups: [{name, size}]}` |
| `GET /lagoon/v1/backups/get?name=&at=` | the next piece of one, at most 512 KiB |
| `POST /lagoon/v1/backups/delete` | `{name}` |
| `GET /lagoon/v1/recover/backups`, `.../recover/backups/get` | the same two, for a computer that has only the recovery phrase |
| `POST /lagoon/v1/copy/put?name=&at=&total=` | a piece of an object of the copy, in order, at most 512 KiB |
| `GET /lagoon/v1/copy?after=` | `{objects: [{name, size}], more}`: up to 1000, those after `after` |
| `GET /lagoon/v1/copy/get?name=&at=` | the next piece of one, at most 512 KiB |
| `POST /lagoon/v1/copy/delete` | `{names: [...]}`, or `{all: true}` |

`pools/add` is `{pool, seeder?, events?}`:

- `seeder` is `{id, address, sign, seal}` (keys in base64): whom to fetch the Pool from to begin with.
- `events` is `[{event, sig}]`, from the Pool's admin log. An owner whose Puddle the node can't call hands the admin
  log over here, so that the node knows the Pool's members and accepts what they push. It may be sent in several
  requests.

It answers `{taken}`, how many events were new. Sending it again is harmless.

Holding a Pool and being listed in it are two things: the owner also has `node.add` or `lagoon.add` written (part 06), so
that members call the node. A founder can always; other members only while the founders let them. It stops counting when
its owner leaves the Pool.

`status` is:

    {"id":..,"version":..,"address":..,"started":<ms>,
     "disk_used":<bytes>,"disk_free":<bytes>,"received":<bytes>,"sent":<bytes>,
     "pools":[{"pool":..,"listed":<bool>,"events":<n>,"files":<n>,"files_here":<n>,"bytes":<n>}]}

`received` and `sent` count request and answer bodies since it started. `listed` is whether the node has seen itself in
the Pool's `node.add`. A reader ignores fields it doesn't know.

## Backups

A backup's name is `<device>.<made, ms>.puddle`. The Puddle seals it with its recovery phrase before sending, and the
node keeps the newest few from each device. Recovery requests are signed with the signing key the phrase gives, which must
be the newest key of the owner's chain; the sender id is not checked, and attempts are rate-limited.

## The copy of the history

*Added 2026-12-31.* With `store`, a Levee also keeps a copy of its owner's history as it arrives, in objects it can't
read. A Levee that does says `"copy": true` in `status`; a Puddle puts nothing on one that doesn't.

**The key** is HKDF-SHA256 of the identity's encryption private key (no salt, info `puddle-copy-v1`), so every device of
the owner's has it and the recovery phrase gives it. Rolling the keys makes a new one: a Puddle that finds its key
changed deletes what it had put and puts it again.

**An object** answers one request of [part 13](/wiki/protocol/own-devices/), as another device of the owner's would. It is
a blob ([part 11](/wiki/protocol/storage/)) under the copy's key, holding one line of JSON,
`{"target": <route>, "body": <request body>, "day": "<YYYY-MM-DD or empty>"}`, and then the answer's bytes, all pages of
a day as one.

**Its name** is `<kind>.<lane>.<content>`: `kind` a letter, `lane` the first 32 characters of the
[tag](/wiki/protocol/storage/#tags) `copy-lane` of `target`, a newline and `body`, and `content` those of the tag
`copy-body` of the plaintext's SHA-256 in hex (`libs/vectors/copy.json`). A reader MUST refuse an object whose plaintext
doesn't give its name.

| Kind | Answers | |
|---|---|---|
| `a`, `c`, `p` | a day of the account log, of a chat, of a Pool's log (`own/events`, `own/pool/events`) | read on every catch-up |
| `g` | a group's record (`own/group`) | |
| `l`, `q` | the files there (`own/files`, `own/pool/files`); the writer's device id follows the body in the lane, so two devices' lists don't replace each other | |
| `m` | a slice of a profile picture (`own/media`) | fetched when needed |
| `f`, `k` | a file's size and hashes, and one chunk (`own/file`, `own/chunk`) | |
| `r` | a Pool file's manifest or chunk (`own/pool/file`) | |

A Levee only keeps, lists, hands back and deletes them.

**Putting.** A device puts an object when what it would answer has changed, then deletes the object it put in that lane
before. Two devices with the same day make the same name; where they differ, both objects are there until each has caught
up. A file's chunks are put before its manifest, and the files before the list.

**The window.** The owner may keep only the last *n* days. A device then puts no older day of a chat or Pool, nor files
that only older messages carry, and deletes those that fall out. The account log, group records and pictures are kept
whole.

**Taking.** A device lists the copy and, if there are objects of the first kinds it has not seen, reads them and pulls
from them as it would from another device: events join by their hash, the account log replays, group records merge.

## Behind a Levee

A node calls a seeder that is behind a Levee like any member does: the seeder's Puddle names its Pools' nodes to the
Levee, with their keys (part 06), and the Levee lets them in for `/pool/v1/`.

## Not yet

- A disk limit, and telling the Pool's Auth Puddles when it is reached.
- Several owners of one node.
