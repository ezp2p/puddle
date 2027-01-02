# levee

The public side of one Puddle. Your Puddle connects **out** to its Levee and needs no open ports. Everyone else
reaches your Puddle at the Levee's address. While your Puddle is on, what they send passes straight through. While it
is off, what needs no answer waits at the Levee and is handed over when it comes back. Everything the Levee carries is
sealed end to end, and it signs nothing in your name.

One Levee relays for one person: several of their devices can be attached at once, each a whole Puddle. If its admin
allows it (`roles`), it can also seed their Pools, carry voice and keep their backups and a copy of their history, neither of which it can read. It is a headless daemon with a
config file and a data folder: no database, no app.

## Docs

On the website wiki:

- [Installation](https://www.ezp2p.org/wiki/levee/installation/): with Docker or building it yourself, its ports, and
  running behind a reverse proxy (Apache and nginx)
- [Binding a Levee](https://www.ezp2p.org/wiki/levee/binding/): joining it to your Puddle
- [Reference](https://www.ezp2p.org/wiki/levee/reference/): what it does, every setting in `levee.yaml`, every
  `leveectl` command, the data folder and the tests
- [Pools, voice and backups](https://www.ezp2p.org/wiki/levee/pools/)
- [Protocol part 06](https://www.ezp2p.org/wiki/protocol/levee/): what a Levee says on the wire, and the
  [decisions](https://www.ezp2p.org/wiki/decisions/levee/) behind it

Work still to do is on the [project board](https://github.com/orgs/ezp2p/projects/1).

## Quick start

```sh
git clone https://github.com/ezp2p/puddle && cd puddle/apps/levee
LEVEE_ADDRESS=levee.example.org docker compose up -d
docker compose logs levee                   # the levee:// link: paste it into your Puddle, Settings → Levee
```

## Build and test

From the root of the repository. Needs CMake, a C++20 compiler, OpenSSL 3, jsoncpp, yaml-cpp and libyaml. Drogon and
libdatachannel are fetched and built the first time.

```sh
scripts/build.sh levee                      # build/levee/apps/levee/leveed and leveectl, then the tests
```
