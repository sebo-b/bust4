#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
"""The console's page from web/: index.html with its stylesheet and scripts inlined, one file the device serves.

Only the listed languages' tables (web/i18n/<lang>.js) go in; English always, as the fallback. gate_console's to_code
gzips the page into the firmware (build directory only, never committed); the host test server serves it as is.

    python3 tools/embed_web.py [--languages en,pl] [--out page.html]
"""

import argparse
from pathlib import Path
import re
import sys

WEB = Path(__file__).resolve().parent.parent / "web"


def inline(path, tag):
    """A file's text for a <tag> element: text that would end the element early is refused."""
    text = path.read_text(encoding="utf-8")
    if f"</{tag}" in text.lower():
        raise ValueError(f"{path.name} contains </{tag}: it would end the inlined <{tag}> early")
    return f"<{tag}>{text}</{tag}>"


def build_page(languages=("en",), web=WEB):
    langs = ["en"] + [lang for lang in languages if lang != "en"]
    html = (web / "index.html").read_text(encoding="utf-8")
    html = html.replace('<link rel="stylesheet" href="style.css">', inline(web / "style.css", "style"))

    def script(m):
        if m[1] == "i18n/en.js":
            return "".join(inline(web / "i18n" / f"{lang}.js", "script") for lang in langs)
        return inline(web / m[1], "script")

    # scripts stay in the order index.html lists them
    return re.sub(r'<script src="([^"]+)"></script>', script, html)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--languages", default="en")
    ap.add_argument("--out")
    a = ap.parse_args()
    page = build_page(a.languages.split(","))
    if a.out:
        Path(a.out).write_text(page, encoding="utf-8")
    else:
        sys.stdout.write(page)


if __name__ == "__main__":
    main()
