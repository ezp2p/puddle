## Breaking Changes

Puddle and Levee recently underwent breaking changes on 2026-12-31.

New year, new refactor.

As of the start of 2027, the following will be adhered to:

- Lagoon and Nimbus have both been wrapped into Levee
- Levee can be configured to provide:
  - Mesh Server: allows Puddles to interconnect.
  - Relay Server: relays messages for Puddle as it always has.
  - Voice Server: a voice server for Pool, Pond and Puddle.
  - Storage Server: a blind, hot copy of your message history that can be sent to cold storage.
  - Seed Server: a seed node for Pools.
- Puddle is now multi-master
  - All Puddles are "masters" and "mesh" together via a Levee.
  - Puddles no longer mesh together directly; it's all done via a Levee.
  - This was to keep the code simpler, thus more resilient.
- All projects have been consolidated into ezp2p/puddle.

### Why Consolidate Code?

Contributors previously had to download and contribute code to several project
to update anything in Puddle. Consolidating the code keeps the shared libraries 
alongside the binaries code, making contribution much easier for everyone.

### Why Consolidate Levee?

Having a binary per purpose was nice however it made the ecosystem confusing.

We now only have three binaries: Pond, Puddle and Levee.

For Puddle users, they only need Puddle installed on their devices. To mesh 
their devices together, they just need a Levee. Levee takes the place of the 
unofficial "Puddle Server" concept, while also integrating other handy things.

For Pond operators, `pondd` can either host a full pond, or act solely as a 
voice relay. Making scaling a lot less convoluted.

With regards to Pools, these are seeded via Puddle and Levee anyway. Dropping 
Lagoon and extending Levee to offer a dedicated seed node configurable keeps 
the code in one place.

Because all three binaries are so interconnected, you no longer have to update
several binaries for one change. We can just update the core three binaries, 
which are now all linked by version number.

## Non-Code Contributions

I'm putting this at the top so that people understand how important non-coders
are to a project like Puddle.

If you cannot code, the *best* way to contribute is to simply provide feedback.

Feedback is best provided by GitHub issues however if you don't have a GitHub 
account, then you can reach out to us via our Pond:

```
pond://pond.ezp2p.org?invite=gjmp2glhotzyueldrtdxausldi&k=ii7ab5pvivns6xmmiboey6hu5fc7y3ih23ebghjysulnz6huruwq
```

## Code Contributions

For anyone working on ezp2p, and for the coding agents they use. These are standing decisions: follow them without
being asked. To change one, open an issue labelled `needs decision`.

### The rules that matter most

1. **Upgrades never lose anything.** Every release, dev builds included, upgrades from the one before it. Nobody ever
   has to recreate a Pool or a Pond. If you change how data is stored or what goes on the wire, ship the migration with
   it and note the format change. Migrate only when a format really changes.
2. **No limits unless one is absolutely required.** Don't add caps on counts, sizes or time out of caution. If you
   think one is required, say why and ask.
3. **Nothing personal in public.** No names, devices, private conversations or chat and session links in code, commits,
   issues or pull requests.
4. **No AI signatures.** No `Co-Authored-By` or session lines in commits (merge commits included), and no "Generated
   with" footers in issues or pull requests. Some tools add them when you save, so check afterwards.

### What we are building

- ezp2p is meant to be the easiest self-hosted chat to run, for technical and non-technical people. Weigh every design
  against that.
- Puddle and Levee come first. A Levee can also seed Pools, carry voice and keep backups; there is no separate
  program for those.
- Every device is a whole Puddle, with full or partial history. There is no master, home server, or client/server split
  between your own devices. The thin phone client still exists and is to be removed
  ([puddle#193](https://github.com/ezp2p/puddle/issues/193)).
- A Levee is required when NAT traversal isn't possible, as on most phones. Check for that, not for which platform it
  is. When a Levee is in use, it is always used: all of that Puddle's communication goes through it, even where a
  direct path would work.
- A Levee is blind: it can't read what it carries or keeps.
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

### Before you start

- Read the [decisions](https://www.ezp2p.org/wiki/decisions/). Where two disagree, the newer one wins.
- Use the project's words as the [terminology](https://www.ezp2p.org/terminology/) page and `apps/puddle/CLAUDE.md` define them. If a term is
  ambiguous, ask.
- Work is tracked as issues. Don't settle a `needs decision` issue yourself.
- Everything is in one repository, [`ezp2p/puddle`](https://github.com/ezp2p/puddle), and so are the issues.
- Read `dev`, not `master`: `master` is often far behind.

### Making a change

- Branch from `dev` and open a pull request into `dev`. `master` takes only `dev` or `hotpatch/*`.
- One pull request for one piece of work, changing every program it touches. Don't stack them.
- A wire change changes the wiki's [protocol](https://www.ezp2p.org/wiki/protocol/) page, `libs/proto` and a test
  vector in `libs/vectors` along with the programs.
- When you change how something is designed, installed or used, update the wiki in the same piece of work, and add any
  decision to [Decisions](https://www.ezp2p.org/wiki/decisions/).
- Stay within the task. File an issue for what else you find.
- If a question comes up that doesn't block you, file it as an issue and carry on.
- Run the tests (`scripts/build.sh`; each README has the rest). Read the output: not every test runs
  in CI.
