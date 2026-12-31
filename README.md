# ezp2p

Chat that runs on your own computer, with no servers in the middle. [www.ezp2p.org](https://www.ezp2p.org)

| | |
|---|---|
| [`apps/puddle`](apps/puddle) | Puddle: the app you run, and `puddled`, the same without a window |
| [`apps/pond`](apps/pond) | Pond: a community server |
| [`apps/levee`](apps/levee) | Levee: a server you run for your Puddle (relay, Pool seeding, voice, backups) |
| [`libs`](libs) | what they share, including the protocol library and its test vectors |
| [`website`](website) | the website and wiki |

## Build and test

CMake 3.21+, a C++20 compiler, OpenSSL 3 and libyaml; each program's README lists the rest.

```sh
scripts/build.sh            # everything
scripts/build.sh levee      # one program and what it needs
```

## Downloads and releases

Puddle: the [dev build](https://github.com/ezp2p/puddle/releases/tag/dev-build), or a release. Images:
`ghcr.io/ezp2p/puddle`, `ghcr.io/ezp2p/pond`, `ghcr.io/ezp2p/levee`. A tag like `0.1.0` releases Puddle,
`pond/0.1.0` Pond and `levee/0.1.0` Levee.
