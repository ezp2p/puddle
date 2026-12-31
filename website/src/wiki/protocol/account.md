---
title: "12. The account log: what an owner decided, as events"
nav_order: 13
---

**Status:** specified and built into Puddle as its own storage
([ezp2p/puddle#138](https://github.com/ezp2p/puddle/issues/138), `core/account.h`). It isn't on the wire yet: devices
don't sync it until a person has more than one ([decisions](/wiki/decisions/architecture/#state-becomes-a-log-too)), so it
has no test vectors yet. Those come with the first sync, and a change to anything below then changes a vector.

## Why this is in the protocol

What an owner has decided and learned that isn't a chat (friends, blocks, invites, settings, read markers, devices) used
to be files rewritten whole. That works while one Puddle is the only device. With several devices, two that change things
while apart can't merge two files without losing one side's change. So it is a log, like a chat: each change is one
event, every device keeps the same events, and each works out the same state by replaying them by one rule. Devices built
apart must apply that rule the same way, so it is written down here.

## Records

The state is a set of **records**. Each is named by a **kind** (lowercase letters and `-`, up to 32) and a **key** in it
(1 to 256 bytes), and each is a JSON object of **fields**.

| Kind | Key | Fields | What it is |
|---|---|---|---|
| `stream` | user id | the stream record: `state`, `chain`, `addresses`, `note`, ... | a friend, or someone asking to be one ([Streams](/wiki/protocol/streams/)) |
| `person` | user id | `profiles`, `first_seen` | the profiles their Puddle sent, one per place we share |
| `block` | user id | `ts` | someone blocked, and since when |
| `invite` | token | `created`, `expires`, `uses` | an invite link; `uses` is how many people it lets in |
| `setting` | `access-policy` | `value`: `manual`, `open` or `closed` | who may ask for a stream |
| `read` | conversation id | `at` (raised), `chat`, `kind` | when the owner last read a conversation |
| `stream-read` | user id | `at` (raised) | the same, for a stream |
| `place` | `dm:<user id>`, `group:<group id>`, `pond:<pond id>` | `profile` | which of the owner's profiles that place sees |
| `device` | device id | `name`, `key`, `state`, `created` | a paired phone ([Devices](/wiki/protocol/devices/)) |
| `profile` | profile id | `yaml`, `media` | one of the owner's profiles, for their other devices ([Own devices](/wiki/protocol/own-devices/)) |
| `pond` | Pond id | `address`, `key`, `seal_key`, `unlock`, `unlock_kid` | a Pond the owner is in, likewise |
| `pool` | Pool id | `seeders`, `keys`, `keep` | a Pool the owner is in, likewise |
| `left` | `<kind>:<key>` | `gone` | a profile deleted, or a Pond or Pool left |
| `puddle` | device id | `history` | one of the owner's own Puddles |
| `call` | call id | `user`, `group`, `direction`, `reason`, `created`, `answered`, `ended` | an ended call, for the history |

A program MUST keep records of kinds it doesn't know, so an older device doesn't lose what a newer one added. Fields are
another matter: Puddle writes a record whole (below), so one that doesn't know a field takes it away when it next changes
that record. Adding a field to a kind is therefore a change to this part, made with a new `v`.

**Not in the log**, because they belong to one device: the owner token and login sessions, what is waiting to be sent
(the outbox), files being fetched, the Levee a Puddle sits behind, the signed address record it last sent, Pond DMs, and
conversation summaries (worked out from the chats).

## Events

Each change is one event, a compact JSON object:

    {"v":1,"op":"set","kind":"stream","key":"<user id>","ts":1764500000000,"n":"9f2c41a07b3e","set":{"note":"met at the meetup"},"unset":["error"]}

| Member | |
|---|---|
| `v` | 1 |
| `op` | `set`, `raise`, `drop` or `use` |
| `kind`, `key` | the record it changes |
| `ts` | when it was made, UTC ms. A device MUST make each event later than every event it has applied (one ms after the latest, if its clock is behind) |
| `n` | 12 hex digits at random, so that two events alike made in the same ms are still two. Left out only by an import (below) |
| `set` | `set` and `raise`: fields and their values |
| `unset` | `set`: names of fields it takes away |

Its **id** is the SHA-256 of its exact bytes, in lowercase hex, as for a chat event. It is **signed** by the identity, as
other signed texts are ([Signatures](/wiki/protocol/signatures/)), under the domain `puddle-account-v1\n`. Once devices
have keys of their own, a paired device may sign too. A Puddle builds events in the member order above.

## Replay

The state is what applying every event **in order of (`ts`, `id`)** gives, starting from no records. The same event twice
(the same id) is applied once. So the same events give the same state on every device, in whatever order they arrived.

- `set`: the record is there from now on. Each field in `set` takes its value; each in `unset` is taken away. Fields
  not named are left as they are.
- `raise`: each field in `set` takes its value if it is a whole number greater than the one held, or none is held.
  Read markers are raised, so they never go back.
- `drop`: the record goes, fields, uses and all. A later `set` makes it again, from nothing.
- `use`: if the record is there and has a `uses` field, and fewer uses have been taken than it says, one more is taken.
  Otherwise nothing happens: that use was refused.

It follows that of two changes to one field, the later wins; of two changes to different fields of one record, both
stay; and of uses, the first ones win. Two devices that each let someone in with a single-use invite while apart find,
once they sync, that only the earlier use counted. The later device then knows that the person it let in came through a
use that was refused. What it does about that is up to the program.

A program that keeps a record as one JSON object writes it whole: only the fields that differ go in a `set`, and those it
no longer has go in `unset`. Writing it back unchanged adds nothing to the log.

## Kept as

Like a chat log ([Storage at rest](/wiki/protocol/storage/)): one file per UTC day of the events' `ts`,
`account/<YYYY-MM-DD>.jsonl`, one line per event:

    {"id":"<hex>","rts":<when it was kept>,"event":{...},"sig":"<key id>:<signature>"}

encrypted with the history key like every other log. The folder name says nothing about whose account it is: a data
folder holds one.

**Import.** Bringing over what was kept before the account log (a Puddle's `state/` files) makes a `set` of each record's
fields with no `n`, at one `ts` for the whole import, so importing the same record twice makes the same event, applied
once. Puddle's upgrade does this ([Storage](/wiki/puddle/design/storage/#format-versions)).

## Still open

- **Compaction.** The log only grows. A snapshot of the state at a point, signed, with the events before it dropped, is
  the obvious next step once logs get long. Not needed yet.
- **Sync.** How two devices exchange events (batches by day, as a Nimbus stores chats) comes with the second device.
