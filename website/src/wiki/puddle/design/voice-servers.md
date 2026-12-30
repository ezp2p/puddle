---
title: "Voice servers"
nav_order: 27
---

**Status:** built, not yet merged or released ([ezp2p/lagoon#12](https://github.com/ezp2p/lagoon/issues/12)). The wire
is in [Pools](/wiki/protocol/pools/#voice-rooms) and [Ponds](/wiki/protocol/ponds/#voice-servers).

A **voice room** is a voice channel as a Pond has it today: people drop in and talk, with cameras, shared screens and
the channel's text and files beside it. A **voice server** forwards the room's media, so that each member sends their
own only once. Ponds have one built into `pondd` ([Voice channels](/wiki/pond/design/voice/)). This adds them for Pools,
and lets a Pond's run somewhere else.

## No new program

| Program | Roles |
|---|---|
| `lagoond` | seed a Pool, carry its voice, or both |
| `pondd` | host a Pond (with its voice, as now), or be only the voice server for a Pond |

An upgraded Lagoon or Pond does what it did before until its operator changes its settings.

## One forwarder, shared

The forwarder is in [`ezp2p/protocol`](https://github.com/ezp2p/protocol) (`voice/`), and `pondd` and `lagoond` both use
it.

- It is a library of its own, beside `libpuddle-proto`. That one needs only OpenSSL, and programs that carry no voice
  (Levee) shouldn't have to build libdatachannel.
- It holds what both do the same: connections on one UDP port, slots, the `frames` data channel, camera and screen
  tracks, `watch`, deadlines and rate limits.
- It holds nothing that is one program's own: no HTTP routes, no database, no permissions. The program says who may
  join which room and what they may send, and is told who is in it. A room is an opaque id.
- What goes over the connection doesn't change, so a Puddle joins either kind of room with the same code.

## Pool rooms

- The Lagoon is listed in the Pool as a voice server with an event of its own (`voice.add`), not `node.add`: a Lagoon
  that only carries voice must not be taken for a seed node, also by an older Puddle. Who may add one follows the rule
  for adding a Lagoon.
- A voice-only Lagoon keeps the Pool's admin log, to know who is a member, and no messages or files.
- A member's Puddle joins with a request under `/pool/v1/`, signed and sealed like the others. The Lagoon checks
  membership, and lets go of anyone removed or banned.
- Members connect to the server only, so they don't see each other's addresses.
- A Pool voice channel always uses a voice server. Rooms without one (a mesh of up to 8,
  [ezp2p/puddle#65](https://github.com/ezp2p/puddle/issues/65)) are not built.

### Encryption

A Lagoon is blind, so it must not hear a room. Members seal their frames with keys derived from the Pool key, which the
Lagoon never has ([the format](/wiki/protocol/pools/#voice-rooms)). When the Pool key changes (someone is removed), the
room moves to the new one. The Lagoon still sees who is in a room, when, how much they send, and their addresses.

## Pond voice servers

The Puddle still talks only to its Pond. The Pond checks permissions, hands the Puddle's offer to the voice server and
returns the answer, which names the voice server's address. Moderation stays in the Pond and is passed on.

- A voice-only `pondd` (`voice_only: true`) needs no database. `pondd --voice-link` prints the link to give the Pond
  (`pondctl voice add`), and every request between them is sealed with the secret in it
  ([the wire](/wiki/protocol/ponds/#voice-servers)).
- A Pond may have its built-in voice and any number of voice servers. Each voice channel has its own choice.
- A Puddle that predates this joins such a room as any other: it needs no update to talk, only to choose servers.
- A Pond, and its voice servers, hear its voice channels. [ezp2p/pond#48](https://github.com/ezp2p/pond/issues/48)
  would change that.

## Where a server is

Whoever runs a voice server may set its location, as an [ISO 3166-2](https://www.iso.org/iso-3166-country-codes.html)
code: country and state or region, such as `AU-WA` or `AU-NSW`. The app shows it wherever a server is chosen or a room
is shown. States are fine enough; cities aren't recorded.

## Behind a Levee

As for Pond voice now: through the Levee's relay, unless the owner lets that Pond or Pool connect directly
([ezp2p/puddle#206](https://github.com/ezp2p/puddle/issues/206)).

## Upgrading

Pools gain a voice channel kind and the events that list a voice server. Older Puddles keep events they don't know, and
must go on showing the channel as a text channel. Ponds gain the list of voice servers and each channel's choice; a Pond
upgraded without them keeps its built-in voice.

## Choosing a server

A voice channel says which server it uses, set by whoever manages channels:

| Choice | The room uses |
|---|---|
| Any available (the default) | any of the listed servers |
| A country (`AU`) | any server whose location is in it |
| A state (`AU-WA`) | any server with that location |
| One server | that one |

A conversation can't span servers yet, so everyone in a room is on the same one. A Pond knows who is where and picks
for everyone. A Pool has nobody to pick: each member orders the servers that match by a hash of the channel and the
server, asks them in that order who is in the room, and joins the one that has people, or else the first that answers.
