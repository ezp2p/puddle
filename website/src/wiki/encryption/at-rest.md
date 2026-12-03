---
title: Encryption at rest
nav_order: 30
---

**Status: decided; on a Puddle, built.** Everything a Puddle writes to its data folder is encrypted, and unlocking it is
built ([ezp2p/puddle#136](https://github.com/ezp2p/puddle/issues/136),
[ezp2p/puddle#137](https://github.com/ezp2p/puddle/issues/137)), and so is converting what an install kept before
([ezp2p/puddle#139](https://github.com/ezp2p/puddle/issues/139), [below](#existing-installs)), and the
[account log](/wiki/protocol/account/) in place of the files `state/` held
([ezp2p/puddle#138](https://github.com/ezp2p/puddle/issues/138)). Not yet: syncing that log between devices, and the
**Nimbus** that keeps history without being able to read it. The decisions, with why and what else was considered, are on
[Puddle, Nimbus and Levee](/wiki/decisions/architecture/); the discussion is
[ezp2p/puddle#42](https://github.com/ezp2p/puddle/issues/42). This page explains what that means for what's on disk.

[End to end encryption](/wiki/encryption/end-to-end/) protects a message on its way. Once it arrives, a Puddle opens it
and keeps it as plain text in its data folder. Encryption at rest is about that folder: making what's on disk useless
to someone who has the disk but not the running Puddle.

## What's on disk

Once a Puddle is unlocked, everything it writes to its data folder is encrypted under the history key (below), as well
as protected by file permissions (`0600` where it matters) and whatever disk encryption the computer has
([Storage](/wiki/puddle/design/storage/#layout)). An install from before is converted at its first start that can unlock
([Existing installs](#existing-installs)).

| What | Where | Kept | If someone copied it in the clear |
|---|---|---|---|
| **Daily keys** (signing, encryption) | `identity/keys` | encrypted | They **are** you: they can sign as you, open what friends seal to you, and read every letter, until you roll your keys. The worst thing to lose. |
| Chats | `chats/<tag>/<day>.jsonl` | encrypted; the folder is the chat id's tag | Every message, edit and group event, with who and when |
| Files | `files/`, `media/` | encrypted; named by their hashes' tags | Every photo, video and file sent or received; profile pictures |
| Ponds | `ponds/<tag>/` | encrypted; the folder is the Pond id's tag | Which Ponds you follow, their channels and what was said in them |
| Friends, blocks, invites, settings | `account/<day>.jsonl` (the [account log](/wiki/protocol/account/)) | encrypted | Who your friends are, their addresses, notes, profiles; who you blocked; live invite tokens; read markers; paired devices; calls |
| What is this device's | `state/` | encrypted; each record named by a tag | What is waiting to be sent, files being fetched, the Levee, group state, Pond DMs |
| Leftovers | `trash/` | as they were: encrypted, unless written by a Puddle that had no key yet | Parts of files whose writing was cut off ([Trash](/wiki/puddle/design/storage/#trash)) |
| Owner token | `state/owner-token` | encrypted | Full control of the Puddle **while it runs**, from that machine |
| The keyring | `keyring.json` | in the clear: everything in it is wrapped | Nothing without a way in |
| Key chain | `identity/chain.jsonl` | in the clear | Nothing: it's public |
| TLS certificate | beside `puddle.yaml` | in the clear | Nothing that matters ([TLS](/wiki/encryption/tls/)) |

No name in the data folder says who or what is there: chats, records, files, pictures and Ponds are named by
[tags](/wiki/protocol/storage/#tags) (format version 3, [ezp2p/puddle#152](https://github.com/ezp2p/puddle/issues/152),
[#153](https://github.com/ezp2p/puddle/issues/153)), and your friends' user ids moved into the account log
([ezp2p/puddle#138](https://github.com/ezp2p/puddle/issues/138)).

What still shows is the folder's **shape**: how many chats, files, Ponds and records there are, on which days each chat had
messages and the account log had changes, every blob's size and when it changed, and the data folder's format version
(`schema.json`). Accepted for now as a known limit; whether to hide any of it (padding, batching days) is
[ezp2p/puddle#154](https://github.com/ezp2p/puddle/issues/154), and a change would come as a new format version.

## Existing installs

An install from before encryption is converted in place, once, at its first start that can unlock
([ezp2p/puddle#139](https://github.com/ezp2p/puddle/issues/139), `storage/migrate.h`). It is the upgrade from format
version 0 to 1 of the data folder ([Format versions](/wiki/puddle/design/storage/#format-versions)):

1. Its keys and owner token are encrypted first, before anything reads them.
2. **A backup of everything**, sealed like any backup, beside the data folder:
   `<data folder>-before-encryption.puddle` (on Linux `~/.local/share/puddle-before-encryption.puddle`). Only the
   recovery phrase opens it. Keep it until you're happy, then delete it.
3. Each chat moves from `chats/<chat id>/` to `chats/<tag>/`. A day already written in both (the Puddle ran unlocked
   before this) is merged, each record once.
4. Everything else that should be encrypted is, in its place: a log without an append that never finished, any other
   file streamed, so a large video fits.
5. `schema.json` says the folder is in version 1 now, so later starts don't look again. A Puddle started without its
   key writes in the clear, so it marks `schema.json`, and the next start with the key encrypts what it wrote (with no
   new backup).

**Stopped part way** (quit, crash, a flat battery), it carries on at the next start. `schema.json` says which step it
had got to; the encrypt step works from the list of files it made when it began (`upgrade.todo`, encrypted), looking at
each again before doing it. Every write is all or nothing, and what is encrypted or moved already is passed over, so
nothing is lost or written twice, and no second backup is made. Until it
has finished, what is still in the clear is read as it is, so the Puddle works meanwhile. The tests stop it after every
step, and kill it at random moments, and check that the folder always ends up complete and correct.

The desktop app shows how far it is ("Encrypting your Puddle"); `puddled` logs it. It is quick: in the tests, 300
chats of a month each and 256 MiB of files take under a second, plus the backup, which reads everything once more.

The same start goes on to the next format version: what `state/` held is brought into the
[account log](/wiki/protocol/account/), each record once, and removed from `state/`
([ezp2p/puddle#138](https://github.com/ezp2p/puddle/issues/138); [Format versions](/wiki/puddle/design/storage/#format-versions)).
The one backup made first covers both. The app says "Updating your Puddle" while it does.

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
| **Passphrase** | typed at every start; scrypt makes the key | Works everywhere, the same way; key never on disk | A Puddle on a server stops after every reboot until someone types it. A forgotten passphrase needs the phrase (below). People pick weak ones. |
| **OS keychain** | the Puddle asks the macOS Keychain, Windows (DPAPI / Credential Manager) or Linux Secret Service at start | Invisible: nothing to type; tied to the user's login | Not there on headless servers and in Docker. Linux Secret Service is often missing or locked without a desktop session. Anything running as the user can usually ask it too. |
| **Hardware** (TPM, Secure Enclave, `systemd-creds` sealed to the TPM) | the chip releases the key to this machine | Disk alone is useless; nothing to type | Platform-specific code for each; a new motherboard or a firmware update can lock you out; rarely available in VPSes and containers. |
| **A secret given to the container** (a Docker or Kubernetes secret, an environment variable, a key file mounted from elsewhere, a cloud KMS) | read at start | Fits how servers are already run; unattended | Only helps if the secret is stored apart from the data volume; easy to get wrong (secret in the same snapshot). |
| **None: rely on disk encryption** | | Nothing to build; no new way to lose data | Doesn't help on servers or machines without disk encryption; the key file stays plain everywhere. |

These aren't exclusive. The usual answer is to allow several (below).

## How it works

The exact bytes are in [Protocol: Storage at rest](/wiki/protocol/storage/).

**The history key.** A random key, shared by all of a person's devices, encrypts everything they keep. It is
separate from the keys used on the wire. It's never stored in the clear: each device keeps it *wrapped* (encrypted)
for its own way of unlocking, and it is always also sealed to the identity's encryption key:

```
                   ┌─ wrapped by the OS keychain or Keystore ─┐
history key ───────┼─ wrapped by a passphrase                 ├─▶ any one of them unlocks this device
(random, 32 B)     ├─ wrapped by a container secret           ┤
                   └─ sealed to the identity's encryption key ┘   ← always there: the recovery phrase
                      (HPKE)                                          re-makes that key, so the phrase
                                                                      can always get history back
```

- **The recovery phrase always works.** A forgotten passphrase, a new computer or a reset keychain is never the end
  of anyone's history. At each key roll the history key is sealed again to the new key.
- **A new device gets the history key** when it is linked, sealed to it, after the owner compares a check code on
  both screens.
- **Changing a passphrase**, or adding or removing a way in, rewrites one small file, not the data.
- **Little new cryptography:** ChaCha20-Poly1305 and HKDF, as sealing already uses, in frames of up to 64 KiB, each
  with its own random nonce, so appending to a log never reuses one.

**What gets encrypted:** everything. Keys (`identity/keys`) first, then the chat logs (each append a frame of its own, so the
append-only log and crash recovery still work), files and media (in whole frames, so a `Range` read decrypts only what it
needs), and the account log that replaces `state/`.

**On a Nimbus**, records are stored as appended batches under a tag, `HMAC(history key, chat id)`, and a day. The
Nimbus never sees chat ids, who is in a chat, or what was said; it sees how much is stored and when. Deliveries that
arrive while every device is off wait in its inbox, sealed as they came.

**The desktop's own storage is a Nimbus**, bundled in the app, so the same format is used on a laptop and on a server.

## The case for, as discussed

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

## The case against, as discussed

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

## Decided

| Question | Decision |
|---|---|
| Do it at all, or say "use disk encryption"? | Do it, everywhere. Disk encryption still matters on a laptop. |
| Which threats? | Lost devices, a server's provider and snapshots, stray copies, and **whoever hosts a Nimbus**. Not malware running as the user or a compromised running Puddle: that's [Hardening](/wiki/puddle/design/hardening/). |
| What's encrypted? | Everything, keys first. |
| One key, or one per chat? | One history key per person, shared by their devices. |
| Hide names? | Chat ids are hidden behind keyed tags on a Nimbus. The day of each chunk, and sizes, stay visible. |
| State | Becomes an account log, encrypted like the chats. |
| Ways to unlock, desktop app | The system's keychain (macOS Keychain, Windows DPAPI, the Linux Secret Service), nothing to type. With no keychain (a Linux desktop without a keyring running), a passphrase chosen at setup and typed at each start. *(2026-12-01)* |
| Ways to unlock, headless | A container secret, from a file (`unlock_secret_file:`, or `PUDDLE_UNLOCK_SECRET_FILE`), so it restarts unattended; otherwise a passphrase typed in the terminal. *(2026-12-01)* |
| The recovery phrase | Always unlocks it too, wherever a passphrase is asked for: a lost keychain or a forgotten passphrase is never the end. *(2026-12-01)* |
| A Puddle that can't unlock | Waits, locked, until a phone or `puddled --unlock` opens it, or it is started where it can be. To strangers it answers nothing. *(2026-12-01)* |
| The owner token | Encrypted with the rest. So a locked Puddle can't be unlocked over the owner API; the phone unlock below is for that. *(2026-12-01)* |
| What stays readable | `keyring.json` and `identity/chain.jsonl`. The keyring has to be read before anything can be unlocked. The chain is public, rebuilds an identity with the recovery phrase and no backup, and lets a locked Puddle prove who it is to a phone. Someone with a copy of the folder can tell whose it is; encrypting the chain alone would not hide that, since the keyring holds the identity's public encryption key. ([ezp2p/puddle#156](https://github.com/ezp2p/puddle/issues/156)) *(2026-12-03)* |
| A phone unlocking a Puddle | Yes, built: [Unlocking from a device](/wiki/protocol/unlock/) ([ezp2p/puddle#141](https://github.com/ezp2p/puddle/issues/141)): the phone keeps a wrapping key of its own and seals it to a fresh key the locked Puddle signs, so no passphrase travels. `puddled --unlock` uses the same way. *(2026-12-01)* |
| Passphrases | scrypt for now. Argon2id once every download supports it, so a passphrase set on one computer works on all of them ([ezp2p/protocol#16](https://github.com/ezp2p/protocol/issues/16)). *(2026-12-03)* |

## A changed data folder

Encryption at rest is for someone who **reads** a copy of the data folder. Someone who can **write** to it is not caught yet.
They can't read anything, and can't write a message as someone else, because messages are signed. But they could:

- delete records from a chat, or cut off the newest ones;
- swap one encrypted file for another;
- put back an older copy of a file, or of the whole folder.

**Decided:** accepted as a known limit for now, to look at again when the Nimbus is designed. That is where it matters most,
since a Nimbus is run by someone else. *(2026-12-03, [ezp2p/protocol#15](https://github.com/ezp2p/protocol/issues/15))*

## Still open

1. **The Pond key** ([ezp2p/pond#55](https://github.com/ezp2p/pond/issues/55)): its lock stays optional; replacing a Pond's key or
   address is being worked out there. A Levee's key stays plain by default
   ([ezp2p/levee#22](https://github.com/ezp2p/levee/issues/22)).
2. **The folder's shape** (counts, days, sizes, times), above ([ezp2p/puddle#154](https://github.com/ezp2p/puddle/issues/154), later).
3. **Keys in memory**: nothing yet keeps the history key and daily keys out of swap, a hibernation file or a crash dump
   ([ezp2p/puddle#155](https://github.com/ezp2p/puddle/issues/155), later).
4. **Unlocking behind a Levee**: a phone can only unlock a Puddle it can reach directly
   ([limits](/wiki/protocol/unlock/#what-this-doesnt-protect-and-what-it-cant-do-yet)).
5. **The account log** across devices: sync, test vectors, compaction ([ezp2p/puddle#157](https://github.com/ezp2p/puddle/issues/157), later).
6. **The Nimbus**, which keeps history it can't read, is to use the same tags (files by `file` tags); its format isn't
   designed yet.

## Related

- [ezp2p/puddle#42](https://github.com/ezp2p/puddle/issues/42): the issue, where the discussion happens
- [Puddle, Nimbus and Levee](/wiki/decisions/architecture/): the decisions
- [Hardening](/wiki/puddle/design/hardening/): keys at rest, privilege separation, sandboxing
- [Storage](/wiki/puddle/design/storage/): the log format this would change
- [Backups](/wiki/puddle/design/backup/): the sealed format this would reuse
- [Identity](/wiki/puddle/design/identity/): the phrase, the keys, rolling
