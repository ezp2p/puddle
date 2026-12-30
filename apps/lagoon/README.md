# lagoon

A dedicated seed for [Pools](https://www.ezp2p.org/wiki/pools/): a headless daemon, run on a server, that keeps a Pool's
content and serves it to members, so that the Pool stays available while their own computers are off. The protocol calls
this a **pool node**.

It can also be a Pool's **voice server**, forwarding its voice rooms (`voice: true`), instead of or as well as seeding.

It is **blind**: it holds no Pool key, so it can't read the names, messages or files it carries. It does see what anyone
holding a Pool's events sees: who the members are, who wrote when and in which channel, sizes and addresses.

A Lagoon is owned by one Puddle, which registers it, says which Pools it holds and asks how it is doing
([protocol](https://www.ezp2p.org/wiki/protocol/lagoon/)). Puddle never runs it: it is a program of its own.

**Early.** The Puddle side is still being built
([ezp2p/puddle#221](https://github.com/ezp2p/puddle/issues/221)).

## With Docker

```sh
git clone https://github.com/ezp2p/lagoon && cd lagoon
LAGOON_ADDRESS=lagoon.example.org docker compose up -d
docker compose exec lagoon lagoond --link     # the lagoon:// link: give it to your Puddle
```

For voice, set `LAGOON_VOICE=true` and open the same port number for UDP too. `LAGOON_LOCATION` (ISO 3166, such as `AU-WA`)
says where it is to people choosing a server.

It needs its own address and an open TCP port, 443 unless you set another (`LAGOON_PORT`, and then say it in the address
too). Outside a container, listening on 443 needs root or `setcap cap_net_bind_service=+ep lagoond`. It makes a self-signed certificate; nothing checks it, since everything it
carries is sealed to keys.

## Commands

| | |
|---|---|
| `lagoond` | run it |
| `lagoond --link` | a one-time link to register it with your Puddle; an older one stops working |
| `lagoond --status` | its id and which Puddle owns it |
| `lagoond --release` | forget its owner, so another Puddle can register it |

Settings are in [`lagoon.yaml.example`](lagoon.yaml.example), or the environment.

## Build and test

Needs CMake, a C++20 compiler, OpenSSL 3 and libyaml. The Pool library, storage and HTTPS are the protocol repository's,
built from the submodule `third_party/protocol`. The tests also fetch Puddle, to talk to a real one;
`-DLAGOON_BUILD_TESTS=OFF` builds `lagoond` without it. In a checkout from before 2026-12-29, run
`git submodule update --init` once after pulling.

```sh
git clone --recurse-submodules https://github.com/ezp2p/lagoon && cd lagoon
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel 4
ctest --test-dir build
```

A change to what is kept in the data folder reads every older form and adds a fixture: `tests/lagoon_test.cpp`,
"upgrades".

## Contributing

Read the [contributor guide](https://github.com/ezp2p/website/blob/dev/src/wiki/about/contributing.md). Branch from
`dev` and open the pull request into `dev`. `master` takes only `dev` or `hotpatch/*`.
