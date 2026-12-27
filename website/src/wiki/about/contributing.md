---
title: Contributing
nav_order: 30
---

For anyone working on ezp2p, and for the coding agents they use. These are standing decisions: follow them without
being asked. To change one, open an issue labelled `needs decision`.

## The rules that matter most

1. **Upgrades never lose anything.** Every release, dev builds included, upgrades from the one before it. Nobody ever
   has to recreate a Pool or a Pond. If you change how data is stored or what goes on the wire, ship the migration with
   it and note the format change. Migrate only when a format really changes.
2. **No limits unless one is absolutely required.** Don't add caps on counts, sizes or time out of caution. If you
   think one is required, say why and ask.
3. **Nothing personal in public.** No names, devices, private conversations or chat and session links in code, commits,
   issues or pull requests.
4. **No AI signatures.** No `Co-Authored-By` or session lines in commits (merge commits included), and no "Generated
   with" footers in issues or pull requests. Some tools add them when you save, so check afterwards.

## What we are building

- ezp2p is meant to be the easiest self-hosted chat to run, for technical and non-technical people. Weigh every design
  against that.
- Puddle and Levee come first. Nimbus is an optional blind backup and not a focus.
- Every device is a whole Puddle, with full or partial history. There is no master, home server, or client/server split
  between your own devices. The thin phone client still exists and is to be removed
  ([puddle#193](https://github.com/ezp2p/puddle/issues/193)).
- A Levee is required when NAT traversal isn't possible, as on most phones. Check for that, not for which platform it
  is. When a Levee is in use, it is always used: all of that Puddle's communication goes through it, even where a
  direct path would work.
- A Levee and a Nimbus are blind: they can't read what they carry or keep.
- Connections are HTTPS with self-signed certificates. Nothing relies on public certificate authorities or host names.
  A Puddle states its own public address. Don't design around IPv6.
- Everything is encrypted on the wire and at rest.
- Puddle replaces texts and phone calls. It is not a high-assurance messenger and makes no emergency calls
  ([threat model](https://www.ezp2p.org/wiki/about/threat-model/),
  [protections left out](https://www.ezp2p.org/wiki/encryption/considered/)).
- Other apps may one day sync through a Levee. That must be generic, through the protocol, with no app hardcoded
  ([protocol#21](https://github.com/ezp2p/protocol/issues/21), a concept only).
- Pools: founders sit above administrators, with no limit on how many. There are no per-Pool keys or ids; someone who
  wants to be unlinkable runs a separate Puddle. In the app a Pool looks like a Pond
  ([Pool decisions](https://www.ezp2p.org/wiki/decisions/pools/)).

## Before you start

- Read the [decisions](https://www.ezp2p.org/wiki/decisions/). Where two disagree, the newer one wins.
- Use the project's words as the [terminology](https://www.ezp2p.org/terminology/) page and Puddle's `CLAUDE.md` define them. If a term is
  ambiguous, ask.
- Work is tracked as issues. Don't settle a `needs decision` issue yourself.
- Read `dev`, not `master`: `master` is often far behind.

## Making a change

- Branch from `dev` and open a pull request into `dev`. `master` takes only `dev` or `hotpatch/*`. Pool work goes
  into `dev-pools`.
- One pull request per repository for one piece of work. Don't stack them. If they depend on each other, say which
  merges first; the protocol usually does.
- A wire change changes the wiki's [protocol](https://www.ezp2p.org/wiki/protocol/) page, the library and a test vector in `ezp2p/protocol`,
  and only then the programs.
- When you change how something is designed, installed or used, update the wiki in the same piece of work, and add any
  decision to [Decisions](https://www.ezp2p.org/wiki/decisions/).
- A feature spanning repositories has its parent issue where the behaviour lives, with a sub-issue in each other one.
- Stay within the task. File an issue for what else you find.
- If a question comes up that doesn't block you, file it as an issue and carry on.
- Run the tests (`scripts/build.sh` in Puddle and Pond; each README has the rest). Read the output: not every test runs
  in CI.
