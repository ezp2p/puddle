---
title: "Upgrades"
nav_order: 16
---

Nobody has to recreate a Pool or a Pond to update. Every release, each dev build included, opens what the one before it
wrote, and keeps working in the same Pools and Ponds as people who haven't updated yet.

## Rules

- A change of format comes with a way up from every earlier version, and a row in the table below, in the same change.
- Signed records (events, identity chains) are never rewritten. New code reads old ones.
- A Pool event of a kind a build doesn't know is kept, passed on and followed, and changes nothing there. So someone on an
  older build keeps up with the Pool, and sees what the new kind did once they update.
- A build that finds a record from a newer one leaves it alone.

## Where each format is kept

| What | Version | How it moves up |
|---|---|---|
| The data folder | `schema.json` (see [storage](/wiki/puddle/design/storage/), "Format versions") | `storage/migrate.cpp`, at start, after a backup |
| A Pool's record | `v` in the record (`pool/peer.cpp`) | read as it is; fixtures in `tests/fixtures/pools` prove it |
| Pool events and routes | [protocol/pools](/wiki/protocol/pools/) | only added to |
| A Pond's database | `schema_version` | `migrate` in Pond's `db.cpp`, when `pondd` starts |

## Changes

| Since | What changed | Moving up |
|---|---|---|
| 2026-12-28 (Puddle, Pools) | Pool records say `v: 1`; unknown event kinds are kept | Records without `v` are 1. Nothing to do. |
| 2026-12-28 (Puddle, Pools) | `member.sealed`, and `member.keys` with `strict: 1` | Key changes made before this keep accepting the old keys, as they did. |
| 2026-12-28 (Puddle, own devices) | New account records `profile`, `pond`, `pool`, `left`; new records under `state/mirrored/` | Written from what is already there, the first time two devices talk. Older builds keep the records and ignore them. |

This starts with the first build that has a Pool window. Pools made with the test builds before it, which had no window,
are not covered.
