---
title: "Storage (draft; basics implemented)"
nav_order: 12
---

*Moved here from `ezp2p/puddle/docs/storage.md` on 2026-11-25.*

Implemented in `src/storage/store.cpp` (with `json.c`, `fsutil.c`) and covered by `tests/store_test.c`:
data directory and lock, day-file logs, event ids, crash recovery, dedupe, tail, get by id and
chunk hashes, and encryption at rest (below). **Not built yet:** checking signatures here (`sig` is stored but not checked),
`redact` handling, media, `state.json`, the profile, and the persisted index sidecar.

Scope: **group chats and direct messages**. Each chat is an append-only transaction log, split into
one file per UTC day. No database. The logs are the source of truth; everything derived from them,
including the index below, can be thrown away and rebuilt by reading the logs.

Identity, signing and encryption are in [identity.md](/wiki/puddle/design/identity/).

## One storage layer

Everything the Puddle keeps in its data folder goes through `src/storage/storage.h`: one interface with a driver
behind it, so what is kept, and how, is decided in one place. That is the first step of
[encryption at rest](/wiki/encryption/at-rest/) ([ezp2p/puddle#135](https://github.com/ezp2p/puddle/issues/135)):
an encrypted driver replaces the files one without the rest of the Puddle changing.

- **Blobs**: named files of any size, by a path inside the data folder (`identity/keys`, `ponds/<id>/1.jsonl`). They are
  replaced whole, appended to, listed, moved (a folder in one step), removed, read from any offset (a **reader**, which is
  how files are served with `Range`), and written a piece at a time (a **writer**, committed whole). A path is names
  joined by `/`, so it can't leave the data folder.
- **Records** (one document per key, in collections) and **secrets** (the owner token) are blobs at fixed paths, in
  `state/` below.
- **Drivers**: `files`, the layout below; `memory`, for tests. Opening the files driver makes nothing: folders are made
  as something is kept.
- The server opens one storage and hands it to every module, and the context carries it. A module that takes a data
  directory instead opens the files driver for itself.
- The chat logs (`store.cpp`), chat files (`files.cpp`) and media are kept as blobs too, through the same storage.
- **Encrypted** ([ezp2p/puddle#137](https://github.com/ezp2p/puddle/issues/137)): once the history key is given, every
  blob is written in the format of [Protocol: Storage at rest](/wiki/protocol/storage/), but two that stay in the clear:
  `keyring.json` (what unlocks the rest) and `identity/chain.jsonl` (public), and `schema.json`, below. Encryption sits above the drivers, so both
  drivers do it the same way. A blob is told apart by its header, so one kept in the clear before (an install from
  before encryption) is still read as it is; appending to one encrypts it first. Such an install is converted at its
  first start that can unlock, after a backup, and carries on if stopped part way
  ([Existing installs](/wiki/encryption/at-rest/#existing-installs), `storage/migrate.h`).
  - **Replaced whole** (a record, a keys file): a header, then frames of 64 KiB.
  - **Appended to** (a chat's day file, call history, a Pond's cache): one frame per append. A last frame cut short by a
    crash is dropped, and cut off before the next append, as an unfinished last line was. A damaged frame in a log is
    skipped and logged, like a damaged line, and never deleted.
  - **Written in place** (a file arriving a chunk at a time, in any order): a chunk is 16 whole frames, so a download
    is laid out on disk as a file written whole, and a `Range` read decrypts only the frames it covers.
  - **Chats are filed under a tag**: `chats/<tag>/`, the tag of the chat's id, so the folder doesn't name it. A chat
    kept before is still read from `chats/<chat id>/`, beside it, until the conversion moves it.
- The `data_paths` test fails on code outside `storage/` that joins the data folder to a name.

## Format versions

The data folder's layout and format has a version, in `schema.json` at its top (`storage/migrate.h`), kept in the clear
so a Puddle that can't unlock the folder can still read it:

    {"version":1, "detected":0, "backup":"…", "to":2, "step":"encrypt", "clear":true}

- `version`: the format the whole folder is in. `detected`: the one it was found in when the file was first written,
  kept for good. `backup`: the backup made before the last upgrade.
- `to` and `step`, only while upgrading: the version it is going to, and the step it has got to.
- `clear`: a Puddle was started without its key since, and wrote in the clear.

A folder from before `schema.json` has its version **detected** from what is in it, and written down. A Puddle, at its first
start with the key, brings an older folder up to its own version, one version at a time: a **backup** of everything first,
beside the data folder; then each **step**, written down in `schema.json` as it is begun. A step makes a **list** of what it
has to do when it begins, kept encrypted in `upgrade.todo`, and works through it, looking at each item again before doing it,
each all or nothing. So an upgrade stopped anywhere (killed, a flat battery) carries on at the next start from the step and
the item it had got to, with no second backup. A Puddle **won't start** on a folder in a newer version than it knows: it
would spoil it.

| Version | What | Upgrade from the one before |
|---|---|---|
| 0 | Before encryption at rest: everything in the clear, chats in `chats/<chat id>/` | |
| 1 | Encrypted at rest; chats in `chats/<tag>/` | backup `<data folder>-before-encryption.puddle`; `chats` (each to its tag's folder), `encrypt` (each blob in the clear) ([Existing installs](/wiki/encryption/at-rest/#existing-installs)) |
| 2 | The [account log](/wiki/protocol/account/) in place of what `state/` held of the owner's | backup `<data folder>-before-version-2.puddle`; `account` (each record and document of `state/` the log replaces, imported and then removed; `core/account_import.h`) |
| 3 | Names that say something replaced by [tags](/wiki/protocol/storage/#tags): records, files and pictures, Ponds' folders | backup `<data folder>-before-version-3.puddle`; `names` (each record put again by its tag, each file, picture and Pond folder renamed to its tag: one at a time, so a name moved already isn't found again). Run again after a start without the key ([ezp2p/puddle#152](https://github.com/ezp2p/puddle/issues/152), [#153](https://github.com/ezp2p/puddle/issues/153)) |

One run makes one backup: a folder two versions behind is backed up once, before the first upgrade, and that backup covers
both. A Puddle started without its key brings `state/` into the account log all the same (it needs no key: the log is
encrypted at the next start with it), and **won't start** with a `state/` it couldn't bring in, since nothing reads those
files any more.

A change to the layout adds a version: its steps in `storage/migrate.cpp`, what tells it apart to the detection, and a row
here. Its backup is `<data folder>-before-version-<n>.puddle`.

## Layout

What the owner configures is kept beside `puddle.yaml` (`~/.config/puddle/` by default): the settings, the TLS
certificate, and the owner's profiles, `profiles/<id>.yaml` ([profiles.md](/wiki/puddle/design/profiles/)). Everything Puddle keeps for
itself is in the data folder:

    <data_dir>/
      keyring.json                         the history key, wrapped for each way in (in the clear: protocol/storage)
      schema.json                          the folder's format version, and an upgrade under way (in the clear: Format versions, above)
      upgrade.todo                         while an upgrade step runs: what it has left to do
      chats/<tag>/<YYYY-MM-DD>.jsonl       one file per chat per UTC day (= one federation chunk); <tag> stands for the
                                           chat id (chats/<chat-id>/ before encryption)
      identity/                            keys, contacts (see [identity.md](/wiki/puddle/design/identity/))
      media/<tag>                          profile pictures, banners and backgrounds; <tag> stands for the content hash
      files/<tag>, files/<tag>.chunks      files sent in chats, and their chunk hashes; <tag> stands for the file's id
                                           ([docs/files.md](/wiki/puddle/design/files/), storage/files.h)
      files/partial/<tag>...               a file being fetched: where each chunk goes, and which have arrived
      files/uploads/<token>...             a file the owner is uploading, before it has an id
      files/refs/<tag>, files/notes/<tag>  which messages carry a file (it goes with the last of them); what passed over it
      ponds/<tag>/                         each Pond followed: its info, members and channels; <tag> stands for its id
      account/<YYYY-MM-DD>.jsonl           the account log: friends, people's profiles, blocks, invites, the access policy, read
                                           markers, profile choices, devices, calls, as events (protocol/account, core/account.h)
      trash/                               temporary files a write that was cut off left behind (Trash, below)
      state/<collection>/<tag>             records: one each, named by the tag of "<collection>/<key>", the key inside:
        transfers/                         a file being fetched from other Puddles: from whom, and how it is going
        outbox/, outbox_custody/           what is waiting to be sent, and what a Levee took (core/outbox.h)
        groups/                            each group's state (core/group.h)
        files/                             which files are here (their names no longer say)
        pond_dms/conversations/, out/, in/ direct messages through Ponds (core/pond_dms.hpp)
        mirrored/profile/, pond/, pool/    what this device and the account log last agreed on (core/devsync.h)
      state/levee.json, state/address.json the Levee this Puddle sits behind; the address record it last sent its friends
      state/pond_dms/blocks.tsv            who may not message the owner through Ponds
      state/profile-sums.tsv               each profile as Puddle last wrote it (a SHA-256), to notice one edited by hand
      state/owner-token                    the owner token (mode 0600)
      (before version 2, state/ also held streams/<user id>.json, people/<user id>.json, conversations/<id>.json,
       blocks.tsv, read.tsv, invites.tsv, access-policy, devices.json, profile-places.tsv and calls.jsonl)
      (before version 3, every name above that is a <tag> was what it stands for: records state/<collection>/<key>.json,
       files and pictures by their hash, Ponds by their id. Without the key a Puddle still writes them so.)
      state.json                           mutable non-event state: login sessions, read markers

Files sort by chat id, then by day, so everything for one chat sits together.

`data_dir` defaults to `~/Library/Application Support/Puddle` (macOS), `~/.local/share/puddle`
(Linux), `%LOCALAPPDATA%\puddle` (Windows), and can be set with `data_dir:` in `puddle.yaml`.
One process per data directory: `<data_dir>/lock` is held with `flock` for as long as the store is
open, so a second Puddle (service or app) on the same directory fails to start with a clear error.

`state/` holds only what is this device's: nothing in it is the owner's to keep across devices. Every file in it is
replaced whole: written to a temporary file, flushed, then renamed over the old one.

## Trash

Every blob is written to a hidden temporary file (`.tmp-…`) beside it, then renamed over it once whole, so a write that is
cut off (the Puddle killed, a flat battery) loses nothing: the blob is whole, old or new. But the temporary file stays
behind, and a large one (a video half encrypted by an upgrade) can take gigabytes. At each start, holding the lock, the
Puddle moves every temporary file that hasn't changed for a minute to `trash/`, named for where it was
(`chats--<tag>--tmp-blob-…`), and deletes one that has the same bytes as a file the trash already holds
([ezp2p/puddle#149](https://github.com/ezp2p/puddle/issues/149)). It logs what it moved and how much the trash holds.
Backups leave the trash out.

Nothing in the trash is needed. Look in it now and then, and empty it (delete what is in it) when you like, with the Puddle
running or not. The app doesn't show it yet ([ezp2p/puddle#150](https://github.com/ezp2p/puddle/issues/150)).

## Chat ids

- **Group:** `base32(SHA-256("group\n" creator "\n" ts "\n" nonce))`, written into its `chat.create` event, which every member can check
  (the event cannot contain its own hash). See [`docs/groups.md`](/wiki/puddle/design/groups/).
- **DM:** `base32(SHA-256("dm" || sort(userA, userB)))`. Both sides compute it independently, no
  coordination needed.

## Time

All times are **UTC** milliseconds; clients localise for display.

`ts` is the **sender's** clock and is authoritative. Puddles can't trust each other's clocks (people
change them), and a server that was offline resyncs old events whose `ts` is legitimately in the
past. `ts` is only checked to be a sane date (year 2000-2100). A sender with a wrong clock just files
their messages under the wrong day.

The order of a chat is by (`ts`, `id`), computed identically on every server.

## Log record

One JSON object per line, UTF-8, terminated by `\n`:

    {"id":"<64 hex>","rts":1760000000000,"event":{...},"sig":"<base64>"}

- `event`: the signed, federated part. Written once, never changed. It must be one compact JSON
  object (no line breaks, at most 1 MiB) with a string `chat` equal to the chat it is filed under
  and an integer `ts`. Objects with a duplicate top-level key are rejected as ambiguous.
- `id`: SHA-256 of the **exact bytes** of the `event` value as written. A reader verifies it by
  hashing the same bytes. Never re-serialize before hashing.
- `sig`: `<key id>:<base64>`: who signed (the hex SHA-256 of the signing public key) and an Ed25519 signature over
  `puddle-event-v1\n` followed by those same bytes. The key id is outside the bytes, so signing the same event with a
  new key changes neither its id nor the bytes. A receiver of live events accepts only the sender's current key.
- `rts`: when *this* server received it. Outside the hash and signature, so it differs per server.
- An event is stored **exactly as signed**. Once encryption is on, that means message bodies are
  ciphertext on disk.
- File order inside a day file is arrival order on this server.

### Event (draft, edit freely)

| field    | meaning |
|----------|---------|
| `type`   | `chat.create`, `chat.rename`, `member.join`, `member.leave`, `member.remove`, `member.vote`, `message`, `edit`, `redact`, ... |
| `chat`   | chat id |
| `sender` | user id ([identity.md](/wiki/puddle/design/identity/)) |
| `ts`     | sender's time, UTC ms |
| `body`   | text (encrypted), for `message` / `edit` / `chat.rename` |
| `ref`    | target event id, for `edit`, `redact`, replies |

A **group** chat's first record is `chat.create` (its name and a nonce; the id is made from its creator, time and nonce), so it is self-describing; name, membership,
edits and redactions are derived by replaying it. A **direct message** chat has no `chat.create`: its id already
names both people, so there is nothing for it to say.

Three event types make a direct-message chat: `message`, `edit` and `redact`. An edit is `{"type":"edit","chat","sender","ts","body","ref":<message id>}`
and a redaction (taking back) is `{"type":"redact","chat","sender","ts","ref":<message id>}`, with no body at all. They are events like any
other: appended, signed, delivered, never changed. What a reader sees is worked out from them (the *view*), the same way on every Puddle
whatever order they arrived in:

- an edit or redaction counts only if its `sender` is the author of the message it names and its `ts` is later than the message's
  (so it is never "before" what it changes, and a reader that has the message always has what was done to it);
- the last such edit, in chat order, is the text; a redaction wins over any edit, before or after;
- the message keeps its place and its time, and shows as edited (with the time of the last edit) or as deleted (no text);
- an edit or redaction of an event that is not a message, or that is not there yet, changes nothing (and the same events give the
  same view once it arrives).

Deleting is a request to hide, not an erase: Puddles that copied the text can keep it.

A direct message is `{"type":"message","chat":<dm id>,"sender":<id>,"ts":<ms>,"body":<text>}` with an optional
`"ref"` (the id of the message replied to), fields in that order, no spaces. The body is 1 to 4000 characters
of valid UTF-8 with no control characters but newline and tab. An event is at most 16 KiB. `ts` is made
strictly increasing per Puddle, so two messages sent in the same millisecond are never the same bytes (which
would make them one message).

## Rules

- **Placement.** An event goes in the file for the UTC day of its `ts`, wherever and whenever it
  arrives. A late event reopens an old day file.
- **Append only.** One writer per chat (a mutex per chat). Open with `O_APPEND`; after a write
  batch, flush to disk (`F_FULLFSYNC` on macOS, `FlushFileBuffers` on Windows, `fsync` elsewhere)
  before acknowledging.
- **Crash recovery.** When a chat is loaded, an unterminated last line (a write cut short) is
  truncated away. A record that is complete but bad (invalid JSON, `id` not matching its bytes,
  wrong chat or day) is skipped with a warning and left in the file, so nothing is ever deleted
  on suspicion. A failed append rolls the file back to its previous length.
- **Dedupe.** An event whose `id` is already in the chat is ignored. This makes federation
  delivery idempotent.
- **Deletion is a suggestion.** Deleting appends a `redact` event; clients hide the target.
  Remote servers may ignore it. An optional local *erase* rewrites that day file without the target.
- **Reading.**
  - Opening a chat loads all of it into memory: event list, id set, derived state.
  - "Last N" reads whole day files, newest first, until it has N events, without loading the chat
    (day files are small). Used for chat list previews and tailing.
  - Loaded chats sit in an LRU cache (64 chats for now; bounding by bytes comes later).
- **Search.** In memory, after the chat is loaded. Bodies are ciphertext on disk once encryption
  lands, so grep on the files will not see message text.

## Index (for federation)

Federation syncs *chunks* of a chat, so two servers must compare what they hold cheaply. A chunk
is **one day file**: all events of a chat whose `ts` falls on the same UTC day. It is defined by
the signed `ts`, so every server agrees on it regardless of arrival order.

- Chunk hash = SHA-256 of the chunk's event ids, sorted ascending, joined by `\n`.
- To sync a chat, A sends `[(day, count, hash), ...]`. B compares with its own, exchanges the id
  lists for days that differ, then fetches the missing events by id.
- A late-arriving event only changes the hash of its own day, so only that day is re-synced.

**What the index holds**, built in memory when a chat is loaded:

- `id -> (day file, offset, length)`: serve events by id, tail, dedupe
- `day -> (ids, hash)`: federation sync
- last event and counts: chat list previews

It is derived, never authoritative. A persisted sidecar (`<chat-id>/index`) is an optional later
optimization to avoid scanning big chats; if its recorded state doesn't match the day files, discard
and rebuild.

*Alternative considered:* an event DAG (each event names the `prev` events it saw, Matrix-style).
Gives causal ordering and cheap "everything after X", but needs fork/merge handling. Heavier than
needed for DMs and small groups; `prev` can be added to events later without changing the format.

## Revisit when

- a single day of a single chat becomes large (then split by hour), or
- search needs ranking / stemming, or
- chat list queries across all chats get slow.

## Open questions

- Media: stored once per server by hash, or per chat?
- Many tiny day files for quiet chats: fine, or pack old days?
