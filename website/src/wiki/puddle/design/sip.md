---
title: "SIP (idea)"
nav_order: 95
---

**An idea, not built and not planned for a release** ([ezp2p/puddle#195](https://github.com/ezp2p/puddle/issues/195)).

A VoIP or SIP provider would give a Puddle a real phone number, so its owner could make and receive ordinary phone
calls from Puddle.

## Why

It is **for people who are remote or get poor phone coverage where they are**. An internet connection is often far
easier to come by than a usable phone signal: home broadband such as the NBN, Starlink, or mobile data. SIP would give
those people a more reliable phone service over the internet they already have, without depending on their phone
reaching a tower for calls.

It is not meant to turn Puddle into a phone company, and it doesn't change what Puddle is for
([Threat model](/wiki/about/threat-model/)).

## Limits to keep in mind

- **Emergency calls are not supported.** Whether a SIP number could carry them depends on the provider and each
  country's rules, especially for working out where the caller is. That is undecided.
- **Calls to ordinary phone numbers are not end-to-end encrypted.** The provider and the phone network can hear them,
  and the app should say so.
- **An iPhone would not ring while Puddle is closed**, since we don't use Apple push
  ([ezp2p/puddle#190](https://github.com/ezp2p/puddle/issues/190)).
- **Mobile data still comes from a carrier**, on a data-only plan.

## Not worked out

Where SIP would run: in the Puddle, or in the [Levee](/wiki/puddle/design/levee/), which is always on and has a public
address.
