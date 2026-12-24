---
title: Protections we considered and left out
nav_order: 50
---

Puddle is meant to replace SMS and phone calls, and our security choices are measured against those. Your carrier can
read your text messages and listen to your calls; it can't do either with what you send through Puddle.

Puddle is not a **high-assurance** messenger, built to withstand a **nation-state adversary**: a government that
watches the network, targets your devices or compels people to help. If that is who you are worried about, don't rely
on it.

Some stronger protections came up along the way. This page records what each one would have hidden and why we didn't
build it. None of it is ruled out for good.

## The shape of your data folder

*What still shows:* someone with a copy of your data folder can't read messages or names, but can see how many chats,
files and Ponds there are, which days each chat was busy, when your friends list or settings changed, and how big
every file is.

*What would hide it:* padding files up to standard sizes, keeping a week or month in one file, or putting everything
in one large container.

*Why not:* each costs disk space or writing speed, and your devices compare history a day at a time to work out what
to copy. What shows is when you were active, not what you said.
([ezp2p/puddle#154](https://github.com/ezp2p/puddle/issues/154), decided 2026-12-24)

## A second layer of encryption on each message

*What it was:* a draft in which the author's Puddle encrypts the text itself, on top of encrypting it for the trip.

*Why not:* a direct or group message already goes from its author straight to each reader, sealed to that reader, and
is stored encrypted. Nothing in between can read it, so the second layer would add work and size for no real gain.
It would not have covered Pond channels. (Decided 2026-12-24)

## Forward secrecy and a key for each chat

*What it would do:* limit how much someone could open if they stole your key and had also recorded your traffic.

*Why not, for now:* one encryption key per Puddle is much simpler, and a key per chat doesn't stop a member passing
on what they can read. Rolling your keys limits the damage to what was sent to the old ones.
([End to end](/wiki/encryption/end-to-end/))

## Hiding who talks to whom, and when

*What still shows:* a Levee, a Pond or a proxy sees who a request is from, when, how big it is and which kind it is.

*What would hide it:* sending everything through one address with the route sealed inside, hiding the author from a
Pond ("sealed sender"), padding, and sending in batches on a timer.

*Why not:* proxies need the route to do their job, a Pond needs the author to limit floods, and padding and batching
cost bandwidth and speed. ([Sealing](/wiki/protocol/sealing/), [Letters](/wiki/protocol/letters/))

## Catching changes to your data folder

*What still shows:* someone who can write to your data folder can't read it or forge a message, but could delete
records or put back an older copy without being noticed.

*Why not yet:* it matters most when someone else holds your history, so it will be looked at again with the Nimbus.
([At rest](/wiki/encryption/at-rest/#a-changed-data-folder))
