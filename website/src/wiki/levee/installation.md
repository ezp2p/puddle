---
title: Installation
nav_order: 10
---

A Levee is your Puddle's front door on the internet. You need it if your Puddle can't be reached from outside (a phone,
or a computer behind a router you can't change), or if you use more than one device.

This takes about ten minutes. Levee is in early testing, so you'll be running the newest development build.

## What you need

- A small Linux server with a **public IP address** (any cheap VPS will do). You don't need a domain name.
- [Docker](https://docs.docker.com/engine/install/) on it.
- Your Puddle, already set up, with its recovery phrase written down.

Below, `203.0.113.7` stands for your server's public IP address. Use your own everywhere you see it.

## 1. Open the ports

In your server provider's firewall, and the server's own if it has one, allow:

| Port | Protocol | Used for |
|---|---|---|
| `443` | TCP | messages, files, friend requests |
| `3478` | UDP | setting up calls |
| `49160-49199` | UDP | the calls themselves |

## 2. Start the Levee

On the server, make a folder and a file called `compose.yaml` in it:

```sh
mkdir levee && cd levee
nano compose.yaml
```

Paste this in, changing the address:

```yaml
services:
  levee:
    image: ghcr.io/ezp2p/levee:dev
    restart: unless-stopped
    environment:
      LEVEE_ADDRESS: 203.0.113.7      # your server's public IP address
      LEVEE_TRUSTED_PROXIES: none     # there is no reverse proxy in front
    ports:
      - "443:8443"
      - "3478:3478/udp"
      - "49160-49199:49160-49199/udp"
    volumes:
      - levee:/data

volumes:
  levee:
```

Then start it:

```sh
docker compose up -d
```

## 3. Join your Puddle to it

Get the join link:

```sh
docker compose logs levee
```

Look for the line that starts `levee://`. Copy the whole line.

- **In the Puddle app:** open **Settings → Levee**, paste the link and choose **Join**.
- **With `puddled`:** `puddled --join-levee 'levee://…'` (keep the quotes).

The first link works once and doesn't expire, so keep it private until you've used it.

## 4. Check it

On the server:

```sh
docker compose exec levee leveectl status
```

It should name your Puddle. In the app, **Settings → Levee** should show that it is connected, at your server's address.
You're done.

## If something is wrong

- **No `levee://` line in the log.** A Puddle has joined before. Make a new link with
  `docker compose exec levee leveectl join` (add `--replace` if one is joined now). New links expire after 24 hours.
- **The Puddle can't join.** Check that TCP `443` is open and that `LEVEE_ADDRESS` is the server's public address. The
  settings are only read on the first start: to change one later, edit `/data/levee.yaml` in the volume, or remove the
  volume (`docker compose down -v`) and start again if nothing has joined yet.
- **Calls don't connect.** Check the two UDP ranges.
- **Friends can't reach you.** Run `docker compose logs levee` and look for errors.

## Looking after it

- **Update:** `docker compose pull && docker compose up -d`.
- **Back up the volume.** It holds `levee.key`: a new key is a new Levee.

## Other ways to set it up

### Choosing the join key yourself

For scripts that set up Levees for other people, give the first link's key in advance:

```yaml
    environment:
      LEVEE_JOIN_TOKEN: …   # 26 characters of a-z and 2-7
```

Make one with `head -c 16 /dev/urandom | base32 | tr A-Z a-z | tr -d =`. Or let the Levee make it and read the whole
link from `docker compose exec levee cat /data/data/join-link`. The file is removed once the link has been used.

### Behind a reverse proxy

Only needed if the server already serves websites on port 443. Publish HTTPS locally (`"127.0.0.1:8443:8443"`), leave
out `LEVEE_TRUSTED_PROXIES`, and forward to it. Any certificate works, because Puddle doesn't check them. Requests are
held open for up to 25 seconds. With nginx:

```nginx
server {
    listen 443 ssl;
    server_name levee.example.org;
    # ssl_certificate and ssl_certificate_key as for any site

    location / {
        proxy_pass https://127.0.0.1:8443;
        proxy_set_header Host $host;
        proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
        proxy_read_timeout 75s;
        proxy_request_buffering off;
        client_max_body_size 64m;
    }
}
```

The call ports are UDP and are always published directly.

### Without Docker

On Debian or Ubuntu, install what it builds with:

```sh
sudo apt install build-essential cmake git ca-certificates libssl-dev libjsoncpp-dev libyaml-cpp-dev libyaml-dev uuid-dev zlib1g-dev libqrencode-dev
```

Then build it and write its settings:

```sh
git clone -b dev https://github.com/ezp2p/puddle && cd puddle
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DEZP2P_APPS=levee -DEZP2P_BUILD_TESTS=OFF
cmake --build build --target leveed leveectl
cp apps/levee/levee.yaml.example levee.yaml
```

In `levee.yaml`, set `address:` to your server's public IP address, followed by `:8443` (or whatever `port:` is), and
`data_dir:` to a folder you can write to, such as `./data`. Open that TCP port instead of `443`. Start it:

```sh
build/apps/levee/leveed -c levee.yaml
```

It prints the join link. The other commands on this page are `build/apps/levee/leveectl -c levee.yaml` where they say
`docker compose exec levee leveectl`.

Every setting is in the [reference](/wiki/levee/reference/#levee-yaml).

## What it can see

A Levee can't read what it carries, and it signs nothing in your name. It does see who talks to your Puddle, when and
how much. Run it yourself, or have someone you trust run it.
