---
title: "Moving a Pond to a new address"
nav_order: 18
---

You can move a Pond to a new address without anyone joining again. Members' Puddles follow it by themselves.

## Steps

1. **Make the new address work.** Point it at your Pond, and leave the old one working too.
2. **List both in `pond.yaml`, the new one first:**

   ```yaml
   address: [new.example.org, old.example.org]
   ```

3. **Restart the Pond.** It tells members about the new address. Invite links you make from now on use it.
4. **Wait about a week** with both addresses working. Puddles that are off learn about the move the next time they connect.
5. **Remove the old address** from `pond.yaml`, restart the Pond, and turn the old address off.

Keep the same `pond.key`. Members' Puddles know your Pond by its key, not by its address. To change the key, see
[Replacing a Pond's key](/wiki/pond/key/).

## What happens on members' computers

- A Puddle tries the new address before using it. It moves only if the Pond answers there with the same key.
- If the new address doesn't work, the Puddle stays at the old one and tries again about every ten minutes.
- If the address it uses stops working, the Puddle tries the others your Pond told it about.

## If someone misses the move

If a Puddle was off the whole time, and the old address is gone, it can't find the Pond. Give that person a new invite link.
They join again with the same identity.

## Using several addresses

- `address` can list up to 8 addresses that people use. The first one goes in invite links.
- `listen` can list up to 8 IP addresses of the computer that the Pond answers on:

  ```yaml
  listen: [192.0.2.1, "2001:db8::1"]
  ```

- Every address uses the same chat port (`ports.chat`) on the Pond itself. To offer another port, put a reverse proxy in front.
- With several `listen` addresses, voice answers on all of the computer's addresses.
- In Docker, change `address` in `/data/pond.yaml`, then restart the container. `listen` can stay `0.0.0.0`.

An older `pond.yaml` with one `address` or one `listen` works as before.

## Good to know

- The first time you run this version, your Pond tells members the `address` in your `pond.yaml`. If some joined through another
  address, their Puddles will try that one, and move if it works.
- If `pond.yaml` has no `address`, members are told nothing.
- Emptying `address` later doesn't take back what members were told.
