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

**Decided:** the people who created the Pool keep a global administrator permission that no later role or permission can
affect. A removed administrator can't backdate a change.

**Built so far:** the creator is above every Auth Puddle, and each Auth Puddle above those they appoint. Roles and named
permissions, copying Pond roles, come later.

## How does a Pool look in the app?

**Decided:** like a Pond, with no badge. Its About section says whether it is a Pond or a Pool. Not built yet.
