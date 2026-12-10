#!/usr/bin/env python3
"""Convert blawar/titledb metadata into an Equinox library catalog.

Reads one or more titledb JSON files (US.en.json, BR.pt.json, titles.json ...)
and writes a library.json in the format of docs/library-catalog.md: one entry
per base game, with no magnet (metadata only).

With --versions (titledb's versions.json) each base game also gets
latest_version, updates and dlcs, nested in its own entry. Updates and DLC are
never entries of their own. Title ids: an update is the base | 0x800; a DLC is
the base with bit 12 flipped and a small index in the low 12 bits.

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

# Title ids around a base game (Switch layout): the base ends in 000; an update
# is base | 0x800; a DLC keeps the base's digits above bit 12, with that bit
# flipped, and a number of its own in the low 12 bits (1..0x7FF).
UPDATE_BIT = 0x800
DLC_FLIP = 0x1000
MAX_UPDATES = 200   # per game, newest first
MAX_DLCS = 400      # per game, by title id
RELEASE_DATE = re.compile(r"^\d{4}-\d{2}-\d{2}$")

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


def title_kind(tid):
    """("base" | "update" | "dlc", the base game's title id) for a title id."""
    value = int(tid, 16)
    low = value & 0xFFF
    top = value & ~0xFFF
    if low == 0:
        return "base", tid
    if low == UPDATE_BIT:
        return "update", "%016X" % top
    return "dlc", "%016X" % (top ^ DLC_FLIP)


def load_versions(path):
    """Update and DLC versions from titledb's versions.json.

    Returns {title id: [(version, "YYYY-MM-DD" or None), ...]}, newest first.
    The file keys base games and DLC by title id; each maps a version number
    (as a string) to its release date.
    """
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    if not isinstance(data, dict):
        raise ValueError("%s: expected a JSON object" % path)
    out = {}
    for key, dates in data.items():
        tid = normalize_title_id(key)
        if tid is None or not isinstance(dates, dict):
            continue
        versions = []
        for number, date in dates.items():
            try:
                version = int(number)
            except ValueError:
                continue
            if not 0 < version <= 0xFFFFFFFF:
                continue
            if not (isinstance(date, str) and RELEASE_DATE.match(date)):
                date = None
            versions.append((version, date))
        if versions:
            out[tid] = sorted(versions, reverse=True)
    return out


def attach_extras(games, dlc_names, versions, stats):
    """Put each game's updates and DLC inside its own entry.

    games: {base id: entry}; dlc_names: {DLC id: name}. Adds latest_version
    (the newest update, when there is one), updates (newest first) and dlcs
    (by title id). A DLC whose base game is not in the catalog is left out.
    """
    dlcs = {}
    for tid, name in dlc_names.items():
        kind, base = title_kind(tid)
        if kind != "dlc":
            continue
        if base not in games:
            stats["dlc_no_base"] += 1
            continue
        item = {"title_id": tid, "name": name}
        if tid in versions:
            item["version"] = versions[tid][0][0]
        dlcs.setdefault(base, []).append(item)

    for base, entry in games.items():
        found = versions.get(base, [])
        if found:
            entry["latest_version"] = found[0][0]
            updates = []
            for version, date in found[:MAX_UPDATES]:
                item = {"version": version}
                if date:
                    item["date"] = date
                updates.append(item)
            entry["updates"] = updates
            stats["updates"] += len(updates)
        if base in dlcs:
            items = sorted(dlcs[base], key=lambda d: d["title_id"])
            if len(items) > MAX_DLCS:
                stats["dlc_capped"] += len(items) - MAX_DLCS
                items = items[:MAX_DLCS]
            entry["dlcs"] = items
        # An entry past the per-entry limit loses its DLC list, last first.
        while len(json.dumps(entry, ensure_ascii=False).encode("utf-8")) > MAX_ENTRY_BYTES and entry.get("dlcs"):
            entry["dlcs"].pop()
            stats["dlc_trimmed"] += 1
        if entry.get("dlcs") == []:
            del entry["dlcs"]
        stats["dlcs"] += len(entry.get("dlcs", []))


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
    parser.add_argument("--versions", metavar="VERSIONS_JSON",
                        help="titledb versions.json: adds latest_version and "
                             "updates to each game (optional)")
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
    dlc_names = {}
    seen = 0
    skipped_no_id = 0
    skipped_update = 0
    skipped_demo = 0
    merged = 0
    stats = {"updates": 0, "dlcs": 0, "dlc_no_base": 0, "dlc_capped": 0, "dlc_trimmed": 0}

    for path in args.inputs:
        if not os.path.isfile(path):
            print("error: no such file: %s" % path, file=sys.stderr)
            return 2
    if args.versions and not os.path.isfile(args.versions):
        print("error: no such file: %s" % args.versions, file=sys.stderr)
        return 2

    for path in args.inputs:
        for entry in load_entries(path):
            seen += 1
            tid = normalize_title_id(entry.get("id"))
            if tid is None:
                skipped_no_id += 1
                continue
            kind, _ = title_kind(tid)
            if entry.get("isDemo") and not args.include_demos:
                skipped_demo += 1
                continue
            if kind == "update":
                # Updates come from versions.json, not from their own entries.
                skipped_update += 1
                continue
            if kind == "dlc":
                name = first_text(entry.get("name"), entry.get("title"))
                if name is None:
                    skipped_no_id += 1
                elif tid not in dlc_names:
                    dlc_names[tid] = truncate(name, 200)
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

    versions = {}
    if args.versions:
        versions = load_versions(args.versions)
    attach_extras(games, dlc_names, versions, stats)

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
    print("  skipped, update entry (taken from versions.json): %d" % skipped_update)
    print("  skipped, demo: %d" % skipped_demo)
    print("  merged duplicates: %d" % merged)
    print("  updates in entries: %d" % stats["updates"])
    print("  DLC in entries: %d" % stats["dlcs"])
    print("  DLC skipped, base game not in the catalog: %d" % stats["dlc_no_base"])
    print("  DLC left out, over %d per game: %d" % (MAX_DLCS, stats["dlc_capped"]))
    print("  DLC left out, entry over %d KiB: %d" % (MAX_ENTRY_BYTES // 1024, stats["dlc_trimmed"]))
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
