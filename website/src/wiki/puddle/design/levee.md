---
title: "Levee"
nav_order: 20
---

*Moved here from `ezp2p/puddle/docs/levee.md` on 2026-11-25.*

A **Levee** is the public side of one Puddle: a small daemon (`apps/levee`) its owner runs on a server with a public
address, usually behind a reverse proxy. The Puddle connects **out** to it and needs no open ports. The wire is the
protocol's part 06 ([`third_party/protocol/spec/06-levee.md`](/wiki/protocol/levee/)); this page is Puddle's side of it.

Built 2026-11-21. Decided with the owner:

| Question | Decision |
|---|---|
| Who runs it | One relaying Levee per Puddle, run by its owner, like an extension of the Puddle in a DMZ. It may know the owner's friends (their public keys), never their messages. |
| Joining | `leveectl join` on the Levee makes a `levee://` link, good once; the owner pastes it in Settings, "Levee". |
| Live or mailbox | Both: requests pass straight through while the Puddle is attached; the one-way ones are spooled while it is not, with a custody receipt to the sender. |
| What goes out | Everything, through the Levee: nobody the Puddle talks to learns its home address. |
| Strangers | The Levee knows the Puddle's friends and phones (`peers`, sealed to it) and refuses anyone else, except first contacts (a stream request, a phone pairing, joining a Pool by its link), which are rate-limited. Members of Pools the Puddle seeds are let in for the Pool routes only. |
| Files | Left at the Levee, sealed under a key only the message carries, until each friend has fetched them; then deleted. Asking again is answered by putting it there again. |
| Calls | Through a TURN relay on the Levee, in the first build. Its UDP ports are published directly, beside the proxy. |
| Pond voice | Through the relay too, by default, so Ponds don't learn the Puddle's address; the owner may send it straight to the Pond instead (shorter, but the Pond sees the address). |
| Storage | Plain files in the Levee's data folder; no database. |
| Certificate pinning | Gone with sealing (protocol part 09): who answers rests on signatures and sealing, and the Levee's TLS is transport only. *(2026-11-25)* |
| How long it holds things | Until the Puddle comes back, which gets everything pending, up to the operator's limits (1 GiB, 30 days). What it gives up on, it tells both ends: see "Given up" below. *(2026-11-25)* |
| Several Levees | One relays; a spare relay isn't worth the complexity *(2026-11-25)*. Any number may seed Pools, carry voice or keep backups *(2026-12-30, ezp2p/puddle#237)*. |
| Direct and Levee together | Always the Levee: friends dial only the newest address record, which names the Levee alone. *(2026-11-25)* |

These answer the seven open questions of the first draft (mailbox or tunnel, pinning, strangers, who runs it, how long,
several Levees, direct and Levee together); protocol part 06, "Settled with the owner", maps each to its section.

## In the app

Settings, "Levee": paste the link and Join. The section then says where friends reach the Puddle and whether it is
connected now, and offers to leave. A Puddle with no window (in Docker, say): `puddled --join-levee 'levee://…'`,
`puddled --levee` and `puddled --leave-levee`, which call the same API (`service/main.cpp`). The owner API: `GET /api/v1/levee`, `POST /api/v1/levee/join {link}`,
`POST /api/v1/levee/leave` (`api/openapi.yaml`, "Levee").

## What joining changes

- **The address.** `puddle_my_address` says the Levee's (`core/levee.h` keeps the join in `state/levee.json`): links,
  phone pairing links, the self sent with stream requests and answers, and the address record, which now also names the
  Levee (`levee: {id, key}`) so friends believe its custody receipts. Friends are told at once (`puddle_sync_resume`).
- **Coming in.** `service/levee.cpp` keeps the Puddle attached: it attaches, sends `peers` whenever they change, holds a
  request on the Levee's `inbox`, and runs each item through the router as if it had come directly, posting the answer
  back. A spooled request's clock is checked against when the Levee took it (`puddle_request.received_ms`).
- **Going out.** `http/client.cpp` sends every request to the Levee's `send` while joined, signed for the Levee on the
  outside (`X-Levee-Signature`); the receipt inside is checked as always. The Puddle's own requests to its Levee go
  direct (`opts.direct`).
- **Custody.** Sending to a friend behind a Levee: a `202` with that Levee's custody receipt (`X-Puddle-Custody`) counts as
  delivered. The friend's Levee is kept on their stream record (`levee_id`, `levee_key`), from their self or address record.
- **Files.** Each file in a message sent from behind a Levee gets a key (`files[].key`, in the signed event); the worker
  seals its hashes and chunks under it and leaves them at the Levee for the chat's members. A download asks the sender's
  Levee first when the file has a key (`puddle_levee_fetch`), and says `done` there when it is whole.
- **Calls.** With a relay, ICE uses only it (`iceTransportPolicy: relay`), so nothing shows the Puddle's own address, and
  offers and answers say `udp: 0`; a friend then adds no candidates of their own making.

## Pond voice

A Pond voice channel is a connection to the Pond, which forwards everyone's voice (the Pond's [docs/voice.md](/wiki/pond/design/voice/)). Behind a
Levee it goes through the relay like a call (`pc_config(cs, true)` in `federation/calls.cpp`): the Puddle offers only the
relay's address, and its join says `udp: 0`, since the request reaches the Pond from the Levee's address and the Pond would
otherwise add that as a candidate.

Settings, "Levee", has a switch for **Pond voice straight to the Pond** (`POST /api/v1/levee/settings
{pond_voice_direct}`, kept in `state/levee.json`): the connection then uses the calls port as without a Levee. It is a
shorter path and doesn't load the Levee, which carries everything the channel sends the owner, but the Pond sees the
Puddle's own address. It is off unless the owner turns it on, applies from the next channel joined, and leaving the Levee
forgets it. Only the owner changes it: the worker's saves keep it as it is.

Leaving: the Levee forgets the Puddle and everything it kept for it, and friends are told the Puddle's own address again
(or none, if it has no `advertise` and listens everywhere).

## Given up

*Decided 2026-11-25; built the same day.* A Levee keeps what waits for its Puddle for 30 days (the operator's
`spool.keep_days`), and forgets it all when the Puddle leaves. A request it gives up on had already been receipted to
its sender as delivered, so it says so (protocol part 06, "When the Levee gives up"):

- **The sender's Puddle** gets `POST /stream/v1/undelivered`, signed by the Levee that gave the custody receipt. Each
  message named turns from "waiting at their Levee" to **not delivered**, and the outbox does not retry it. Once the
  friend is seen again (any request from them, an answer from their Puddle itself, or a new address record), the chat
  offers, on each such message, **Resend** (the same event in a new request) or **Delete** (gone from the sender's own
  chat; in a group, where others have it, it only clears the mark for that friend). So failed messages don't linger.
  Address records, profiles and the like are not shown: they go again by themselves once the friend is back (the same
  body, signed anew; anything newer has gone since, and the older one is ignored there).
- **The receiving Puddle** gets one `dropped` item per request on `inbox` when it attaches, and tells its owner that
  something from that friend expired before they came back. It can't say what: the Levee held only sealed bytes.

For this, `peers` carries each friend's addresses and Levee (from their newest address record), so a Levee can reach a
sender, and take a notice from a friend's Levee.

How it is built:

- **Custody receipts are remembered.** When a friend's Levee takes something of ours (`http/client.cpp` checks the receipt),
  the outbox keeps the item, the Levee's id and key, the request's nonce and the body hash in `state/outbox_custody/`, for
  60 days (`core/outbox.h`, `puddle_outbox_custody_levee`). A notice counts only for exactly what that Levee took.
- **The notice** (`federation/inbound.cpp`, `/stream/v1/undelivered`) is signed by the Levee under its own id: sealing
  needs a sender and a nonce. The key it is checked with is the one from our custody receipts. Each item's `sig` is
  checked with libpuddle-proto's `pp_undelivered_verify`; a good one puts the item back in the outbox, failed and
  `given_up` (`puddle_outbox_undelivered`). Always `204`, so a Levee learns nothing from the answer.
- **Back again** is any request from them, or an answer of their own (not a custody receipt): `puddle_outbox_peer_back`.
  A message then shows `back` in its `delivery` (state `undelivered`), and the owner API has
  `POST .../messages/{id}/resend` and `.../forget` (`api/openapi.yaml`). Resend before they are back: `409 not_back`.
  The conversation's `retry` leaves these alone: they are the owner's, one by one.
- **`dropped`** items are kept in `state/levee-dropped.json` (the newest 200), shown in `GET /api/v1/levee` as `dropped`
  and in Settings, "Levee", until the owner clears them (`POST /api/v1/levee/dropped/clear`).

Levee's `tests/e2e_test.cpp` runs it end to end: a message from Bob given up on while Alice is away, Bob told, Alice
told, and the message sent again once she is back.

## Pools

A Puddle behind a Levee can be in a Pool, and seed one. The Levee stays blind: it holds no Pool key, passes the requests
on to the Puddle, and keeps nothing of the Pool's.

- **Going out** needs nothing of its own: Pool requests go through `send` like any other.
- **Coming in.** A Pool's members are mostly not the owner's friends. While the Puddle seeds a Pool, what it sends to
  `/levee/v1/peers` also has `"pool": [{id, chain}]`, its members. The Levee lets those in for `/pool/v1/...` and nothing
  else: no streams, files or call relay. `POST /pool/v1/{pool}/join` is a first contact. The Puddle sends the new list
  before it answers a join, since the newcomer's next request follows at once.
- **What the Levee learns:** the ids and public keys of the members of the Pools its Puddle seeds. Not the Pool, its
  name or anything said in it.
- **While the Puddle is off** nothing of a Pool is held for it: members get it from the other seeders, and it catches up
  when it is back.
- **Changes take up to 40 seconds** to reach the Levee (someone who joined through another seeder, or seeding just
  turned on), the length of one wait on the inbox. The other side just tries again.
- **Older versions:** an older Levee ignores `pool`, so a newer Puddle behind it can join and post but not seed until the
  Levee is updated.

Not yet: a Levee that seeds by itself (holding a blind copy, so a Pool stays available while its members are off), and
pool nodes calling a Puddle behind a Levee (they have keys, not chains).

## Tests

The Levee repository's `tests/e2e_test.cpp` runs a real `puddled` behind a real `leveed` and befriends another: joining,
talking both ways, a call through the relay, a message taken while the Puddle is away and handed over when it is back, one the
Levee gave up on (both sides told, and sent again), a file fetched from the Levee while its sender is off, a Pool seeded behind it and one joined from behind it, and leaving. Puddle's `ui_test` checks the Settings section, and `outbox_test` what is
remembered of a custody receipt and what a notice that the Levee gave up does.

## Not yet

- **Holding what goes out** for a friend who is away and has no Levee: the Puddle's outbox keeps trying, which needs it on.
- **Voice over HTTPS** for networks that block UDP.
- **Phones through the Levee** work like friends (their requests are signed and sealed to the Puddle), but a phone's own
  calls leg still offers its host candidates.
