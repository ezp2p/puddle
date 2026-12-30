# Puddle

Self-hosted chat that runs on the user's own computer. C core, Qt 6 (QML) desktop app.

Read `AGENTS.md` first: it links the contributor guide and the rules that hold for every change.

## Vocabulary

Use these terms the way the owner does, in code, docs and conversation.

- **Puddle**: the app stored and running on a user's computer. It is both the thing the user
  runs and the thing other people's Puddles talk to. (Older docs say "server" or "home server"
  for this; they mean a Puddle.)
- **Phone client**: the app on a user's phone. It connects back to that user's own Puddle and
  never hosts anything. No product name yet; "phone client" is a placeholder.
- **Profile**: how the owner appears to others (display name, picture, bios, name colour, links, ...). An
  owner has several (work, friends, family) and chooses which one each place sees: a DM, a group, later a
  Pond. Nothing is shown where none was chosen. One YAML file each in `profiles/` beside `puddle.yaml` (`docs/profiles.md`).
- **Pond**: a Discord-style community server (channels, many members). Runs as its own daemon on
  its own (`../pond`, MariaDB); it is not a Puddle. A Puddle joins one with a `pond://` invite and follows it
  (`docs/ponds.md`); the app talks only to its own Puddle. Text channels, with files, so far.
- **Pool**: a Pond without a server (ezp2p/puddle#52): channels held and synced by its members' Puddles. An **Auth Puddle**
  administers it; a **seeder** is a member who opted in to keep its content and serve it (only seeders show an address); a
  **pool node** is a Levee that seeds it (it holds no Pool keys). Wiki: `protocol/pools`.
- **Levee**: a relay a Puddle can sit behind (`../levee`; the Puddle's side is the wiki's `puddle/design/levee`). It runs on a server with a public
  address; the Puddle connects out to it, needs no open ports, and sends and receives everything through it. It holds
  what arrives while the Puddle is offline, and decrypts and signs nothing. Not a normal user service: a headless daemon
  with no GUI, for someone reasonably competent to run. Built (Levee 1).
- **Stream**: a connection between two Puddles. (Older docs call this federation or
  server-to-server traffic.)
- **Scoped stream**: a stream that is only for groups, between two members who are not friends (`docs/groups.md`). It carries
  group events, key and address updates and profile pictures, nothing else. Also called a group-only connection.

Puddles talk privately to one another (a peer-to-peer chat client); Ponds are public gathering places. In the window, the rail of servers is for Ponds.

When `api/*.yaml` or the wiki use these words, they mean the above. If a term is ambiguous
or looks like it conflicts with this list, ask rather than guess.

## Conventions

- Config and profile files are YAML (`puddle.yaml`, `profiles.yaml`), read with libyaml.
- `src/` is in layers, and a layer includes only itself and the ones below it. `api/` and `federation/` never include
  each other, and `objects/` includes neither. The owner's news reaches other Puddles through the courier in the context
  (`core/context.h`), never by the objects calling `federation/`. `tests/layers.cmake` (the `layers` test) checks this.
- Nothing is public. Every route is authenticated (owner token, or a signed request from a peer), and
  a failed check is answered `404` like an unknown path, never `401`/`403`, so strangers learn nothing.
- The HTTP APIs use only GET and POST. GET reads and never changes state; POST does everything
  else, with the verb in the path (`dm/delete`, `user/unblock`). No PUT, PATCH, DELETE or HEAD in
  the specs.

## Upgrades

Nobody recreates a Pool or a Pond to update. Every release, dev builds included, opens what the one before it wrote and
goes on working in the same Pools and Ponds as those still on it (the wiki's `puddle/design/upgrades`).

- Changing a format (the data folder, a Pool's record or events, the Pool routes, the Pond database or protocol) means: a
  way up from every earlier version, and a line in the table on that wiki page.
- The data folder: `storage/migrate.h`. Pools: `libs/common/tests/fixtures/` holds data earlier builds
  wrote (under `libs/common/tests/fixtures/`), which `pool_test` must read the same; add one for a new format and never rewrite one. Pond: `migrate` in its
  `db.cpp`.
- Events and Pool records are never rewritten (they are signed): new code reads old ones, and an event of a kind a build
  doesn't know is kept and passed on.

## Where things are

- The Puddle is C++20 (C-callable headers), in layers under `src/`; every include names its folder (`"core/identity.h"`).
  Lowest first: `platform/` (everything that differs per OS: files, sockets, signals, paths; each file ends in `_posix` or `_windows`, and the Windows ones are not yet tested), `core/` (config, keys, records: streams, groups, outbox,
  profiles), `storage/` (chat logs, media), `wire/` (shapes both APIs send), `events/` (signed events), `objects/` (User,
  Stream, Conversation, Message, Group), `http/` (TLS, server, router, client), `api/` (owner routes),
  `federation/` (stream routes), `service/` (the assembled Puddle, and `puddled`'s `main`). The plan for
  finishing the layering is at the end of the wiki's `puddle/design/cpp-port`
- `pool/` (events, one Pool's state and logs, gossip and sync), `base/`, most of `platform/` and `storage/`, and the server
  and request halves of `http/` are not in
  `src/`: they are `libs/common`, shared with Levee. Includes read the same (`"pool/peer.hpp"`).
  `federation/pools.cpp` puts Pools on the wire, `api/pools.cpp` is the owner's
- `src/service/`: `puddled`, the headless Puddle
- `src/gui/`: `Puddle`, the desktop app (Qt Quick): `app/` is the C++ behind the window, `qml/` the screens by topic, `qml/theme/Theme.qml` every colour and size; see `src/gui/README.md`
- `api/openapi.yaml`: API for phone clients and the desktop app. `api/federation.yaml`: streams.
- **Design docs, decisions and plans are not in this folder.** They live on the website wiki
  (https://www.ezp2p.org/wiki/), whose source is `website/src/wiki/` at the root of this repository:
  - `puddle/design/`: the design the code follows: `identity`, `streams`, `storage`, `profiles`, `objects`, `groups`,
    `files`, `calls`, `ponds`, `pond-dms`, `levee`, `hardening`, `backup`, `theming`, `protocol`, `cpp-port`, and
    `history` (the old roadmap, phase by phase). `puddle/releases.md` and `puddle/docker.md` sit beside installation.
  - `decisions/`: every question raised and the direction taken. Add to it when something is decided.
  - `protocol/`: the Puddle Protocol's parts (the code is `libs/proto`, the vectors `libs/vectors`). The protocol is what Pond, Levee and phone clients rely on: change the wire there first,
    then here.
  - A comment or spec that names `docs/<name>.md` means the wiki page `puddle/design/<name>` (`roadmap.md` is
    `history`, `discuss-later.md` is `decisions/open-questions`), or Pond's design for `design.md`, `dms.md` and `voice.md`.
  - A change to Puddle that changes its design updates the matching wiki page in the same pull request.
- **Work still to do** is an issue in `ezp2p/puddle`, on the project board (https://github.com/orgs/ezp2p/projects/1).
  Open questions are issues labelled `needs decision`; don't decide them alone.
- Build and test: `scripts/build.sh` in this folder (or the one at the root for every program)
- `libs/proto` is libpuddle-proto (ids, chains, signatures, receipts, sealing), which `base/encoding.h`, `base/hash.h`, `base/seal.h` and `http/reqsig.h` put Puddle's names on
- `.github/workflows/build.yml` (at the root): every platform built and tested; a push to `dev` replaces the `dev-build` prerelease, a tag makes a release; `scripts/package-*.sh` package them (the Linux distribution packages from `dist/linux/`, served as repositories under www.ezp2p.org/packages by `pages.yml`). See the wiki's `puddle/releases`
- `Dockerfile`, `dist/docker-entrypoint.sh`: the `puddled` image, published to ghcr by `.github/workflows/docker.yml` (`:dev` on a push to dev, the version on a release tag); see the wiki's `puddle/docker`. `compose.yaml` (with `.env.example`) is the quick start for running one; `compose.test.yaml` is two Puddles for testing only

## Branches

- `master` takes pull requests only from `dev` or `hotpatch/*`. Ordinary work branches off `dev` and goes back into it.
