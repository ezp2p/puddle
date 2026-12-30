---
title: Feature roadmap
description: What Puddle, Pond, Levee, Pools and Drip can do today, what is being built, and what is planned.
permalink: /features/
layout: features
lede: What works today, what's being built, and what's planned.

# The statuses a feature can have, in the order the legend shows them.
# Each feature below uses one of these ids.
statuses:
  - id: done
    label: Done
  - id: in-progress
    label: In progress
  - id: planned
    label: Planned
  - id: idea
    label: Idea

# One group per program. Each feature has a name and a status; notes are optional
# and may use Markdown. Features show in the order they're written here.
groups:
  - title: Puddle
    url: /puddle/
    features:
      - name: Direct chats
        status: done
        notes: Signed messages delivered straight to each person.
      - name: Group chats
        status: done
      - name: Edits and deletions
        status: done
      - name: Files
        status: done
        notes: Fetched in checked chunks from whoever has them.
      - name: Voice and video calls
        status: done
      - name: Profiles
        status: done
        notes: A different name, picture and blurb for each person.
      - name: Recovery phrase and key rolling
        status: done
      - name: "`puddled` (no window) and Docker image"
        status: done
      - name: End-to-end encryption between Puddles
        status: done
        notes: Every message is sealed to the receiving Puddle's key; nothing in between can read it.
      - name: Encrypting chats and keys on disk
        status: planned
        notes: Nothing is encrypted at rest yet. Use your system's disk encryption meanwhile.
      - name: Joining Ponds
        status: done
      - name: Running behind a Levee
        status: done
        notes: In the app (Settings → Levee) and in `puddled`.
      - name: Phone client
        status: planned
        notes: Connects back to your own Puddle; hosts nothing.

  - title: Pond
    url: /pond/
    features:
      - name: Text channels
        status: done
      - name: Invite links
        status: done
        notes: Limited by number of uses and by expiry.
      - name: "`pondctl` admin tool"
        status: done
      - name: Roles
        status: done
        notes: Permissions, colours and an order, for the whole Pond and for each channel.
      - name: Invites and moderation from the app
        status: done
        notes: Operators and administrators make and revoke invites, and mute members.
      - name: Direct messages between members
        status: done
        notes: Relayed by the Pond, sealed end to end, never kept.
      - name: Editing and deleting messages
        status: done
      - name: Pages and a banner
        status: done
      - name: Voice
        status: done
        notes: Including voice moderation, and through a Levee.
      - name: Files
        status: planned

  - title: Pools
    url: /pools/
    features:
      - name: Design
        status: in-progress
        notes: "Tracked in [ezp2p/puddle#52](https://github.com/ezp2p/puddle/issues/52) and the [Pools project](https://github.com/orgs/ezp2p/projects/2)."
      - name: Creating, inviting, joining and leaving
        status: planned
        notes: "[ezp2p/puddle#56](https://github.com/ezp2p/puddle/issues/56). Any online seeder can let an invitee in."
      - name: Auth Puddles and roles
        status: planned
      - name: Channels synced between members
        status: planned
      - name: Seeders and gossip
        status: planned
        notes: Only seeders show their address; everyone else connects out to a few of them.
      - name: Files
        status: planned
      - name: Voice and video
        status: planned
        notes: A mesh, about 8 people per voice channel.
      - name: End-to-end encrypted content
        status: idea

  - title: Levee
    url: /levee/
    features:
      - name: Fixed address for a Puddle behind a router
        status: done
        notes: Your Puddle connects out to the Levee and needs no open ports.
      - name: Passing traffic through while your Puddle is on
        status: done
      - name: Holding messages while your Puddle is offline
        status: done
        notes: The sender gets a custody receipt, and both ends are told if the Levee gives up on one.
      - name: Sending out through the Levee
        status: done
        notes: Nobody you talk to learns your home address.
      - name: Files left for friends
        status: done
        notes: Encrypted under keys the Levee never sees.
      - name: Calls through the Levee's relay
        status: done
      - name: Several Levees
        status: done
        notes: One relays; the others can seed Pools or keep backups.
      - name: Seeding Pools and carrying their voice
        status: done
        notes: "[Pools, voice and backups](/wiki/levee/pools/)."
      - name: Keeping your Puddle's backups
        status: done
        notes: Sealed with your recovery phrase, which is all a new computer needs.
      - name: Behind a reverse proxy
        status: done
      - name: Docker image
        status: done
        notes: "`ghcr.io/ezp2p/levee:dev`. [Installing a Levee](/wiki/levee/installation/)."
      - name: "Wire protocol: part 06"
        status: done
        notes: "[Part 06 of the Puddle Protocol](/wiki/protocol/levee/)."
      - name: Releases from master
        status: planned
        notes: For now Levee is built from the `dev` branch.

  - title: Drip
    url: /drip/
    features:
      - name: Design
        status: idea
        notes: "Early notes in [part 07 of the Puddle Protocol](https://github.com/ezp2p/protocol/blob/master/spec/07-drip.md)."
      - name: Hosting your own feed
        status: idea
        notes: Posting creates posts on your own device.
      - name: Adding people over a stream
        status: idea
      - name: Pulling the feeds you follow down to your device
        status: idea
      - name: Choosing what you share, and with whom
        status: idea
      - name: Keeping your feed reachable with a Levee
        status: idea
---

## Developers Notes

I wanted to add a note because the above I'm generating with an LLM to align 
with our Github Issues.

I've been doing a lot of documentation and decision making with the help of LLMs
because noone really wanted to help out with 'just another chat app'. All of the 
original discussion points were commited to markdown in git, but I've been 
getting Claude to pump into [https://github.com/orgs/ezp2p/projects/1].

As you can see, there are a lot of micro decisions that need to be made, and 
Claude doesn't always come up with the best ideas.

Right now I am focused on making it usable. That means:

1. You run a Puddle
2. You can connect to that Puddle from your phone, laptop, etc.
3. Your Puddle can connect to other Puddles
4. Your Puddle can connect to Ponds
5. Voice and video calls just work, no optimizations

Those are the primary points of interest right now, and I have a very limited 
amount of AI tokens to pump into this.

If you want to contribute, please pick an issue and submit a PR for it.

You are absolutely welcome to vibe code anything you want and submit it.

## Usability Notes

While not all features are implemented, there are some fun ones that might give
you an idea of direction while you use Puddle.

As it stands, you can absolutely install Puddle, forward some ports and start 
chatting to friends peer-to-peer. 

You can also host and join Ponds.
