---
title: "When a Pond can't prove itself"
nav_order: 20
---

Your Puddle warns you when something answers at a Pond's address without proving it is that Pond.

It could mean:

- someone has taken over the Pond's address,
- the operator restored an old backup, or lost the Pond's key, or
- your internet connection is in the way, such as a hotel sign-in page.

Your Puddle sends nothing of yours there while the warning shows. It checks about once a minute, and carries on if the real Pond
answers.

## If you are a member

1. Wait a little. The real Pond may come back by itself.
2. If it doesn't, ask the Pond's operator what happened. Use another app or meet them, so you know it's really them.
3. If they changed something, ask for the **check code**.
4. Click the warning, paste the code, and choose **Check and trust**.

| What it says | What to do |
|---|---|
| It doesn't match the code | Don't trust it. Tell the operator. |
| The code is for a different Pond | If the Pond lost its key, ask for a new invite. |

## If you are the operator

Show the check code:

```sh
pondctl key code
```

Send it to your members some way other than the Pond. Only give it out if you know why their Puddles are warning them. If you
don't, someone may have taken over your address.

A normal key change doesn't cause the warning. See [Replacing a Pond's key](/wiki/pond/key/).
