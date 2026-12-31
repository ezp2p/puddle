# ezp2p

## Before you change anything

Read the [contributor guide](CONTRIBUTING.md). It holds the project's standing decisions. The
ones most often missed:

- Every release, dev builds included, upgrades from the one before. Never require recreating a Pool or a Pond.
- No limits unless one is absolutely required.
- Nothing personal in code, commits, issues or pull requests.
- No AI signatures: no `Co-Authored-By` or session lines, no "Generated with" footers.
- Branch from `dev` and open the pull request into `dev`.

## Where things are

- `apps/puddle`: the desktop app and `puddled`. Read its `CLAUDE.md` before changing it.
- `apps/pond`: the community server, `pondd` and `pondctl`.
- `apps/levee`: the server you run for your Puddle, `leveed` and `leveectl`: relay, Pool seeding, voice and backups.
- `libs/proto`: libpuddle-proto, the protocol's bytes. `libs/common`: Pools, storage and HTTPS. `libs/voice`: voice
  forwarding. `libs/vectors`: the protocol's test vectors. There are no submodules: a wire change changes the library,
  its vectors and every program in one pull request.
- `website`: www.ezp2p.org and the wiki (design, decisions, how to install, the Puddle Protocol), built with Lanyon. All
  documentation lives in the wiki; its Contributing page is made from `CONTRIBUTING.md`.

`cmake -B build` builds everything; `-DEZP2P_APPS=levee` builds one program. `scripts/affected.sh` is the dependency
graph the workflows use.
