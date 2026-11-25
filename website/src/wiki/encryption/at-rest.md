---
title: Encryption at rest
nav_order: 30
---

**Status: being discussed, nothing decided.** This page is the starting point for
[ezp2p/puddle#42](https://github.com/ezp2p/puddle/issues/42). What's decided moves to
[Decisions](/wiki/decisions/) and the build plan to Puddle's design pages.

[End to end encryption](/wiki/encryption/end-to-end/) protects a message on its way. Once it arrives, a Puddle opens it
and keeps it as plain text in its data folder. Encryption at rest is about that folder: making what's on disk useless
to someone who has the disk but not the running Puddle.

## What's on disk today

All of it unencrypted, protected by file permissions (`0600` where it matters) and whatever disk encryption the
computer has ([Storage](/wiki/puddle/design/storage/#layout)).

| What | Where | If someone copies it |
|---|---|---|
| **Daily keys** (signing, encryption) | `identity/keys` | They **are** you: they can sign as you, open what friends seal to you, and read every letter, until you roll your keys. The worst thing to lose. |
| Chats | `chats/<chat>/<day>.jsonl` | Every message, edit and group event, with who and when |
| Files | `files/`, `media/` | Every photo, video and file sent or received; profile pictures |
| Friends | `state/streams/`, `state/people/` | Who your friends are, their addresses, notes, profiles |
| Conversations, blocks, invites | `state/` | Summaries, read markers, who you blocked, live invite tokens |
| Owner token | `state/owner-token` | Full control of the Puddle **while it runs**, from that machine |
| TLS certificate | beside `puddle.yaml` | Nothing that matters ([TLS](/wiki/encryption/tls/)) |
| Key chain | `identity/chain.jsonl` | Nothing: it's public |

Already encrypted: **backups** (`puddled --backup`) are sealed to the Puddle's own encryption key, so only the
recovery phrase opens them ([Backups](/wiki/puddle/design/backup/)). The **recovery phrase** is never stored. The
**phone** stores no chats. A **Levee** spools only sealed requests.

## What it would protect against, and what not

Encryption at rest helps only when someone gets the data **without** the key that unlocks it. So the question is where
that key lives.

| Situation | Helped? |
|---|---|
| Laptop lost or stolen while off, **no** full-disk encryption | **Yes** |
| Laptop lost or stolen while off, **with** FileVault, BitLocker or LUKS | Hardly: the disk is already encrypted |
| Puddle on a VPS or in Kubernetes: the provider's snapshots, a volume backup, a disk reused after you leave | **Yes**, if the key isn't stored on the same volume |
| The data folder copied by a sync tool, an old backup script, or by hand to a USB stick | **Yes** |
| Another account on the same computer | Mostly not: `0600` already stops it; an administrator can read memory anyway |
| Malware running as you, while the Puddle runs | **No**: it can ask the keychain, read memory, or use the owner token |
| A bug in the Puddle that leaks files to the network | **No**: the running Puddle holds the key ([Hardening](/wiki/puddle/design/hardening/)) |
| A friend keeping what you sent them | **No**: their Puddle keeps its own copy |

So: real value for **Puddles on servers** and machines **without disk encryption**, and for **the key file** everywhere.
Little for a desktop that already has disk encryption.

## Where the key could come from

This is the hard part. Whatever the scheme, something must unlock the data each time `puddled` starts.

| Source | How it unlocks | Good | Bad |
|---|---|---|---|
| **Recovery phrase** | typed at every start | Nothing new to remember or lose | The phrase is meant to be written down once and kept away; typing it daily exposes the master secret (it can roll the keys). It changes at every roll. A headless Puddle can't start alone. |
| **Passphrase** | typed at every start; Argon2id makes the key | Works everywhere, the same way; key never on disk | A Puddle on a server stops after every reboot until someone types it. A forgotten passphrase needs the phrase (below). People pick weak ones. |
| **OS keychain** | the Puddle asks the macOS Keychain, Windows (DPAPI / Credential Manager) or Linux Secret Service at start | Invisible: nothing to type; tied to the user's login | Not there on headless servers and in Docker. Linux Secret Service is often missing or locked without a desktop session. Anything running as the user can usually ask it too. |
| **Hardware** (TPM, Secure Enclave, `systemd-creds` sealed to the TPM) | the chip releases the key to this machine | Disk alone is useless; nothing to type | Platform-specific code for each; a new motherboard or a firmware update can lock you out; rarely available in VPSes and containers. |
| **A secret given to the container** (a Docker or Kubernetes secret, an environment variable, a key file mounted from elsewhere, a cloud KMS) | read at start | Fits how servers are already run; unattended | Only helps if the secret is stored apart from the data volume; easy to get wrong (secret in the same snapshot). |
| **None: rely on disk encryption** | | Nothing to build; no new way to lose data | Doesn't help on servers or machines without disk encryption; the key file stays plain everywhere. |

These aren't exclusive. The usual answer is to allow several (below).

## A shape it could take

Not a proposal yet; a sketch so the pros and cons below have something to point at.

**Envelope encryption.** A random **data key** encrypts the folder. The data key is never stored in the clear; it's
stored *wrapped* (encrypted) once for each way of unlocking:

```
                 ┌─ wrapped by the OS keychain  ─┐
data key ────────┼─ wrapped by a passphrase      ├─▶ any one of them unlocks the Puddle
(random, 32 B)   ├─ wrapped by a container secret┤
                 └─ sealed to the Puddle's own   ┘   ← always there: the recovery phrase
                    encryption key (HPKE)               re-makes that key, so the phrase
                                                       can always get your data back
```

- **The recovery phrase always works.** The data key is also sealed to the Puddle's own encryption key, exactly as a
  backup is, and the phrase re-makes that key. A forgotten passphrase, a new computer or a reset keychain is then never
  the end of your chats. At each key roll the data key is sealed again to the new key.
- **Changing a passphrase**, adding the keychain, or removing a way in rewrites one small file, not the data.
- **The construction already exists in Puddle:** ChaCha20-Poly1305 in 64 KiB records, the last one marked, as for
  sealed answers and backups. The same code, a different key.

**What gets encrypted**, roughly in order of value:

1. `identity/keys`. The highest value for the least work: one small file.
2. Chats: each log record encrypted on its own, so the append-only log, crash recovery (cut off the unfinished last
   line) and "never delete on suspicion" still work.
3. Files and media: in records, so a `Range` read decrypts only what it needs.
4. `state/`: small files, rewritten whole.

**Names stay readable** unless we decide otherwise: chat ids, day-file names (`2026-11-25.jsonl`, so *when* you talked),
file sizes and friends' user ids in `state/streams/<id>.json` would still show. Hiding them means an index of names,
encrypted too, and a folder nobody can look into when something goes wrong.

**A locked Puddle.** A Puddle that started but hasn't been unlocked would answer nothing (the plain `404` everyone
gets for an unknown path), and wait. The owner unlocks it from the desktop app, or from a paired phone, over the
owner API. Behind a Levee, a locked Puddle simply hasn't attached, so the Levee spools for it as it does for one that's
off; without one, friends' Puddles keep it in their outboxes and try again.

## Pros

- **Keys stop being a file you can copy.** Today, anyone who gets `identity/keys` for a moment is you until you roll.
  This is the strongest single argument.
- **Servers become safer to use.** Puddle encourages moving to an always-on server ([Moving to a
  server](/wiki/puddle/design/backup/#moving-to-a-server)). A VPS provider, a Kubernetes cluster's volume snapshots, or
  a hard drive recycled by a data centre then hold ciphertext.
- **Copies stay safe by accident.** A data folder caught by Dropbox, Time Machine, `rsync` or a support bundle is
  useless without the key.
- **Matches what people expect.** Signal Desktop and password managers encrypt what they keep; "your messages
  sit in plain JSON" is a hard line to defend on the [comparison](/wiki/about/comparison/) page.
- **Makes later work possible.** Phones holding keys was put off until keys are stored encrypted
  ([Identity](/wiki/puddle/design/identity/#devices-phones)). Erasing a chat for real could be done by forgetting its key
  ("crypto-shredding"), if chats get keys of their own.
- **Little new cryptography.** HPKE, the record format and the vectors are built and tested.

## Cons

- **It doesn't stop the attacks that matter most on a desktop.** Malware running as you, or a bug in the Puddle, sees
  everything the running Puddle sees. With disk encryption already on, the gain on a laptop is small.
- **Unattended starts get harder.** A server Puddle with a passphrase stops being reachable after every reboot or
  container restart until someone unlocks it. Without a Levee, friends see it as away.
- **A new way to lose everything.** A forgotten passphrase, a wiped keychain or a replaced TPM locks the data. The
  recovery phrase as a way back answers this, but it's one more thing to explain.
- **Harder to look into.** `grep` and `jq` on the data folder stop working; so does reading a damaged log by hand. The
  storage design already expected this ("grep on the files will not see message text").
- **Work everywhere data is read.** The store, files, `Range` serving, backups, restore, "Move to a server", and a
  migration for every existing folder that must survive being cut off half way.
- **Platform code.** Keychain on three operating systems, plus the headless paths, each tested.
- **Some cost.** ChaCha20-Poly1305 is fast and chats are small; files are re-encrypted twice on their way out (once off
  disk, once sealed to the friend), which costs CPU on large downloads.
- **Names and sizes still leak** unless we also take on hiding them.

## Decisions to make

Each of these becomes an entry on [Decisions](/wiki/decisions/) once settled. A *leaning* is a starting point for the
discussion, not a decision.

1. **Do it at all, or say "use disk encryption"?**
   *Leaning:* do it, because of servers and the key file; say plainly on the site that disk encryption still matters
   on a laptop.
2. **Which threats are we answering?** Lost device, server provider and snapshots, stray copies: yes. A compromised
   running Puddle or malware as the user: not by this (that's [Hardening](/wiki/puddle/design/hardening/): a separate
   process holding the keys, a sandbox).
3. **Keys first, or everything at once?**
   *Leaning:* keys first (`identity/keys` wrapped), as its own small piece, then chats, files and state.
4. **Which ways to unlock, and the default for each kind of install?**
   *Leaning:* desktop app: the OS keychain, on by default, nothing to type. Headless `puddled` and Docker: off by
   default, with a passphrase or a container secret as options. The recovery phrase always as the way back.
5. **What a locked Puddle does**, and whether a phone may unlock it.
   *Leaning:* it answers `404` to everyone and waits; the desktop app and paired phones can unlock it.
6. **On by default, or opt in?** Tied to 4: default on only where unlocking is invisible.
7. **One data key, or one per chat?** One is simpler; per chat allows real erasing and limits one leaked key.
   *Leaning:* one now, with the format leaving room for more.
8. **Hide names and sizes?** *Leaning:* not now.
9. **The owner token**: encrypt it, or leave it (it only works on the machine, while the Puddle runs)?
10. **Migration**: encrypt an existing folder in place, crash-safe, on first start of the new version, or only when the
    owner turns it on?
11. **Pond and Levee.** A Pond's operator can read its database by design; at rest it's MariaDB's and the server's
    concern, plus its `pond.key`. A Levee's spool is already sealed; only `levee.key` is plain. *Leaning:* out of scope
    for #42, except perhaps their key files.

## Related

- [ezp2p/puddle#42](https://github.com/ezp2p/puddle/issues/42): the issue, where the discussion happens
- [Hardening](/wiki/puddle/design/hardening/): keys at rest, privilege separation, sandboxing
- [Storage](/wiki/puddle/design/storage/): the log format this would change
- [Backups](/wiki/puddle/design/backup/): the sealed format this would reuse
- [Identity](/wiki/puddle/design/identity/): the phrase, the keys, rolling
