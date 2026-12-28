---
title: Threat model
nav_order: 20
---

What Puddle protects you from, what it doesn't, and what it must not be used for.

## Not for emergency calls

**Puddle cannot call emergency services, and we don't plan to support it.** It is not a phone service. Keep a phone
that can reach your local emergency number.

## What it is for

Puddle is meant to replace SMS and phone calls between people, and its security is measured against those. A phone
carrier can read your text messages and listen to your calls. Your carrier, your internet provider or a Levee can't do
either with what you send through Puddle: messages and calls are encrypted on the way, and what a Puddle keeps is
encrypted on disk.

## What it is not

Puddle is **not a high-assurance secure messaging application**. It is not built to withstand a nation-state
adversary: a government that watches the network, targets your devices or compels people to help. If that is who you
are worried about, don't rely on it.

It also does not protect you from:

- **Someone in control of your unlocked device**, including malware running as you.
- **The people you talk to.** They can keep, copy and pass on what you send them.
- **Being seen to communicate.** Whoever carries your traffic can see who you talk to, when and how much. Friends you
  connect to directly learn your network address.
- **Being recognised from one place to another.** You have one user id everywhere: with friends, in groups, and in every
  Pond and Pool. People who share two of those places with you, or compare notes, can tell it is you, even if you show
  them different profiles. If that is a risk for you, run a separate Puddle for what must not be linked. This is
  [a choice we made](/wiki/decisions/identity/), and you can argue with it in a
  [GitHub issue](https://github.com/ezp2p/puddle/issues).
- **A stolen key**, until you change your keys. Someone who also recorded your traffic could open it.

The stronger protections we thought about, and why we left them out, are in
[Protections we considered and left out](/wiki/encryption/considered/).
