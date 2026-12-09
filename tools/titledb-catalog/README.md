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
| `--pretty` | off | Indent the JSON instead of one entry per line. |

The script prints how many entries it read, skipped and merged, the final
count and size, and warns when the catalog format limits are exceeded
(64 MiB, 50,000 entries, 256 KiB per entry). It exits with code 1 in that case.

## What becomes an entry

- One entry per base game: a title id that starts with `0100` and ends in
  `000`.
- Updates (`800`) and DLC (other endings) are not entries of their own.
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
  covers normally from a PC when this was written.
