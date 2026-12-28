# lagoon

A dedicated seed node for [Pools](https://www.ezp2p.org/wiki/pools/): a headless daemon that keeps a Pool's content
and serves it to members, so that their own Puddles are spared. The protocol calls this a **pool node**. It holds no
Pool keys, so it can't read the names, messages or files it carries.

**Not built yet.** There is no code here to run. The open design questions are in the
[issues](https://github.com/ezp2p/lagoon/issues).

## Docs

On the website wiki:

- [Protocol: Pools](https://www.ezp2p.org/wiki/protocol/pools/): how members' Puddles and pool nodes sync a Pool
- [Pool decisions](https://www.ezp2p.org/wiki/decisions/pools/)

## Contributing

Read the [contributor guide](https://github.com/ezp2p/website/blob/dev/src/wiki/about/contributing.md). Branch from
`dev` and open the pull request into `dev`. `master` takes only `dev` or `hotpatch/*`.
