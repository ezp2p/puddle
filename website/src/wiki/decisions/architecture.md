---
title: Puddle, Nimbus and Levee
nav_order: 75
---

What each part of ezp2p does, where history is kept, and how a person's devices stay in sync. These came out of the
discussion on encrypting data at rest ([ezp2p/puddle#42](https://github.com/ezp2p/puddle/issues/42)), which turned
into a bigger question: what is always on, and who can read what it holds. The pages that explain the encryption
are in [Encryption Explained](/wiki/encryption/).

Some of this changes earlier decisions on [Levee](/wiki/decisions/levee/) (one Levee for one Puddle; phones through it
as thin clients) and [The apps](/wiki/decisions/clients/) (the phone as a thin client of one Puddle). Those entries are
kept as they were, so the reasoning can be followed; where they differ, this page is the newer one.

**Changed 2026-12-24:** there is no Puddle Master and no thin client. See [No master](#no-master-every-device-is-a-puddle),
which is newer than the rest of this page.

**Changed 2026-12-28:** Nimbus is a separate, optional backup node for a Puddle, for sending backups to a cloud service
and keeping conversations long term. The desktop app doesn't bundle it.

## In short

| Part | Does | Holds keys | Reads history |
|---|---|---|---|
| **Puddle** | the client: desktop and phone. Signs, seals, decrypts, searches | yes | yes |
| **Puddle Master** | a Puddle that keeps the full history and is usually on (a desktop, or `puddled`) | yes | yes |
| **Nimbus** | blind storage: encrypted history for one person's devices, and an inbox | no | no |
| **Levee** | the relay: a public address, spooling, outboxes, push, and the meeting point for a person's devices | no | no |

```
   friends ──▶ Levee ──▶ Puddle Master (if on) ──▶ Nimbus
                 │                                   ▲
                 ├──▶ Nimbus inbox (always) ─────────┘
                 └──▶ phone (if on)        phone and Master sync with the Nimbus,
                                           and with each other over a link
```

## The parts

### Who does what

**Decided:** *(2026-11-30, ezp2p/puddle#42)*

- **Puddle is mainly a client.** It holds the keys and is the only thing that decrypts.
- **Nimbus is a blind Puddle host.** It stores history it can't read, stands in when no Puddle Master is on, and is
  where clients pull history from.
- ~~**The desktop app bundles Nimbus** and uses it for its own storage.~~ **Replaced 2026-12-28:** Nimbus is a separate
  backup node. The desktop app keeps its own storage, in the same format, so "just run Puddle on your laptop" still
  works.
- **Nimbus can act as the master for history**, pulling the latest from the Levee, so history is complete even with
  every device off.
- **Clients get the latest from the Nimbus or the Puddle Master**, and from the Levee only when neither is available.
- **Clients talk to each other directly when they can**, and through the Levee when they can't.
- **The Levee stays a relay**, and is also the meeting point a person's devices connect through.

**Why:** two problems. A phone was a thin client of one Puddle, so with the laptop off it did nothing. And hosting a
Puddle for family meant the host could read their messages: encrypting the disk doesn't help when the running server
holds the keys. The only fix for that is a server that never holds the keys. Splitting storage (Nimbus) from relaying
(Levee) keeps each one small: a Levee's spool stays small because things leave once delivered, while history only
grows, and whoever agrees to relay hasn't agreed to store everyone's photos.

**Considered:**
- *Encrypting the data folder of a normal Puddle.* Protects copies of the disk, not against whoever runs it.
- *Nimbus as the server that does all the protocol talking*, Puddle to Nimbus to Nimbus, like email. Solves hosting
  completely, but needs the largest rewrite, and the address format changes.
- *A bigger Levee, with every device a full Puddle meshed together.* No new product, but several copies of the
  protocol answering for one identity, with merge rules, and hosting for family only partly solved.
- *"Your computer is the master"*, with no hosting at all. Simplest, but phone-only users are left out and nothing
  survives the master dying except backups.
- *The Levee keeping the encrypted history too.* One server fewer, but the relay would then grow without bound and be
  something you can't throw away.

### History stays a transaction log

**Decided:** every store is an append-only log, in chunks of one day, ordered by (`ts`, `id`) as in
[Storage](/wiki/puddle/design/storage/). *(2026-11-30, ezp2p/puddle#42)*

**Why:** order comes from the signed events themselves, not from who stores them or when they arrived. A Nimbus that
can't read anything doesn't need to order anything: every device that decrypts gets the same order. Merging is a
union, so devices writing at the same time can't conflict.

**Considered:** *letters as the default unit of storage.* Letters are a way of carrying a message, not of keeping it;
how events travel is a separate choice from how they are stored.

### State becomes a log too

**Decided:** what used to be separate files in `state/` (friends, blocks, invites, read markers, settings, devices)
becomes an **account log**, one per identity, synced like a chat. The current state is worked out by replaying it,
the same way on every device. What belongs to one device only (the owner token, login sessions, connection state)
stays per device and is never synced. *(2026-11-30, ezp2p/puddle#42)*

**Why:** files that are rewritten whole worked while there was one Puddle per identity. With several devices they
can't be merged without losing someone's change. Two devices that act while apart just add two events.

**Considered:** *versioned blobs on the Nimbus, accepted only on top of the newest version.* Works, but needs a
round trip to the Nimbus for every change, and doesn't fit "everything is a log".

### What goes in the account log

**Decided:** the [account log](/wiki/protocol/account/) holds friends and their streams, people's profiles, read
markers, blocks, invites, the access policy, which profile each place sees, paired devices and the call history. What
stays per device: the outbox and file transfers (delivery is each device's own business), the Levee's join (though a
change of relay is passed on, [Levee](/wiki/protocol/levee/)) and the address
record last sent, and the owner token. Groups and Pond DMs keep their own logs. Conversation summaries aren't kept at
all: they are worked out from the chats. *(2026-12-02, ezp2p/puddle#138)*

**How:** each change sets, raises, drops or uses one record, and replay in order of (time, id) gives the state: for a
field the last change wins, for uses the first ones. A module writes its record whole and only the fields that changed
go in the log.

**Considered:** *groups' records in the account log too.* A group's state comes from the group's own signed log, which
every member shares; copying it into the owner's log would keep it twice.

## Encryption

### Everything is encrypted at rest

**Decided:** everything a Puddle or a Nimbus keeps is encrypted, on every install. *(2026-11-30, ezp2p/puddle#42)*

**Why:** a Nimbus holds other people's history, and a desktop's own storage uses the same format. One rule everywhere is
simpler to build, explain and check than "encrypted only where it matters".

### Whole records under the history key, stored under keyed tags

**Decided:** *(2026-11-30, ezp2p/puddle#42)*

- Log records are encrypted whole under a **history key**, separate from the keys used on the wire, and shared by a
  person's devices.
- A Nimbus stores them as appended batches under **(tag, day)**, where the tag is `HMAC(history key, chat id)`. It
  never sees chat ids.
- A device asks for "batches for this tag since X", decrypts them, checks each event's `id` and signature, and merges.
- Deliveries that arrive while every device is off wait in the Nimbus's **inbox** as they came. The first device to
  wake opens them and files them into the log.

**Why:** a direct-message chat id is the hash of the two user ids, so anyone who knows both can compute it. Plain
chat ids would show a host who talks to whom. A keyed hash costs one HMAC. The day stays visible because it is how a
device asks for "what's new", and a host sees when things arrive anyway.

**Considered:** *encrypting only the message body.* A Nimbus could then file events itself, but it would see every
chat's members and timing, and the body would have to be the same bytes for every member, which needs a key per chat
and rekeying when members change.

### Every name that says something is a tag

**Decided:** on disk too, nothing is named by who or what it is. Records of a device's own state, files and pictures, and
Ponds' folders are named by keyed tags like chats (`record`, `file`, `pond` kinds, [Protocol: Storage at
rest](/wiki/protocol/storage/#tags)), from data folder format version 3. A record keeps its key inside, so it can still
be listed; which files are here is a list of records. Done once in the storage layer, so a new kind of record is hidden
without asking. *(2026-12-02, ezp2p/puddle#152, ezp2p/puddle#153)*

**Why:** a group id, a Pond's id or a known file's hash in a file name tells someone with a copy of the folder which
groups and Ponds this person is in and which files they hold, encrypted or not.

**Still shows:** the folder's shape: how many there are of each, their sizes and when they changed. Accepted for now
([ezp2p/puddle#154](https://github.com/ezp2p/puddle/issues/154)).

### What a host can see

**Decided:** we say it plainly. Someone who runs a Nimbus sees how much is stored and when. Someone who runs **both**
a person's Levee and Nimbus can match deliveries to tags by timing, and so learn who that person talks to and when,
and their addresses. They never see what is said. *(2026-11-30, ezp2p/puddle#42)*

**Why:** ezp2p is about being safe online as well as reasonably possible, not about resisting someone who controls
the network. Batching uploads on a timer, tags that change each month and padding make the matching harder, and can
be added later.

### How a Puddle unlocks

**Decided:** *(2026-12-01, ezp2p/puddle#136)*

- **The desktop app** keeps the key in the system's keychain, so nothing is typed. With no keychain (a Linux desktop
  with no keyring running), the owner chooses a passphrase at setup and types it at each start.
- **A headless Puddle** (`puddled`, Docker) unlocks with a **container secret** kept in a file outside the data folder,
  so it restarts unattended; otherwise it asks for a **passphrase** in the terminal.
- **The recovery phrase always unlocks it**, wherever a passphrase is asked for.
- **With nothing to unlock it**, a Puddle waits, locked, answering nothing.
- **The owner token is encrypted too.**
- **A paired phone may unlock a locked Puddle**, as the next piece of work
  ([ezp2p/puddle#141](https://github.com/ezp2p/puddle/issues/141)).

**Why:** a server has to come back after a reboot without someone at it, and a container has no terminal, so the secret
is the server's way. On a desktop the system's keychain already unlocks with the person's login. Encrypting the owner
token as well means nothing usable is left in the clear; unlocking a running service, which then can't go through the
owner API, gets its own route with the phone unlock, where a phone holds a key of its own and seals it to a fresh key the
locked Puddle signs, so no passphrase travels.

**Considered:**
- *A key file beside `puddle.yaml` by default on servers.* Starts unattended, but protects only copies of the data folder,
  not a copy of the whole disk.
- *A passphrase only.* Strongest, but every reboot needs a person.
- *Leaving the owner token plain*, so `puddled --unlock` could unlock a running service over the owner API. One file
  fewer to encrypt wasn't worth the exception; the phone unlock route serves that too.

## Connections

### Devices link through the Levee, then go direct

**Decided:** *(2026-11-30, ezp2p/puddle#42)*

- Every device keeps a **control channel** open to its Levee: it shows the device as online, and carries
  deliveries, push and link requests.
- To reach another of its own devices, a device asks the Levee for a **link**. The Levee checks both belong to the
  same identity and splices two streams together, so the link works at once behind any NAT, like a reverse SSH
  tunnel.
- Inside the link the two devices run an encrypted session between their device keys, so the Levee only carries
  ciphertext. The existing HTTP API runs over it.
- Meanwhile they try a direct path (ICE with the Levee's STUN answer, and the local network). If it works, the link
  moves over and the Levee drops out; if not, it stays relayed.
- Phones sync with the Nimbus and the Puddle Master. Phone to phone isn't needed.
- Friends still reach a person through the Levee, so they don't learn the person's address, as for calls.

**Why:** starting relayed means the user never waits for hole punching, and moving direct saves the Levee's bandwidth
for bulk transfers. A link handed over without a punched hole isn't possible: the move to a direct path *is* hole
punching. Where it fails, using the Levee's bandwidth is fine.

### Noise for the link

**Decided:** [Noise](https://noiseprotocol.org/), pattern KK, for now. A deeper review is
[ezp2p/protocol#12](https://github.com/ezp2p/protocol/issues/12). *(2026-11-30, ezp2p/puddle#42)*

**Why:** both device keys are known in advance from the key chain, so no certificates are needed. It uses the same
primitives as sealing (X25519, ChaCha20-Poly1305), and is used by WireGuard and WhatsApp.

**Considered:** *TLS 1.3 pinned to the device keys.* Works, but carries certificate machinery we don't otherwise need.

### The Levee may keep an outbox

**Decided:** when no Puddle Master is on, the Levee may hold what a phone sends until friends can take it, as sealed
requests it can't read. It knows where they are going, as it must to deliver them. *(2026-11-30, ezp2p/puddle#42)*

## The phone

### What the phone keeps

**Decided:** the phone keeps **this week** of history, and pulls older chunks when needed. The real window is
[ezp2p/puddle#133](https://github.com/ezp2p/puddle/issues/133). *(2026-11-30, ezp2p/puddle#42)*

### Search

**Decided:** *(2026-11-30, ezp2p/puddle#42)*

- **With a Puddle Master on**, the phone sends the search to it over the link, and the Master searches its full
  history.
- **With only a Nimbus**, the phone fetches the chunks for a time span and searches them one by one. Chunks with a
  match are kept for two hours; the rest are dropped. A repeat search within the two hours checks local history first,
  then those kept chunks, also offered as a "search remote cache" button.

Better search with only a Nimbus is [ezp2p/puddle#134](https://github.com/ezp2p/puddle/issues/134).

**Considered:** *an encrypted search index on the Nimbus* (each word as a keyed token pointing at the chunks it is
in). Fast, but the Nimbus learns which tokens are searched and how common they are. Kept for #134.

## No master: every device is a Puddle

**Decided** *(2026-12-24)*

- Every device, desktop or phone, is a whole Puddle with full or partial history. No device is the master, and none
  depends on another to work. At least one keeps full history.
- A device that can be reached needs no Levee (a desktop, `puddled` on a server or in Kubernetes, some Android setups).
  One that can't, such as a phone, needs a Levee. Using more than one device needs a Levee too.
- Devices sync through the Levee, which stays blind: what they copy is sealed to the person's own key.
- A Puddle states its own public address at setup (or uses a Levee). Nothing relies on host names or public
  certificate authorities.
- Nimbus is an optional blind backup, not part of how messaging or sync works.

**Built:** device sync for DMs and account records, and several devices behind one Levee
([Own devices](/wiki/protocol/own-devices/)). **Not built:** a phone that runs a whole Puddle; the phone client is
still the thin client of [Devices](/wiki/protocol/devices/) until it does.

**Decided** *(2026-12-24, later the same day)*

- A new device is added by scanning a QR code shown on one you already have, not by typing the recovery phrase.
  Not built (ezp2p/puddle#188).
- A call rings every one of your devices for now; ringing only the one in use can come later (ezp2p/puddle#189).
- Without Apple push, an iPhone gets messages only while Puddle is open. Accepted for the first release
  (ezp2p/puddle#190).

