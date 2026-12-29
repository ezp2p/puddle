---
title: Lagoon
nav_order: 0
---

> **Lagoon is early.** The program is in [`ezp2p/lagoon`](https://github.com/ezp2p/lagoon); registering and managing
> it from Puddle isn't built yet. This page says what it is meant to be, and may change.

A Lagoon is a dedicated seed for [Pools]({{ '/pools/' | relative_url }}): a small program you run on a server, which
keeps a Pool's content and serves it to the Pool's members. The Pool stays available while members' own computers are
off, and their Puddles are spared the work. The [protocol](/wiki/protocol/pools/) calls it a **pool node**.

## How it is meant to work

1. You run a Lagoon on a cloud service or any server that is usually on.
2. The Lagoon prints a one-time `lagoon://` link, which you paste into your Puddle or scan as a QR code. A Lagoon section in Puddle's settings lists your Lagoons, and is where you monitor
   and manage them.
3. From Puddle, you assign a Lagoon to a Pool. It then holds that Pool's content and seeds it.

## What it can read

Nothing that members write. A Lagoon is meant to be **blind**: it holds no Pool key, so names, messages and files stay
encrypted on it. It checks what it is given against signatures and hashes, which needs no key.

It does see what anyone holding a Pool's events sees: who the members are, who wrote when and in which channel, how big
things are, and the addresses of seeders. It also sees the network address of whoever connects to it.

## What it isn't

A Lagoon holds Pool data only, never the rest of anyone's Puddle. It isn't a backup of your Puddle: that is **Nimbus**,
a separate backup node, so you can send your backups to a cloud service and keep your conversations long term.

## Following the work

The code is in [`ezp2p/lagoon`](https://github.com/ezp2p/lagoon), and the open questions are in its
[issues](https://github.com/ezp2p/lagoon/issues). What it says to its owner's Puddle is
[protocol part 14](/wiki/protocol/lagoon/).
