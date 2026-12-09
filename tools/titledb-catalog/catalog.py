#!/usr/bin/env python3
"""Convert blawar/titledb metadata into an Equinox library catalog.

Reads one or more titledb JSON files (US.en.json, BR.pt.json, titles.json ...)
and writes a library.json in the format of docs/library-catalog.md: one entry
per base game, with no magnet (metadata only).

Only the Python standard library is used.
"""

import argparse
import json
import os
import re
import sys

TITLE_ID = re.compile(r"^[0-9A-F]{16}$")
BASE_SUFFIX = "000"
MAX_ENTRIES = 50000
MAX_CATALOG_BYTES = 64 * 1024 * 1024
MAX_ENTRY_BYTES = 256 * 1024

# Cover sources. The Nintendo CDN is blocked on consoles that use the
# Atmosphere hosts file ("*nintendo*" entries), so nlib is the default:
# https://api.nlib.cc/nx/ serves a square JPEG per title id (documented there).
NLIB_ICON = "https://api.nlib.cc/nx/%s/icon/%d"
COVER_SOURCES = ("nlib", "nintendo", "none")
DEFAULT_COVER_SIZE = 256

# titledb language codes -> readable names shown by the library.
LANGUAGES = {
    "ja": "Japanese",
    "en": "English",
    "es": "Spanish",
    "fr": "French",
    "pt": "Portuguese",
    "de": "German",
    "it": "Italian",
    "nl": "Dutch",
    "ru": "Russian",
    "ko": "Korean",
    "zh": "Chinese",
    "ar": "Arabic",
    "pl": "Polish",
    "tr": "Turkish",
    "sv": "Swedish",
    "da": "Danish",
    "no": "Norwegian",
    "fi": "Finnish",
    "cs": "Czech",
    "hu": "Hungarian",
    "el": "Greek",
    "ro": "Romanian",
    "uk": "Ukrainian",
    "th": "Thai",
    "vi": "Vietnamese",
    "id": "Indonesian",
}


def load_entries(path):
    """Yield entry dicts from a titledb file (object keyed by nsuId or list)."""
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    if isinstance(data, dict):
        items = data.values()
    elif isinstance(data, list):
        items = data
    else:
        raise ValueError("%s: expected a JSON object or array" % path)
    for item in items:
        if isinstance(item, dict):
            yield item


def first_text(*values):
    for value in values:
        if isinstance(value, str) and value.strip():
            return value.strip()
    return None


def normalize_title_id(value):
    if not isinstance(value, str):
        return None
    tid = value.strip().upper()
    if not TITLE_ID.match(tid) or not tid.startswith("0100"):
        return None
    return tid


def release_year(value):
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        year = value // 10000 if value >= 10000000 else value
    elif isinstance(value, str) and value.strip().isdigit():
        raw = int(value.strip())
        year = raw // 10000 if raw >= 10000000 else raw
    else:
        return None
    return year if 1970 <= year <= 2100 else None


def genre_list(value):
    if not isinstance(value, list):
        return []
    out = []
    for item in value:
        if isinstance(item, str) and item.strip() and item.strip() not in out:
            out.append(item.strip())
    return out


def language_list(value):
    if not isinstance(value, list):
        return []
    out = []
    for code in value:
        if not isinstance(code, str):
            continue
        name = LANGUAGES.get(code.lower(), code.upper())
        if name not in out:
            out.append(name)
    return out


def human_size(number):
    """Format bytes like the catalog does: KB/MB/GB count by 1000."""
    if not isinstance(number, int) or isinstance(number, bool) or number <= 0:
        return None
    for limit, unit in ((10**12, "TB"), (10**9, "GB"), (10**6, "MB"), (10**3, "KB")):
        if number >= limit:
            text = ("%.2f" % (number / limit)).rstrip("0").rstrip(".")
            return "%s %s" % (text, unit)
    return "%d B" % number


def truncate(text, limit):
    text = " ".join(text.split())
    if limit <= 0 or len(text) <= limit:
        return text
    cut = text[:limit].rstrip()
    space = cut.rfind(" ")
    if space >= limit // 2:
        cut = cut[:space]
    return cut.rstrip(" .,;:-") + "..."


def cover_url(tid, entry, cover_source, cover_size):
    """Return the cover URL for one base game, or None (no cover)."""
    if cover_source == "nlib":
        return NLIB_ICON % (tid, cover_size)
    if cover_source == "nintendo":
        return first_text(entry.get("iconUrl"), entry.get("bannerUrl"))
    return None


def build_entry(tid, entry, max_description, cover_source=COVER_SOURCES[0],
                cover_size=DEFAULT_COVER_SIZE):
    """Turn one titledb entry into a catalog entry."""
    out = {"title": first_text(entry.get("name"), entry.get("title"))}
    out["title_id"] = tid

    year = release_year(entry.get("releaseDate"))
    if year:
        out["year"] = year

    genre = genre_list(entry.get("category"))
    if genre:
        out["genre"] = genre

    developer = first_text(entry.get("developer"))
    publisher = first_text(entry.get("publisher"))
    if developer:
        out["developer"] = developer
    if publisher:
        out["publisher"] = publisher

    cover = cover_url(tid, entry, cover_source, cover_size)
    if cover:
        out["cover"] = cover

    description = first_text(entry.get("description"), entry.get("intro"))
    if description:
        out["description"] = truncate(description, max_description)

    languages = language_list(entry.get("languages"))
    if languages:
        out["interface_lang"] = languages

    size = human_size(entry.get("size"))
    if size:
        out["size"] = size

    return {key: value for key, value in out.items() if value}


def merge_entry(current, candidate):
    """Fill missing fields of current from candidate; prefer a real description."""
    for key, value in candidate.items():
        if key == "description":
            if value and (not current.get("description")
                          or len(value) > len(current["description"])):
                current[key] = value
        elif key not in current:
            current[key] = value
    return current


def parse_args(argv):
    parser = argparse.ArgumentParser(
        description="Convert titledb metadata into an Equinox library catalog.")
    parser.add_argument("inputs", nargs="+", metavar="TITLEDB_JSON",
                        help="titledb region files (US.en.json, BR.pt.json ...) "
                             "or titles.json")
    parser.add_argument("--out", default="library.json",
                        help="output file (default: library.json)")
    parser.add_argument("--max-description", type=int, default=600,
                        help="maximum description length in characters "
                             "(default: 600, 0 keeps it whole)")
    parser.add_argument("--include-demos", action="store_true",
                        help="also keep demo entries")
    parser.add_argument("--cover-source", choices=COVER_SOURCES,
                        default=COVER_SOURCES[0],
                        help="where covers come from: nlib (default, works on "
                             "consoles that block Nintendo hosts), nintendo "
                             "(titledb iconUrl; blocked by Atmosphere's hosts "
                             "file), or none")
    parser.add_argument("--cover-size", type=int, default=DEFAULT_COVER_SIZE,
                        help="cover size in pixels for nlib, 30-4096 "
                             "(default: %d)" % DEFAULT_COVER_SIZE)
    parser.add_argument("--pretty", action="store_true",
                        help="indent the output instead of one entry per line")
    args = parser.parse_args(argv)
    if not 30 <= args.cover_size <= 4096:
        parser.error("--cover-size must be between 30 and 4096")
    return args


def main(argv=None):
    args = parse_args(argv)

    games = {}
    seen = 0
    skipped_no_id = 0
    skipped_not_base = 0
    skipped_demo = 0
    merged = 0

    for path in args.inputs:
        if not os.path.isfile(path):
            print("error: no such file: %s" % path, file=sys.stderr)
            return 2
        for entry in load_entries(path):
            seen += 1
            tid = normalize_title_id(entry.get("id"))
            if tid is None:
                skipped_no_id += 1
                continue
            if not tid.endswith(BASE_SUFFIX):
                skipped_not_base += 1
                continue
            if entry.get("isDemo") and not args.include_demos:
                skipped_demo += 1
                continue
            built = build_entry(tid, entry, args.max_description,
                                args.cover_source, args.cover_size)
            if "title" not in built:
                skipped_no_id += 1
                continue
            if tid in games:
                merged += 1
                merge_entry(games[tid], built)
            else:
                games[tid] = built

    entries = sorted(games.values(), key=lambda e: e["title"].casefold())

    if args.pretty:
        text = json.dumps(entries, ensure_ascii=False, indent=1)
    else:
        lines = ["["]
        for index, entry in enumerate(entries):
            comma = "," if index + 1 < len(entries) else ""
            lines.append(json.dumps(entry, ensure_ascii=False,
                                    separators=(",", ":")) + comma)
        lines.append("]")
        text = "\n".join(lines) + "\n"

    out_dir = os.path.dirname(os.path.abspath(args.out))
    os.makedirs(out_dir, exist_ok=True)
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)

    size_bytes = len(text.encode("utf-8"))
    biggest = max((len(json.dumps(e, ensure_ascii=False).encode("utf-8"))
                   for e in entries), default=0)

    print("inputs: %s" % ", ".join(args.inputs))
    print("read entries: %d" % seen)
    print("  skipped, no title id: %d" % skipped_no_id)
    print("  skipped, update or DLC: %d" % skipped_not_base)
    print("  skipped, demo: %d" % skipped_demo)
    print("  merged duplicates: %d" % merged)
    print("output: %s" % os.path.abspath(args.out))
    print("entries: %d" % len(entries))
    print("size: %.2f MiB (%d bytes)" % (size_bytes / (1024 * 1024), size_bytes))
    print("largest entry: %.1f KiB" % (biggest / 1024))

    overflow = []
    if len(entries) > MAX_ENTRIES:
        overflow.append("%d entries (limit %d)" % (len(entries), MAX_ENTRIES))
    if size_bytes > MAX_CATALOG_BYTES:
        overflow.append("%d bytes (limit %d)" % (size_bytes, MAX_CATALOG_BYTES))
    if biggest > MAX_ENTRY_BYTES:
        overflow.append("largest entry %d bytes (limit %d)"
                        % (biggest, MAX_ENTRY_BYTES))
    if overflow:
        print("WARNING: the catalog exceeds the format limits: %s"
              % "; ".join(overflow), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
