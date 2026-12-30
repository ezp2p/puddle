---
title: Pond
nav_order: 0
---

A [Pond]({{ '/pond/' | relative_url }}) is a community server that people join from their Puddle.

- [Moving a Pond]({{ '/wiki/pond/moving/' | relative_url }}): to a new address, without anyone joining again.
- [Installation]({{ '/wiki/pond/installation/' | relative_url }}): with Docker (the easy way), or building it yourself.
- [Ports]({{ '/wiki/pond/ports/' | relative_url }}): which ports a Pond uses, what each carries, and running behind a
  reverse proxy.

- [Docker]({{ '/wiki/pond/docker/' | relative_url }}): the Pond's containers, and what is kept where.
- [Scaling]({{ '/wiki/pond/scaling/' | relative_url }}): several `pondd` processes, with Redis or Valkey, on Kubernetes.
- [Design]({{ '/wiki/pond/design/' | relative_url }}): how a Pond works, with direct messages, voice channels, and the
  protocol it speaks.

The routes are in the [repository](https://github.com/ezp2p/puddle/tree/dev/apps/pond) (`apps/pond/api/pond.yaml`).
