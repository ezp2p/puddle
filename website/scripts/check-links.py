#!/usr/bin/env python3
"""Every internal link and anchor of the built site leads somewhere: check-links.py <built site>."""
import html
import os
import re
import sys
from urllib.parse import unquote, urljoin

root = sys.argv[1].rstrip("/")
pages, bad = {}, set()
for folder, _, files in os.walk(root):
    for name in files:
        if name.endswith(".html"):
            path = os.path.join(folder, name)
            url = "/" + os.path.relpath(path, root)
            if url.endswith("index.html"):
                url = url[: -len("index.html")]
            with open(path, encoding="utf-8") as f:
                text = f.read()
            pages[url] = (text, set(re.findall(r'\sid="([^"]+)"', text)))
for url, (text, _) in pages.items():
    for link in re.findall(r'(?:href|src)="([^"]*)"', text):
        link = html.unescape(link)
        if not link or re.match(r"[a-z]+:", link):
            continue
        path, _, anchor = urljoin(url, link).partition("#")
        path = unquote(path.split("?")[0])
        if path.startswith("/packages/"):
            continue  # added when the site is published
        if path in pages:
            if anchor and anchor not in pages[path][1]:
                bad.add((url, link, "no such anchor"))
        elif not os.path.isfile(root + path):
            bad.add((url, link, "no such page"))
for line in sorted(bad):
    print(*line)
print(f"{len(pages)} pages, {len(bad)} broken links")
sys.exit(1 if bad else 0)
