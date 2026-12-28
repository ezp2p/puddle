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

1. On a device that runs behind a Levee, the owner asks for a pairing link (Settings, "Add a device"; `puddled --pair`):
   the link of [part 04](/wiki/protocol/devices/), plus `&d=<that device's id>`. It is shown as a QR code too.
2. The new device sends `POST /device/v1/pair` as a phone client does, with a key made for this. Both show the same
   six-digit check code.
3. The owner compares them and allows it **as one of their own**. It is not let into the owner API.
4. The new device sees `"own": true` in `GET /device/v1/status` and fetches the identity with
   `POST /device/v1/identity`: `{"keys", "chain"}`, sealed to the request. The keys are the daily signing and encryption
   keys; the recovery phrase and the roll key are never sent. It is then off the list.
5. It copies everything it is going to keep from that device, and saves the same Levee join as its own. Profiles,
   Ponds and Pools follow in the next pulls.

`puddled --pair` asks, once the codes match, whether the device is one of the owner's own or only uses this Puddle;
`puddled --accept-own DIGITS` answers the first without a terminal.

While it pairs, the new device sends `X-Puddle-To-Device: <d>`, and a Levee with several devices attached hands its
`/device/v1/` requests to that one.

Without any device to hand: restore from the recovery phrase and a copy of the chain, then
`puddled --link-device ADDRESS`, where ADDRESS is the Levee's.

Not built: scanning the QR code in the app. The link is pasted.

## Requests

All are signed by the identity **for itself** (sender and recipient are the person's own id, part 02) and sealed to
its own key (part 09). Anyone else gets `404`. Each carries `X-Puddle-Device: <device id>`, 16 hex digits made once per
device and never copied.

    POST /stream/v1/own/index  {"device": "<id>", "history": <days, 0 = all>, "since": "YYYY-MM-DD or empty"}

    200 {"device": "<id>", "history": 0,
         "levee": {"address", "id", "key", "seal", "turn_port", "turn_user", "turn_pass"},
         "account": [{"day": "YYYY-MM-DD", "hash": "<hex>"}],
         "chats": [{"chat": "<id>", "day": "YYYY-MM-DD", "hash": "<hex>"}],
         "groups": [{"id": "<group id>", "hash": "<hex>"}],
         "pools": [{"id": "<pool id>", "log": "<log id>", "day": <days since 1970>, "hash": "<hex>"}]}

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

## Profiles, Ponds and Pools

These are kept as files of their own, so each also has a record in the [account log](/wiki/protocol/account/), which is
copied as above. A device writes its records before it answers an index or takes another's.

| Kind | Key | Fields | What a device does with it |
|---|---|---|---|
| `profile` | profile id | `yaml` (the profile's file), `media` (its pictures' hashes) | fetches the pictures, then keeps the file |
| `pond` | Pond id | `address`, `key`, `seal_key`, `unlock`, `unlock_kid` | asks the Pond for `/pond/v1/info` and follows it |
| `pool` | Pool id | `seeders`, `keys`, `keep` | holds the Pool; keys and seeders are only added to |
| `left` | `<kind>:<key>` | `gone` | deletes that profile, or leaves that Pond or Pool |

Only a `left` record takes anything away; a thing merely missing on one device is copied back to it. A device notes,
for itself, what it and the log last agreed on for each one, to tell a change made here from one made elsewhere. A
new device's starting profile, if the others have none by that id, is dropped rather than shared.

    POST /stream/v1/own/media       {"hash": "<hex>", "offset": 0}  -> up to 512 KiB of the picture, from there
    POST /stream/v1/own/pool/events {"id", "log", "day", "offset"} -> {"events": [{"event": {...}, "sig"}], "next": 0}
    POST /stream/v1/own/pool/files  {"id"}                         -> {"files": ["<blob id>"]}
    POST /stream/v1/own/pool/file   {"id", "blob"}                 -> the file's manifest
    POST /stream/v1/own/pool/file   {"id", "blob", "chunk": 0}     -> the chunk's bytes

A Pool's events and files are copied this way as well as from its seeders, because the other device may be the only
one. The files share the 64 chunks a pull.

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

- Direct messages through a Pond are not copied.
- A Pool this person seeds is reached at the one address the Pool lists for them.
- Old days are not yet removed from a device that keeps only *n* days; it just copies no older ones.
- Rolling the keys on one device does not reach the others.
- Removing a device means rolling the keys and restoring the devices that stay.
- Calls ring on one device only.
