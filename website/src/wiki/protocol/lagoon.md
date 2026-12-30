---
title: "14. Lagoon: a seed node and the Puddle that runs it"
nav_order: 18
---

**Status:** built in [`ezp2p/lagoon`](https://github.com/ezp2p/lagoon)'s `dev` branch; Puddle's side is being built
([ezp2p/puddle#221](https://github.com/ezp2p/puddle/issues/221)). Not released, and it may still change. No test vectors
yet.

A **Lagoon** is a [pool node](/wiki/protocol/pools/) that one Puddle, its **owner**, looks after. Towards a Pool's members
it is a pool node and nothing more: it answers `/pool/v1/`, holds no Pool key, and counts only in Pools where it has been
listed. This part is what it says with its owner, under `/lagoon/v1/`.

## The node's keys

Its signing key is an Ed25519 key of its own, with no chain. Its id is the pool node id of that key (part 13, "Ids"). It
has a sealing key too. `node.add` names all of them, with its address.

## Requests

Every request is signed (part 02), with the owner's user id as sender and the node's id as recipient, and sealed to the
node's sealing key (part 09). Every answer is sealed back and carries the node's receipt. A request that isn't the
owner's (but for `claim`) is answered `404`, as an unknown path.

## Registering

The node gives its operator a link, to paste into their Puddle:

    lagoon://<host[:port]>?id=<node id>&key=<signing key, base32>&seal=<sealing key, base32>&code=<32 hex>

No port means 443, the default. Puddle also takes the link with `lagoon://` left off. The code works once, and a new link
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
| `POST /lagoon/v1/release` | the owner gives it up: every Pool is deleted, and it has no owner |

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

## Behind a Levee

A node calls a seeder that is behind a Levee like any member does: the seeder's Puddle names its Pools' nodes to the
Levee, with their keys (part 06), and the Levee lets them in for `/pool/v1/`.

## Not yet

- A disk limit, and telling the Pool's Auth Puddles when it is reached.
- Several owners.
