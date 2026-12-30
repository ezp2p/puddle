# Nimbus

The server for Puddle and Pond: the always-on part of ezp2p.

**Status: being designed, no code yet.** What Nimbus does, and what moves into it from Puddle and Levee, is still being
decided. The discussion started in [ezp2p/puddle#42](https://github.com/ezp2p/puddle/issues/42) (encrypting data at
rest).

## The idea

- **Puddle** is the client: the desktop app and the phone app.
- **Nimbus** is the server those clients use. It is always on, and keeps what it holds encrypted so that whoever runs it
  can't read it: someone can host a Nimbus for their family without being able to read their messages.
- **"Just run Puddle on your laptop"** still works: the Puddle app can start a Nimbus of its own, in the background.
  Later the same data can move to a dedicated Nimbus on a server, or someone can run only a Nimbus from the start.

## Layout

- `third_party/protocol`: the Puddle Protocol ([`ezp2p/protocol`](https://github.com/ezp2p/protocol)), as a submodule,
  as in Puddle, Pond and Levee.

Design notes and decisions go on the [wiki](https://www.ezp2p.org/wiki/); work is tracked as issues on the
[project board](https://github.com/orgs/ezp2p/projects/1).

## Branches

Work goes into `dev` by pull request. `master` takes only `dev` or `hotpatch/*`.
