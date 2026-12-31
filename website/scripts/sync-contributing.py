#!/usr/bin/env python3
"""Makes the wiki's Contributing page from CONTRIBUTING.md at the root of the repository, so there is one text to edit."""
import pathlib
import re

root = pathlib.Path(__file__).resolve().parents[2]
text = (root / "CONTRIBUTING.md").read_text(encoding="utf-8")
# the wiki's layout shows the title, so the file's own heading is left out
text = re.sub(r"\A# .*\n+", "", text)
front = "---\ntitle: Contributing\nnav_order: 30\nsource: CONTRIBUTING.md\n---\n\n"
(root / "website/src/wiki/about/contributing.md").write_text(front + text, encoding="utf-8")
