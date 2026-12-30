---
title: "Scaling a Pond"
nav_order: 16
---

One `pondd` and a MariaDB are a whole Pond, and for most that is all there is to run. A big one can run several `pondd`
processes behind a load balancer, for instance on Kubernetes with a horizontal pod autoscaler. Any of them answers any
request, so no sticky sessions are needed.

## What it takes

- **MariaDB**, one, shared by all. It does not grow with the autoscaler. Each `pondd` opens up to
  `database.connections` (16) connections, so raise `max_connections` (151) before running more than about eight.
- **Redis or Valkey**, 6.2 or later, named in `pond.yaml`. We test with Valkey and recommend it. It holds only what is on
  its way: direct messages being relayed, who is following, joins half done, rate limits, and who is in voice. Nothing in
  it needs keeping, but set `maxmemory-policy noeviction`. TLS to it isn't supported, so keep it on a private network.
- **One data folder** for all: the Pond's key, certificate, files and pictures. On Kubernetes, a ReadWriteMany volume.
- **Voice on voice servers.** Voice rooms live in one process's memory, so with `redis` the Pond's own voice is off. Add
  one or more [voice servers](/wiki/pond/design/voice/) with `pondctl voice add`. They are not autoscaled.

```yaml
redis:
  host: valkey.example.org   # looked up once, when pondd starts
  port: 6379
  password: secret           # if it asks for one; username too, for ACLs
  database: 0
```

Several Ponds may use one Redis: each keeps its keys under its own id.

## On Kubernetes

[`apps/pond/dist/kubernetes`](https://github.com/ezp2p/puddle/tree/dev/apps/pond/dist/kubernetes) in the repository has `pond.yaml`
(the Pond, Valkey, MariaDB and the autoscaler) and `voice-server.yaml`. Set the address, the name, the database password
and a ReadWriteMany storage class, then:

```sh
kubectl apply -f pond.yaml
kubectl exec deploy/pond -- pondctl invite create
```

A probe can only ask whether the port answers: every unsigned HTTP request is "not found".

## Moving a running Pond to several

Nothing is recreated: the database and the data folder stay as they are.

1. Start Redis or Valkey.
2. Add `redis:` to `pond.yaml` (the container writes `pond.yaml` only on a first start, so add it by hand).
3. If the Pond has voice channels, add a voice server.
4. Restart `pondd`, then start more.

Stop every `pondd` before starting a version from before this feature, and don't run one beside newer ones.

## Worth knowing

- A Pond with a [wrapped key](/wiki/pond/locking/) needs each `pondd` unlocked: give them `unlock_secret_file`.
- `pondd` processes upgrade the database one at a time, so they may start together. A rolling update works while the
  older processes keep running; an older one that restarts after the database was upgraded won't start.
- If Redis stops answering, messages and reading go on, but slowly, and direct messages and typing don't get through
  until it is back. Each `pondd` then keeps its own rate limits.
