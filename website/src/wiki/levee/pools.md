---
title: Pools, voice and backups
nav_order: 25
---

Besides relaying, a Levee can seed your [Pools]({{ '/pools/' | relative_url }}), carry their voice channels and keep
your Puddle's backups. Its admin decides which of these it may do, with `roles` in `levee.yaml`
([Reference](/wiki/levee/reference/#levee-yaml)); you choose what it does for you in Puddle. This was a program of its
own, Lagoon, until it became part of Levee.

## Turn it on

On the server, set what the Levee may do (the default is `[relay]` alone), restart it, and ask it for a link:

```yaml
    environment:
      LEVEE_ADDRESS: 203.0.113.7
      LEVEE_ROLE_RELAY: 1
      LEVEE_ROLE_SEED: 1
      LEVEE_ROLE_VOICE: 1
      LEVEE_ROLE_STORE: 1
      LEVEE_LOCATION: AU-QLD        # where a voice server says it is
```

```sh
docker compose up -d
docker compose exec levee leveectl link
```

In Puddle, open **Settings → Levee**, paste the link under **Your Levees** and choose **Add**. The link works once.

- **Relay through it**: a Puddle relays through one Levee at a time. Your others can still seed and keep backups.
  Switching it on for another Levee moves all your computers to that one, including one that is off, when it next starts.
  Switch the new one on directly: switching the old one off first leaves your other computers nothing to hear it from.
- **Pools**: switch on the Pools it should hold. Founders decide whether other members may add their own Levee.
- **Keep backups on it**: Puddle backs up there once a day, and keeps a copy of your chats there as they arrive.

## Backups

A backup is sealed with your recovery phrase before it leaves your computer, so the Levee can't read it. The Levee keeps
the newest few from each device (`store: {keep}`, 3 by default). On a new computer, the phrase and the Levee's link are
all you need:

```sh
puddled --restore --from 'levee://…'
```

## The copy of your chats

With backups on, a Levee also keeps a copy of your history that follows along as messages arrive: chats, groups, files,
profiles and your Pools. Each piece is encrypted before it leaves your computer, under a key only your own devices have,
so the Levee can't read it.

In Puddle, **Settings → Levee**, under **Keep a copy of your chats on it**, choose how much: all of it (the default), the
last 7 days, 30 days or year, or switch it off, which deletes the copy there. Days that fall out of the window are
deleted. Your friends list and settings are always kept whole, and so are profile pictures.

Your other devices take from the copy what they missed while the device that had it was off. After restoring a backup, a
Puddle takes everything said since that backup from the copy.

Not in the copy: what is kept at a Pond (its channels and Pond direct messages).

## Snapshots

The Levee's operator can have it write everything it keeps for you (backups, the copy and your Pools) into one `.tar`
file every so often: into a folder, such as another disk, to an S3 bucket, or both. In `levee.yaml`:

```yaml
snapshots:
  dir: /mnt/snapshots        # a folder; leave it out for S3 alone
  every_hours: 24
  keep: 7                    # in each place; 0 keeps all
  s3:                        # leave it out for a folder alone
    endpoint: https://s3.example.com
    region: us-east-1
    bucket: my-levee
    prefix: levee/
    access_key: AKIA...
    secret_key_file: /run/secrets/s3   # or secret_key:, or LEVEE_S3_SECRET_KEY
    # path_style: false      # for bucket.s3.example.com rather than s3.example.com/bucket
    # ca_file: /etc/levee/s3-ca.pem    # for an endpoint with a certificate of its own
```

The endpoint may be anything that speaks S3 (AWS, MinIO, Garage, Cloudflare R2, Backblaze B2). Its certificate is
checked against the system's. `leveectl snapshot` takes one now, and a failed one is tried again in an hour. With Docker,
mount a volume at `dir` that the container's user (10001) can write.

A snapshot needs no key to make and holds nothing readable that the Levee's disk doesn't: what your Puddle sent is still
encrypted. Pools are kept as the Levee keeps them, which is encrypted by their members. It leaves out the Levee's own
keys and everything about relaying, so it is safe to hand to whatever ships it on.

To bring one back, stop the Levee and unpack it into its data folder (`tar -xf levee-….tar -C /data/data`). A Levee that
kept its keys carries on as before. One with new keys knows you as its owner from the snapshot, so `leveectl link` gives
a link that works with `puddled --restore --from`.

## What it can read

Nothing that members write. It holds no Pool key, so names, messages and files stay encrypted on it, and it checks what
it is given against signatures and hashes, which needs no key. It does see who the members are, who wrote when and in
which channel, how big things are, the addresses of seeders, and the network address of whoever connects to it.

Of the copy of your chats it sees how many pieces there are, what sort each is (a day of a chat, a file's piece, and so
on), how big, and when they change. Not which chat, which day, who is in it or what it says.

## Coming from a Lagoon

Copy the Lagoon's data folder to `node/` inside the Levee's data folder, give the Levee the Lagoon's address and port,
and switch on the same roles (`seed`, `voice`). It keeps its key, its owner and its Pools, so nothing has to be added
again.

What it says to your Puddle is [protocol part 14](/wiki/protocol/lagoon/).
