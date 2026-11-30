#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""Fail on a relative link in a tracked Markdown or HTML file whose target file, or Markdown heading, does not exist."""
import re
import subprocess
import sys
from pathlib import Path

top = Path(__file__).resolve().parent.parent
files = subprocess.run(["git", "ls-files", "*.md", "*.html"], cwd=top, capture_output=True, text=True,
                       check=True).stdout.splitlines()


def slugs(md):
    """GitHub's heading anchors: lower case, punctuation dropped, spaces to dashes, repeats numbered."""
    out, seen, fence = set(), {}, False
    for line in md.read_text(encoding="utf-8").splitlines():
        if line.startswith("```"):
            fence = not fence
        m = None if fence else re.match(r"#{1,6}\s+(.*?)\s*#*\s*$", line)
        if m:
            s = re.sub(r"[^\w\- ]", "", m[1].lower()).replace(" ", "-")
            n = seen.get(s, 0)
            seen[s] = n + 1
            out.add(s if n == 0 else f"{s}-{n}")
    return out


bad = []
for f in files:
    src = top / f
    text = re.sub(r"```.*?```", "", src.read_text(encoding="utf-8"), flags=re.S)  # code blocks hold no links
    for target in re.findall(r"\]\(([^)\s]+)\)|href=\"([^\"]+)\"", text):
        target = target[0] or target[1]
        if re.match(r"[a-z]+:", target):
            continue  # http:, https:, mailto:
        path, _, anchor = target.partition("#")
        dest = (src.parent / path).resolve() if path else src
        if not dest.exists():
            bad.append(f"{f}: {target}: no such file")
        elif anchor and dest.suffix == ".md" and anchor not in slugs(dest):
            bad.append(f"{f}: {target}: no such heading")
for b in bad:
    print(b, file=sys.stderr)
sys.exit(1 if bad else 0)
