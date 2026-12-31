---
title: Reference
nav_order: 30
---

*Moved here from the `ezp2p/levee` README on 2026-11-25.* Setting one up is in
[Installation](/wiki/levee/installation/) and [Binding a Levee](/wiki/levee/binding/).

## What a Levee does

The public side of one Puddle. Your Puddle connects **out** to its Levee and needs no open ports; everyone else reaches
your Puddle at the Levee's address:

- **Friends, phones and new contacts** reach your Puddle at the Levee's address, which stays the same when your home
  network changes.
- **While your Puddle is on**, what they send passes straight through.
- **While it is off**, what they send that needs no answer (messages, profiles, address changes, friend requests) waits at
  the Levee and is handed over when your Puddle comes back. The sender is told it arrived (a custody receipt the Levee signs).
  What waits longer than `spool.keep_days` (or is still there when your Puddle leaves) is given up, and both ends are
  told: the sender, so it counts as not delivered and can be sent again once you are back; your Puddle, so it can tell
  you something from that friend expired.
- **What your Puddle sends** goes out through the Levee too, so nobody you talk to learns your home address.
- **Files you send** wait at the Levee, encrypted under keys it never sees, until each friend has fetched them; then they
  are deleted. A friend who asks again later asks your Puddle, which puts the file there again.
- **Calls** go through the Levee's relay (a small TURN server), since nothing can reach your Puddle by UDP either.

**Your chats stay on your Puddle.** Everything the Levee carries is sealed end to end, or encrypted under a key it doesn't
have, and it signs nothing in your name. It does see what any carrier sees: who talks to your Puddle, when and how much.
Run it yourself, or have someone you trust run it.

A Puddle relays through one Levee, and a Levee relays for one Puddle. It can also [seed Pools, carry voice and keep
backups](/wiki/levee/pools/). It is a headless daemon with a config file and a data folder: no database, no app.

## The protocol

A Levee speaks the [Puddle Protocol](/wiki/protocol/) (its code is `libs/` in `ezp2p/puddle`):
[part 06](/wiki/protocol/levee/) is the Levee's own and [part 14](/wiki/protocol/lagoon/) covers seeding, voice and
backups. It uses the protocol's library, **libpuddle-proto** (`libs/proto`), as Puddle and Pond do.

## levee.yaml

| Setting | Default | |
|---|---|---|
| `listen`, `port` | `0.0.0.0`, `8443` | where leveed takes HTTPS |
| `address` | (required) | how others reach your Puddle, `host[:port]`; what its links say |
| `data_dir` | (required) | the Levee's key, certificate and everything it keeps |
| `join_token` | made at random | the key of the first join link, if you want to choose it: 26 characters of a-z and 2-7 |
| `join_expiry_hours` | 24 | how long a link made after the first Puddle joined stays good |
| `threads` | 2 | |
| `spool.max_mb`, `spool.keep_days` | 1024, 30 | what waits for your Puddle while it is off; the oldest goes first, and what is given up on is said to the sender and your Puddle. `keep_days` may be a fraction (`0.5`: twelve hours) |
| `files.max_mb`, `files.total_mb`, `files.keep_days` | 100, 4096, 30 | files left for friends |
| `trusted_proxies` | none | reverse proxies in front (`[127.0.0.1, 172.16.0.0/12]`): a request from one is taken to come from the address its `X-Forwarded-For` names |
| `roles` | `[relay]` | what it may do: `relay`, `seed`, `voice`, `store` (each also set by `LEVEE_ROLE_RELAY`, `_SEED`, `_VOICE` or `_STORE`: `1` on, `0` off) |
| `voice_port` | 3479 | voice channels (UDP), with `voice` |
| `location` | none | where a voice server says it is: a country or state code (`AU-QLD`) |
| `store.keep` | 3 | backups kept from each device, with `store` |
| `snapshots` | none | a `.tar` of what is kept, to a folder (`dir`), S3 (`s3`) or both, `every_hours` (24), the newest `keep` (7; 0: all); [Snapshots](/wiki/levee/pools/#snapshots) |
| `turn.port`, `turn.relay_ports`, `turn.public_ip` | 3478, `49160-49199`, the address's host | the relay for calls (UDP); `turn: false` turns it off |

## leveectl

| | |
|---|---|
| `leveectl init` | make the key and certificate; says the Levee's id |
| `leveectl join` | a link for your Puddle to join with (good once). The first doesn't expire; later ones do |
| `leveectl join --replace` | the same, when another Puddle is joined: the one that joins with it replaces it, and everything kept for the old one goes |
| `leveectl link` | a link for Settings → Levee, offering everything its roles allow (good once) |
| `leveectl release` | forget the owner of its Pools and backups, deleting them |
| `leveectl status` | what it offers, who is joined, how much waits |
| `leveectl snapshot` | take a snapshot now, where `snapshots` says |

## The data folder

Plain files, nothing else: `levee.key` (keep it: a new key is a new Levee, and your friends would no longer believe its
custody receipts until your Puddle tells them; it can be kept wrapped, below), `cert.pem`/`key.pem`, `join.json`, `peers.json` (your friends' public keys,
so strangers get nowhere, and where they are and which Levee answers for them, so they can be told what was given up on),
`spool/`, `undelivered.json` (notices owed to senders, and what your Puddle is to be told), `next_n` (item numbers only
grow, across restarts too) and `files/`.

### The key at rest

`levee.key` is a line of hex: whoever copies the data folder has the Levee. You can keep it **wrapped** instead
([ezp2p/levee#18](https://github.com/ezp2p/levee/issues/18)), the way a Puddle keeps its history key
([Storage at rest](/wiki/protocol/storage/#ways-of-unlocking)), for a **container secret**, a **passphrase**, or both:

    leveectl key wrap --secret-file /run/secrets/levee_unlock    # and/or --passphrase
    leveectl key                                                 # wrapped or plain, and the Levee's id
    leveectl key unwrap                                          # a plain line again

The key stays the same, so the Levee does too. Wrapped, `levee.key` holds the Levee's id and, for each way in, a salt and
the seed sealed with ChaCha20-Poly1305 under the key that way gives (a secret: HKDF-SHA256 with the info
`puddle-unlock-secret-v1`; a passphrase: scrypt, log2 N = 17), with the aad `levee-key-wrap-v1\n<kind>\n<id>`. `leveed`
(and `leveectl`) then need what unlocks it: `unlock_secret_file:` in `levee.yaml`, or `LEVEE_UNLOCK_SECRET_FILE`, or
`LEVEE_UNLOCK_SECRET`, for a Levee that starts unattended; or, started in a terminal, the passphrase, typed. A secret is
at least 16 bytes. Keep it somewhere other than the volume's backups. With Docker, mount it as a secret
(`secrets:` in `compose.yaml`, `LEVEE_UNLOCK_SECRET_FILE: /run/secrets/levee_unlock`) and wrap once with
`docker compose exec levee leveectl key wrap --secret-file /run/secrets/levee_unlock`.

## Tests

In [`ezp2p/puddle`](https://github.com/ezp2p/puddle): `ctest --test-dir build -R levee`. `levee_node` covers seeding,
voice and backups with real Puddles.
