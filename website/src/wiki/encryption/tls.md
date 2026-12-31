---
title: TLS
nav_order: 10
---

**TLS is transport only.** Every Puddle, Pond and Levee speaks HTTPS, but nothing in the protocol names, pins, remembers,
compares or signs over a certificate. Any certificate works: the self-signed one a program makes for itself, Let's
Encrypt, a reverse proxy's, or one that changes every hour.

That was a decision, not an accident ([Decisions: Streams](/wiki/decisions/streams/), and the protocol's
[Sealing](/wiki/protocol/sealing/#why)). An earlier design signed every answer over the certificate the responder
served. It broke behind every reverse proxy (the proxy shows its own certificate, so every answer looked intercepted)
and on every Let's Encrypt renewal. Now who answers is proven by signatures, and what is said is sealed to the far end
([End to end](/wiki/encryption/end-to-end/)), so the certificate has nothing left to prove.

## What TLS still does

- **Hides everything from the network in between**: routes, headers, sizes inside the stream, who is asking which
  address for what. Sealing hides bodies from whoever *terminates* TLS; TLS hides the rest from everyone else.
- **Carries the one unsealed request.** Someone who types a bare address (`home.example.org`, no `k=` key in a link)
  can't seal their first friend request, because they don't have the recipient's key yet. That one `access` request is
  protected by TLS alone. The app always hands out links that carry the key, so this is rare.

What TLS doesn't do any more: decide whether you reached the right Puddle. A certificate is never checked against
anything, so a wrong or forged one changes nothing. Someone in the middle with their own certificate can drop or delay
requests, but can't read them (they're sealed) or forge answers (there's no valid receipt).

## Who holds which certificate

| Program | Certificate | Where |
|---|---|---|
| **Puddle** | self-signed, made when it is set up | `cert.pem`, `key.pem` beside `puddle.yaml` (`/data` in Docker) |
| **Pond** | self-signed, made by `pondd` | its `data_dir` |
| **Levee** | self-signed, made by `leveectl init` | its `data_dir` |
| **A reverse proxy** in front of any of them | whatever it has: usually Let's Encrypt | the proxy's own configuration |

A backup doesn't carry the certificate ([Backups](/wiki/puddle/design/backup/)): a restored Puddle makes a new one, and
nobody notices, because nobody was looking at it.

When a Puddle, Pond or Levee calls out over HTTPS, it accepts any certificate. That isn't laxness: the request is sealed
to the key it expects at the far end, and only a receipt signed by that end counts as an answer.

## Reverse proxies

Pond and Levee are meant to sit behind Apache, nginx, Caddy, Traefik, a Kubernetes ingress or Cloudflare, and a Puddle
can too. The proxy terminates TLS with its certificate, then opens its own HTTPS connection to the program behind it
(which always speaks TLS; the proxy needn't check that certificate).

```
friend's Puddle ──TLS (proxy's cert)──▶ reverse proxy ──TLS (self-signed)──▶ Pond / Levee / Puddle
                  sealed body inside                    same sealed body, untouched
```

What a proxy needs, whichever program is behind it:

- **Pass the path and query exactly as sent** (Apache: `ProxyPass … nocanon`). Requests are signed over them; a proxy
  that rewrites `%2F` or reorders a query breaks the signature.
- **Keep `Host`**, and say where the request came from (`X-Forwarded-For`). A Levee trusts that header only from its
  `trusted_proxies` (Docker's private ranges by default).
- **Don't buffer, and wait.** Events are long polls: `proxy_request_buffering off` and a read timeout of at least 75
  seconds in nginx.
- **Leave UDP out.** Calls and voice channels don't go through the proxy (below); their ports are published directly,
  beside it.

Renewing the proxy's certificate needs nothing from anyone: no restart, no deploy hook, no shared key.

Setup examples: [Pond behind a proxy](/wiki/pond/docker/#behind-a-reverse-proxy),
[Levee behind a proxy](/wiki/levee/installation/#behind-a-reverse-proxy).

### What the proxy sees

Whoever terminates TLS, an honest proxy included, sees:

- which route is asked for (`POST /stream/v1/events`), when, and how often;
- body sizes and status codes;
- the signature header: the sender's id and which key signed.

It does **not** see bodies (sealed), and can't change or forge them (signed). Hiding routes too, behind one sealed
endpoint, was considered and left for later: proxies would lose the ability to route and log by path, and the bodies are
what matter ([Sealing, open decision 3](/wiki/protocol/sealing/#open-decisions)).

## Puddles, Levees and Ponds

**Puddle to Puddle.** Each Puddle listens on its HTTPS port (8443 by default) with its self-signed certificate, or
behind a proxy. Every request between friends is signed and sealed; every answer carries a signed receipt and is sealed
back.

**Puddle behind a Levee.** The Levee is the Puddle's public address. Friends reach the Levee (usually through a proxy
with a real certificate); the Puddle connects **out** to the Levee over HTTPS and takes what came in. The Levee passes
sealed requests through, or spools them while the Puddle is away, without being able to read them. Certificate pinning
between the two was dropped once sealing arrived ([Decisions: Levee](/wiki/decisions/levee/)).

**Puddle and Pond.** The Pond may be behind a proxy with any certificate. Members seal what they send to the Pond's
`seal_key` (in the invite link and `/pond/v1/info`), and check its signed receipts. The Pond reads what members send
it, because it is the Pond; see [End to end](/wiki/encryption/end-to-end/#ponds).

**Phones.** A phone reaches its Puddle at the same address friends use, Levee or proxy included. It signs with its
device key and seals to the Puddle's key, so the certificate on the way doesn't matter.

**The owner API.** The desktop app talks to its own Puddle on `127.0.0.1`, over the same HTTPS port, with the owner token
read from a file. That never leaves the machine.

## Calls and voice: DTLS, not this TLS

Calls between Puddles, and voice channels on a Pond, use WebRTC: ICE, then **DTLS-SRTP** over UDP. Each side's DTLS
certificate is made for that session, and its fingerprint travels inside the signed call offer or answer, so it is checked,
and tied to the caller's keys, unlike the HTTPS certificate. A Levee's TURN relay and a Pond's voice port carry that UDP
directly, never through the HTTPS proxy. A Levee relaying a call sees sizes and timing, not sound. A Pond's voice channels
are readable by the Pond for now (as text is); encryption only members can undo is
[ezp2p/pond#48](https://github.com/ezp2p/pond/issues/48).
