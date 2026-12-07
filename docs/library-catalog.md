# Library catalog

The Library room shows a catalog that is yours. Equinox ships none and reads it from one of two places:

1. A URL you type in the room (X, "Library URL"). It is empty by default. Only `http://` and `https://`.
2. A file you put on the card: `sdmc:/equinox/library/library.json` (on a PC build, `equinox-data/library/library.json`).

With a URL set, the URL is the catalog; the file is read only when there is no URL. The two are never mixed. Equinox never writes or deletes your file.

## Format

A JSON array of objects. [library-catalog.example.json](library-catalog.example.json) has made-up data with every field.

| Field | Type | Notes |
|---|---|---|
| `title` | text | Required. Tags in square brackets (`[NSP]`, `[v1.2.0]`) are not shown; the search still finds them. |
| `magnet` | text | Required. A `magnet:` link with a BitTorrent v1 info hash. |
| `size` | text | `"4.2 GB"`, `"850 MB"`, `"3 GiB"`. `KB/MB/GB/TB` count by 1000, `KiB/MiB/GiB/TiB` by 1024. It is what the catalog says, an estimate. |
| `year` | number | |
| `genre` | list of text | |
| `developer`, `publisher` | text | |
| `interface_lang`, `voice_lang` | list of text | |
| `performance` | text | |
| `cover` | URL | `http://` or `https://`. |
| `screenshots` | list of URLs | `http://` or `https://`. |
| `description` | text | |
| `title_id` | 16 hex digits | Lets the room mark what is already installed. |

An optional field with the wrong type is dropped. An entry without `title` or without a valid `magnet` is skipped, and the room says how many were skipped. A file that is cut short or is not a JSON list is refused whole.

## Limits

- The catalog: 64 MiB and 50,000 entries; one entry, 256 KiB of JSON and 16 levels of lists and objects. Entries past the 50,000th and entries over those are skipped and counted.
- The file is read a piece at a time and never held whole in memory. Of each game the app keeps the title, the size, the year, the cover address, the title ID and the words the search looks in; the description, the screenshots, the languages and the magnet stay in the file and are read when the game is on the screen.
- Each picture: 2 MiB. The picture cache on the card: 200 MiB, the oldest go first; the room has an option that clears it.
- The room opens from the copy saved on the card and goes to the network only when you ask (+, "Update"). When an update fails, the saved copy stays.
