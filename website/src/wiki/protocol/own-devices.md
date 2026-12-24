---
title: "13. Own devices: one person, several Puddles"
nav_order: 17
---

A person's devices are each a whole Puddle with the same identity. There is no master: a device pulls from another what
it lacks, and the logs' own rules make them agree. Built in Puddle and Levee, 2026-12-24.

## Rules

- Each device keeps the identity's keys, its own copy of the chats and account records, and encrypts them at rest under
  its own history key.
- A device keeps either **full history** or the last *n* days (`history:` in `puddle.yaml`; 7 is the suggested
  number). At least one device must keep everything.
- One device works without a Levee. **More than one needs a Levee**, which gives them one address and one inbox.
- A device that can't be reached from outside (a phone) needs a Levee even on its own.

## Adding a device

1. Bring the identity to the new device: the recovery phrase and a copy of the chain
   (`puddled --restore --from chain.jsonl`).
2. Link it to a device that is running behind the Levee: `puddled --link-device ADDRESS`, where ADDRESS is the Levee's.
   The new device copies everything it is going to keep, and then saves the other's Levee join as its own.

Comparing a code on both devices, so that nobody has to type the phrase again, is not built.

## Requests

All are signed by the identity **for itself** (sender and recipient are the person's own id, part 02) and sealed to
its own key (part 09). Anyone else gets `404`. Each carries `X-Puddle-Device: <device id>`, 16 hex digits made once per
device and never copied.

    POST /stream/v1/own/index  {"device": "<id>", "history": <days, 0 = all>, "since": "YYYY-MM-DD or empty"}

    200 {"device": "<id>", "history": 0,
         "levee": {"address", "id", "key", "seal", "turn_port", "turn_user", "turn_pass"},
         "account": [{"day": "YYYY-MM-DD", "hash": "<hex>"}],
         "chats": [{"chat": "<id>", "day": "YYYY-MM-DD", "hash": "<hex>"}],
         "groups": [{"id": "<group id>", "hash": "<hex>"}]}

`levee` is left out without one. `chats` starts at `since`.

    POST /stream/v1/own/events  {"chat": "<id, empty for the account log>", "day": "YYYY-MM-DD", "offset": 0}

    200 {"events": [{"sig": "<signature>", "event": {...}}], "next": 0}

`next` is the offset of the following page, or 0 at the end.

`chats` holds DMs and groups alike.

    POST /stream/v1/own/group  {"id": "<group id>"}              -> the group's record
    POST /stream/v1/own/files  {}                                -> {"files": ["<file id>"]}
    POST /stream/v1/own/file   {"id": "<file id>"}               -> {"size": n, "hashes": "<hex, run together>"}
    POST /stream/v1/own/chunk  {"id": "<file id>", "chunk": 0}   -> the chunk's bytes

A group record that differs is merged: for each member and vote the newer change wins (at the same moment, leaving
beats joining, which beats being invited), likewise the name, and where the owner stands comes from the record changed
last. Files that copied messages carry are fetched a chunk at a time, 64 chunks a pull, and checked against their id.

A device compares each day's hash with its own and fetches only the days that differ. Events are kept once by their
hash, and the account log replays in one order, so copying twice or from two sides changes nothing. A device pulls
about once a minute while it knows of another one.

## Through a Levee

A device sends these to the person's own Levee, which passes them to **another** attached device and never spools them
([Levee](/wiki/protocol/levee/), "Several devices").

## What a Levee sees

Every request and answer is sealed to the person's own key. The Levee needs to decrypt nothing: the devices
compare the hashes themselves.

## Not yet

- Ponds, profiles and pictures are not copied; DMs, groups, their files and account records are.
- Old days are not yet removed from a device that keeps only *n* days; it just copies no older ones.
- Removing a device means rolling the keys and restoring the devices that stay.
- Calls ring on one device only.
