# titledb catalog

Turns [blawar/titledb](https://github.com/blawar/titledb) metadata into a
`library.json` for the Equinox Library room, in the format of
[docs/library-catalog.md](../../docs/library-catalog.md). It writes metadata
only: no `magnet` field.

titledb is MIT-licensed and has only Switch game metadata. The script is
Python 3, standard library only.

## Usage

```sh
# download the metadata first (titledb keeps it in its repository root)
curl -LO https://raw.githubusercontent.com/blawar/titledb/master/US.en.json

python tools/titledb-catalog/catalog.py --out library.json US.en.json
```

More regions can be given; entries with the same title id are merged and the
one with a description wins:

```sh
python tools/titledb-catalog/catalog.py --out library.json US.en.json BR.pt.json
```

Options:

| Option | Default | Notes |
|---|---|---|
| `--out PATH` | `library.json` | Where the catalog is written. |
| `--max-description N` | `600` | Cut descriptions. `0` keeps them whole. |
| `--include-demos` | off | Demos are left out by default. |
| `--cover-source` | `nlib` | `nlib`: `https://api.nlib.cc/nx/{title_id}/icon/{size}`. `nintendo`: titledb `iconUrl`. `none`: no covers. |
| `--cover-size N` | `256` | Cover size in pixels for `nlib` (30 to 4096). The server rounds to 10 px, so 256 gives 260x260. |
| `--pretty` | off | Indent the JSON instead of one entry per line. |
| `--versions PATH` | none | titledb's `versions.json`: adds each game's `latest_version`, `updates` and `dlcs`. Without it the catalog is written as before. |

### Updates and DLC

Download `versions.json` from the same repository and pass it with
`--versions`:

```sh
curl -LO https://raw.githubusercontent.com/blawar/titledb/master/versions.json
python tools/titledb-catalog/catalog.py --versions versions.json --out library.json US.en.json
```

Updates and DLC stay inside their base game's entry; they are never entries of
their own (the catalog is limited to 50,000 entries). Each game gets:

- `latest_version`: the newest update version known, as titledb writes it
  (a whole number). Only when titledb has an update for the game.
- `updates`: up to 200 of them, newest first, each `{"version": N, "date": "YYYY-MM-DD"}`
  (`date` only when known).
- `dlcs`: up to 400, by title id, each `{"title_id": "0100…", "name": "…", "version": N}`.
  `version` only when titledb knows it.

A DLC whose base game is not in the catalog is left out. An entry that would
go past 256 KiB loses its last DLC first; the script counts those. The output
shows how many updates, DLC, DLC without a base game, capped and trimmed ones
there were.

### Covers and the Switch

- The default source is Nlib (`api.nlib.cc`), a public API from Ghost Land
  that serves a square JPEG per title id and is synced with titledb. It is
  served through Cloudflare with a long cache.
- The Nintendo image CDN (`img-eshop.cdn.nintendo.net`) is the alternative
  (`--cover-source nintendo`). **It is blocked on consoles** whose
  `/atmosphere/hosts/emummc.txt` has an `*nintendo*` entry (the anti-ban
  block), so covers never load there. Use it only for a PC.
- Titles that Nlib does not have get a card with no picture, the same as an
  entry with no cover. The script does not check each image (that would be
  one request per game); sample them instead.

The script prints how many entries it read, skipped and merged, the final
count and size, and warns when the catalog format limits are exceeded
(64 MiB, 50,000 entries, 256 KiB per entry). It exits with code 1 in that case.

## What becomes an entry

- One entry per base game: a title id that starts with `0100` and ends in
  `000`.
- Updates (`800`) and DLC (other endings) are not entries of their own: they
  are listed inside their base game (see *Updates and DLC*).
- Entries without a title id are skipped.
- Duplicate title ids (the same game in several regions, or repeated in one
  file) are merged into one entry.

Fields come from titledb: `title` (`name`), `title_id` (`id`), `year`
(`releaseDate`), `genre` (`category`), `developer`, `publisher`,
`cover` (`iconUrl`), `description`, `interface_lang` (`languages`) and
`size` (bytes, written as `GB`/`MB`/`KB` by 1000).

## Notes

- `titles.json` was removed from the titledb repository; its README says it
  was the same as `titles.US.en.json`. The script accepts it (or any file with
  the same entries, object or array) when you have one, and the region files
  otherwise.
- The generated `library.json` is data, not source: do not commit it.
- Equinox still requires `magnet` in a catalog entry. Entries without it are
  read once that becomes optional; until then, use this output with a build
  that has that change.
- The Nintendo eShop image CDN (`img-eshop.cdn.nintendo.net`) served the
  covers normally from a PC, but Atmosphère's hosts block (`*nintendo*`)
  stops it on the console. That is why the default is now Nlib.
