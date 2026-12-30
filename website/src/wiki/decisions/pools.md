---
title: Pools
nav_order: 65
---

The design is in [Protocol: Pools](/wiki/protocol/pools/). Voice is under [Calls](/wiki/decisions/calls/).

## Who can read a Pool?

**Decided:** only its members. Names, messages and files are encrypted end to end and at rest. Dedicated pool nodes hold
and pass on content they can't read.

## What seeds a Pool on a server?

**Decided:** a Levee with the `seed` role. *(2026-12-30, ezp2p/puddle#237. Before that it was a program of its own,
Lagoon.)* It holds a Pool's data and seeds it, and for Pools nothing else of anyone's Puddle. See
[Pools, voice and backups](/wiki/levee/pools/).

## Who keeps files?

**Decided:** Auth Puddles and pool nodes keep all of them. An Auth Puddle can opt out, for example to take load off their
own computer when a node does it.

## Who is in charge?

**Decided:** **founders**, a level above administrator. Everyone who makes a Pool together is a founder, and every
founder is an administrator. No later role or permission can affect them. A removed administrator can't backdate a change.

**Decided:** no limit on founders, or on anything else unless something requires it. Founders can be added later. There
is no hand-over. A founder holds the authority a Pool without a server needs: what a founder signs stands.

**Built so far:** any founder can make another, which can't be taken back. No one can remove or demote a founder; a
founder can only leave, and the last one can't. Each administrator is above those they appoint. Roles and named
permissions, copying Pond roles, come later.

## How does a Pool look in the app?

**Decided:** like a Pond, with no badge. Its About section says whether it is a Pond or a Pool. Not built yet.
