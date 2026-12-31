# Contributing to Puddle

- [Without writing code](#without-writing-code)
- [Writing code](#writing-code): [the rules that matter most](#the-rules-that-matter-most),
  [what we are building](#what-we-are-building), [before you start](#before-you-start),
  [making a change](#making-a-change)
- [The 2027 refactor](#the-2027-refactor)

## Without writing code

This comes first so that people understand how important non-coders are to a project like Puddle.

If you can't code, the *best* way to contribute is simply to give feedback. Open a
[GitHub issue](https://github.com/ezp2p/puddle/issues) or, if you don't have a GitHub account, reach us on our Pond:

```
pond://pond.ezp2p.org?invite=gjmp2glhotzyueldrtdxausldi&k=ii7ab5pvivns6xmmiboey6hu5fc7y3ih23ebghjysulnz6huruwq
```

## Writing code

These are standing decisions, for people and for the coding agents they use: follow them without being asked. To change
one, open an issue labelled `needs decision`.

### The rules that matter most

1. **Upgrades never lose anything.** Every release, dev builds included, upgrades from the one before it. Nobody ever
   has to recreate a Pool or a Pond. If you change how data is stored or what goes on the wire, ship the migration with
   it and [note the format change](https://www.ezp2p.org/wiki/puddle/design/upgrades/). Migrate only when a format
   really changes.
2. **No limits unless one is absolutely required.** Don't add caps on counts, sizes or time out of caution. If you
   think one is required, say why and ask.
3. **Nothing personal in public.** No names, devices, private conversations or chat and session links in code, commits,
   issues or pull requests.
4. **No AI signatures.** AI contributions are welcome, but leave out `Co-Authored-By` and session lines in commits
   (merge commits included) and "Generated with" footers in issues and pull requests. Some tools add them when you
   save, so check afterwards.

### What we are building

ezp2p is meant to be the easiest self-hosted chat to run, for technical and non-technical people. Weigh every design
against that. There are three programs, all in this repository:

| Program | What it is |
|---|---|
| **Puddle** | The chat app (`puddled` is the same without a window). It's all most people need. |
| **Levee** | A blind server you run for your Puddle: it can't read what it carries or keeps. |
| **Pond** | A community server. `pondd` can host a whole Pond, or only carry voice for one. |

A Levee's admin chooses its roles:

- `relay` (the default): the public address of a Puddle, and where one person's devices meet.
- `seed`: a seed node for Pools.
- `voice`: carries Pool voice channels.
- `store`: keeps sealed backups of your Puddle. Sending old history to cold storage is planned
  ([#263](https://github.com/ezp2p/puddle/issues/263)).

Puddle and Levee come first.

**Devices**

- Every device is a whole Puddle, with full or partial history. There is no master, home server or client/server split
  between your own devices. The thin phone client still exists and is to be removed
  ([#193](https://github.com/ezp2p/puddle/issues/193)).
- Your own devices sync through a Levee, never directly with each other. This keeps the code simpler and so more
  resilient.
- A Levee is also needed when a Puddle can't be reached from outside, as on most phones. Check for that, not for which
  platform it is.
- When a Levee is in use, it is always used: all of that Puddle's communication goes through it, even where a direct
  path would work.

**Connections and encryption**

- Connections are HTTPS with self-signed certificates. Nothing relies on public certificate authorities or host names.
  A Puddle states its own public address. Don't design around IPv6.
- Everything is encrypted on the wire and at rest.
- Puddle replaces texts and phone calls. It is not a high-assurance messenger and makes no emergency calls
  ([threat model](https://www.ezp2p.org/wiki/about/threat-model/),
  [protections left out](https://www.ezp2p.org/wiki/encryption/considered/)).

**Other**

- Pond, Puddle and Levee are to share one version number.
- Pools: founders sit above administrators, with no limit on how many. There are no per-Pool keys or ids; someone who
  wants to be unlinkable runs a separate Puddle. In the app a Pool looks like a Pond
  ([Pool decisions](https://www.ezp2p.org/wiki/decisions/pools/)).
- Other apps may one day sync through a Levee. That must be generic, through the protocol, with no app hardcoded
  ([#272](https://github.com/ezp2p/puddle/issues/272), a concept only).

### Before you start

- Read the [decisions](https://www.ezp2p.org/wiki/decisions/). Where two disagree, the newer one wins.
- Use the project's words as the [terminology](https://www.ezp2p.org/terminology/) page and
  [`apps/puddle/CLAUDE.md`](https://github.com/ezp2p/puddle/blob/dev/apps/puddle/CLAUDE.md) define them. If a term is
  ambiguous, ask.
- Work is tracked as [issues](https://github.com/ezp2p/puddle/issues). Don't settle a `needs decision` issue yourself.

### Making a change

- Branch from `dev` and open a pull request into `dev`. `master` takes only `dev` or `hotpatch/*`, and is often far
  behind, so read `dev`.
- One pull request for one piece of work, changing every program it touches. Don't stack them.
- A wire change changes the [protocol](https://www.ezp2p.org/wiki/protocol/) page, `libs/proto` and a test vector in
  `libs/vectors` along with the programs.
- When you change how something is designed, installed or used, update the wiki in the same pull request, and add any
  decision to [Decisions](https://www.ezp2p.org/wiki/decisions/). All documentation lives in the wiki
  (`website/src/wiki/`), except this page: edit `CONTRIBUTING.md`, and the wiki's copy is made from it.
- Stay within the task. File an issue for what else you find, and for any question that doesn't block you, then carry
  on.
- Run the tests (`scripts/build.sh`; each README has the rest). Read the output: not every test runs in CI.

## The 2027 refactor

Puddle and Levee had breaking changes on 2026-12-31. New year, new refactor.

- **One repository.** Contributors had to work across several projects to change anything. Now the shared libraries sit
  beside the programs, and one pull request covers a change.
- **One Levee.** Lagoon and Nimbus are part of Levee, as roles. A program for each purpose made the ecosystem
  confusing. If you ran a Lagoon, see [Coming from a Lagoon](https://www.ezp2p.org/wiki/levee/pools/#coming-from-a-lagoon).
- **Many masters.** Every Puddle is a "master", and they mesh through a Levee. This takes the place of the unofficial
  "Puddle Server".
