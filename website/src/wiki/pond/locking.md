---
title: "Locking a Pond"
nav_order: 21
---

You can make your Pond wait, locked, each time it starts. Nobody can use it until you unlock it. This is optional.

It protects the Pond's key: someone who copies the server's disk can't pretend to be your Pond. It doesn't encrypt messages or
files. Those are still readable on the disk.

## Turn it on

1. Choose a passphrase:

   ```sh
   pondctl key wrap --passphrase
   ```

2. Don't set `unlock_secret_file`, `POND_UNLOCK_SECRET_FILE` or `POND_UNLOCK_SECRET`. With one of those, the Pond unlocks itself.
3. Restart the Pond. If you start it in a terminal, it asks for the passphrase there instead of waiting.

## Unlock it on the server

```sh
pondctl unlock
```

Type the passphrase. It isn't sent anywhere.

In Docker, start the command with `docker exec -it pond`.

## Unlock it from your Puddle

Set this up once, while the Pond is open. You must be an operator of the Pond.

1. On the server:

   ```sh
   pondctl key allow <your name in the Pond>
   ```

2. In your Puddle, open **Server Settings**, then **Overview**.
3. Under **Unlocking**, choose **Let this Puddle unlock it**.

After that, when the Pond is locked, click the notice at the top of the Pond.

To take it away: `pondctl key disallow <name>`. To see who can unlock it: `pondctl key`.

If you [replace the Pond's key](/wiki/pond/key/), do steps 2 and 3 again.

## What members see

Their Puddles say the Pond is locked, and send nothing until it opens. They may take up to a minute to notice a change.

## Limits

- **Someone with the disk and the network:** if they have a copy of the server's disk and can also redirect your connection, they can
  pretend to be the locked Pond. If you then unlock it from your Puddle, they get the Pond's key.
- **Old copies:** an old copy of `pond.key` still opens with a Puddle you have since disallowed. Replace the Pond's key if that
  matters.
- **If nobody can unlock it:** with no passphrase, secret or allowed Puddle, the Pond can't be opened.
