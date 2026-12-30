# The Puddle Protocol

What every ezp2p program says on the wire, written down once, so that programs built apart, in their own code and
upgraded at their own pace, still understand each other.

## The specification

The protocol's text is on the website wiki: **[Protocol](https://www.ezp2p.org/wiki/protocol/)**, one page per part
(overview, identity, signatures, streams, devices, ponds, levee, drip, calls, sealing, letters). Its source is in
`ezp2p/website` under `src/wiki/protocol/`. Why the protocol is its own repository, and why it has a shared library,
is under [Decisions: Protocol](https://www.ezp2p.org/wiki/decisions/protocol/).

A change to the wire changes the wiki page, here, and a vector together. Code and specs that name `spec/NN-name.md`
mean the wiki page `protocol/name`.

## What is here

- `lib/`: **libpuddle-proto**, the protocol's bytes in C for every program (`lib/include/puddle_proto.h`). Puddle, Pond
  and Levee carry this repository as the submodule `third_party/protocol`.
- `common/`: the code Puddle and Lagoon share: the Pool library (`common/pool/`) and the parts under it
  (`platform/`, `base/`, `storage/`), and HTTPS both ways (`http/`). `cmake -S common -B build && cmake --build build && ctest --test-dir build` runs its
  tests; `common/tests/fixtures/` holds data earlier builds wrote, which must keep reading the same: add one for a new
  format and never rewrite one. Nothing in it holds a member's identity.
- `voice/`: the voice forwarder Pond and Lagoon share (needs libdatachannel).
- `vectors/`: test vectors: fixed keys, ids, signed requests and receipts, each with the answer an implementation must
  give. Every implementation's tests load them (Puddle's `protocol_vectors` test). A change to the wire changes a vector.

Work still to do is on the [project board](https://github.com/orgs/ezp2p/projects/1).
