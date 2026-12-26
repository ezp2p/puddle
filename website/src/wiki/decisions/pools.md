---
title: Pools
nav_order: 65
---

The design is in [Protocol: Pools](/wiki/protocol/pools/). Voice is under [Calls](/wiki/decisions/calls/).

## Who can read a Pool?

**Decided:** only its members. Names, messages and files are encrypted end to end and at rest. Dedicated pool nodes hold
and pass on content they can't read.

## Who keeps files?

**Decided:** Auth Puddles and pool nodes keep all of them. An Auth Puddle can opt out, for example to take load off their
own computer when a node does it.

## Who is in charge?

**Decided:** **founders**, a level above administrator. Everyone who makes a Pool together is a founder, and every
founder is an administrator. No later role or permission can affect them. A removed administrator can't backdate a change.

**Built so far:** the founders are named when the Pool is created. No one can remove or demote a founder, another founder
included; a founder can only leave, or hand the place on: they offer it to a member, who may have joined later, and it
moves when that member accepts. The old founder stays an administrator below the founders. Each administrator is above those they appoint. Roles and named permissions, copying
Pond roles, come later.

## How does a Pool look in the app?

**Decided:** like a Pond, with no badge. Its About section says whether it is a Pond or a Pool. Not built yet.
