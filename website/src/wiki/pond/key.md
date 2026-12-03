---
title: "Replacing a Pond's key"
nav_order: 19
---

You can give your Pond a new key without anyone joining again. Do this if you think someone has copied the old one.

You need a **backup key** for this. Make it now, before anything goes wrong.

## Make the backup key

1. Run:

   ```sh
   pondctl key backup
   ```

2. Write down the backup key it shows. It is shown only once, and the Pond doesn't keep it.
3. Type `yes`.
4. Restart the Pond. It tells members' Puddles that it has a backup key.

Keep the backup key somewhere other than the server. Anyone with both keys can take over your Pond.

In Docker, start the command with `docker exec -it pond`.

## Replace the key

1. Run:

   ```sh
   pondctl key replace
   ```

2. Type the backup key.
3. Write down the **new** backup key it shows. The old one no longer works.
4. Type `yes`.
5. Restart the Pond.
6. Make new invite links. The old ones no longer work.
7. Back up `pond.key` and `pond.keys` again.

Your Pond keeps its id, members, channels and messages.

If someone broke into your server, fix that first. Otherwise they can copy the new key too.

## What members notice

Nothing. Their Puddles check that the backup key approved the change, then use the new key. A Puddle that was off does this the
next time it connects.

An older Puddle can't follow the change. Update it, and it carries on.

## If a key is lost

| What is lost | What happens |
|---|---|
| The backup key | The Pond works, but its key can't be replaced. |
| `pond.key` | Put it back from a backup. If you have no copy, the Pond is gone, even if you have the backup key. |

## Limits

- **Before the backup key:** a Puddle remembers the backup key the first time it hears of one. If someone already has your Pond's
  key and takes over its address, they can fool Puddles that haven't heard yet.
- **Old messages:** replacing the key doesn't undo what someone read or copied before.
- **A Puddle that changes its own keys while it is off,** and misses a Pond's change too, can't connect. Give that person a
  new invite link.
