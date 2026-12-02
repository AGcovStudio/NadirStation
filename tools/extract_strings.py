#!/usr/bin/env python3
# Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
# Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
"""Writes the translation skeleton from the source.

Every interface string goes through tr_("..."), so the source is the list: this script collects
those literals and writes lang/en.json. Running it after adding text keeps the file in step; a
translation file only needs the keys it translates, so nothing is removed from zh_CN.json here.

    python3 tools/extract_strings.py            # update lang/en.json
    python3 tools/extract_strings.py --check    # exit 1 when a string has no entry
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = [ROOT / "src", ROOT / "core", ROOT / "plugins"]
PATTERN = re.compile(r'tr_\("((?:[^"\\]|\\.)*)"\)')


# Not every literal passed to tr_() is interface text: a file filter, a MIME type or an object name
# wrapped by mistake would only give a translator something untranslatable to skip. These patterns
# are the ones that cannot be a sentence.
IDENTIFIER = re.compile(r'^[A-Za-z0-9_.\-]+$')
REGEX = re.compile(r'\^|\$|\||\\[rdwstn(]|\(\?')


UNITS = {"kHz", "MHz", "MS/s", "kS/s", "GS/s", "Hz", "dB", "dBm", "UTC", "s", "K", "°C", "%", "px"}


def is_text(value):
    """Whether a literal can be interface text a person translates."""
    value = value.strip()
    if not value:
        return False
    # Styling and units are not text: a stylesheet has braces, a unit is one token, and a fragment
    # starting with a bullet or a placeholder is the tail of a line built elsewhere.
    if "{" in value or "}" in value:
        return False
    if value in UNITS:
        return False
    if value[0] in "·%&":
        return False
    # A leading space, comma or colon means the literal is a fragment of a line assembled from
    # several pieces, not a sentence a translator can work on.
    if value[0] in " ,:;":
        return False
    # Date and time patterns are formatting, not language: Qt's own names render them per locale.
    if "yyyy" in value or "HH:mm" in value or "MM-dd" in value:
        return False
    # Instrument and product codes (CLC, CLD4, SKL, TSC, ...) are read as codes in every language.
    if value.isupper() and " " not in value and len(value) <= 6:
        return False
    if value in {"PNG", "JPEG", "GIF", "WAV", "Consolas", "Segoe UI", "DejaVu Sans",
                 "DejaVu Sans Mono", "JetBrains Mono", "Bahnschrift", "Cascadia Mono"}:
        return False
    if value[0] in '_*^$()[]{}|\\':
        return False
    if any(ext in value for ext in ('.png', '.jpg', '.csv', '.json', '.txt', '.bin', '.cadu', '.lrit', '.hrit')):
        return False
    if IDENTIFIER.match(value) and ('_' in value or '.' in value):
        return False
    if REGEX.search(value):
        return False
    if value in ('Bahnschrift', 'Cascadia Mono'):
        return False
    if sum(c.isalpha() for c in value) < 3:
        return False
    if ' ' not in value and value.islower():
        return False
    return True


def collect():
    keys = set()
    for folder in SOURCES:
        for path in folder.rglob("*"):
            if path.suffix not in {".cpp", ".h"}:
                continue
            for match in PATTERN.finditer(path.read_text(encoding="utf-8", errors="replace")):
                literal = match.group(1)
                # Undo the C escaping so the key matches the text the program looks up.
                literal = literal.replace('\\"', '"').replace("\\n", "\n").replace("\\\\", "\\")
                if not is_text(literal):
                    continue
                keys.add(literal)
    return sorted(keys, key=str.casefold)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--check", action="store_true", help="only report strings missing a translation")
    args = parser.parse_args()

    keys = collect()
    lang = ROOT / "lang" / "en.json"
    existing = json.loads(lang.read_text(encoding="utf-8")) if lang.exists() else {}
    strings = existing.get("strings", {})
    missing = [k for k in keys if k not in strings]

    if args.check:
        for key in missing:
            print(f"no entry: {key}")
        print(f"{len(keys)} strings, {len(missing)} without an entry")
        return 1 if missing else 0

    # The file is the source list: a string that no longer appears is dropped, so it cannot rot here
    # while the interface moves on.
    existing.setdefault("$meta", {"code": "en", "name": "English", "version": 1})
    existing["strings"] = {key: strings.get(key, "") for key in sorted(keys, key=str.casefold)}
    lang.write_text(json.dumps(existing, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(f"{len(keys)} strings written to {lang.relative_to(ROOT)} ({len(missing)} new)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
