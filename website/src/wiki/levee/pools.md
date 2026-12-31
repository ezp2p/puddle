---
title: Pools, voice and backups
nav_order: 25
---

Besides relaying, a Levee can seed your [Pools]({{ '/pools/' | relative_url }}), carry their voice channels and keep
your Puddle's backups. Its admin decides which of these it may do, with `roles` in `levee.yaml`
([Reference](/wiki/levee/reference/#levee-yaml)); you choose what it does for you in Puddle. This was a program of its
own, Lagoon, until it became part of Levee.

## Turn it on

On the server, set what the Levee may do (the default is `[relay]` alone), restart it, and ask it for a link:

```yaml
    environment:
      LEVEE_ADDRESS: 203.0.113.7
      LEVEE_ROLES: relay,seed,voice,store
      LEVEE_LOCATION: AU-QLD        # where a voice server says it is
```

```sh
docker compose up -d
docker compose exec levee leveectl link
```

In Puddle, open **Settings → Levee**, paste the link under **Your Levees** and choose **Add**. The link works once.

- **Relay through it**: a Puddle relays through one Levee at a time. Your others can still seed and keep backups.
- **Pools**: switch on the Pools it should hold. Founders decide whether other members may add their own Levee.
- **Keep backups on it**: Puddle backs up there once a day.

## Backups

A backup is sealed with your recovery phrase before it leaves your computer, so the Levee can't read it. The Levee keeps
the newest few from each device (`store: {keep}`, 3 by default). On a new computer, the phrase and the Levee's link are
all you need:

```sh
puddled --restore --from 'levee://…'
```

## What it can read

Nothing that members write. It holds no Pool key, so names, messages and files stay encrypted on it, and it checks what
it is given against signatures and hashes, which needs no key. It does see who the members are, who wrote when and in
which channel, how big things are, the addresses of seeders, and the network address of whoever connects to it.

## Coming from a Lagoon

Copy the Lagoon's data folder to `node/` inside the Levee's data folder, give the Levee the Lagoon's address and port,
and switch on the same roles (`seed`, `voice`). It keeps its key, its owner and its Pools, so nothing has to be added
again.

What it says to your Puddle is [protocol part 14](/wiki/protocol/lagoon/).
