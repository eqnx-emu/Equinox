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
| `magnet` | text | Optional. A `magnet:` link with a BitTorrent v1 info hash. Without one the entry is listed with its details only: nothing is downloaded and no tracker is asked. |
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
| `topic_id` | digits (text or number) | The game's number where the catalog comes from: what the statistics below are kept by. 1 to 19 digits. |
| `latest_version` | number | The newest version of the game's update that is known, as titledb writes it (a whole number, 32 bits). Without it, or 0, the room does not say an update is pending. |
| `updates` | list of objects | The game's updates, newest first: `{"version": number, "date": "YYYY-MM-DD"}`. `date` is optional. Up to 200; the others are left out. |
| `dlcs` | list of objects | The game's DLC: `{"title_id": 16 hex digits, "name": text, "version": number}`. `name` and `version` are optional. Up to 400. |
| `info_dict` | text | The torrent's bencoded info dictionary, in base64 (standard alphabet, with padding). Used only when there is a `magnet`, its SHA-1 is the magnet's info hash and it is 4 MiB or less once decoded: the file list is then ready without asking any peer. Anything else is ignored and the peers are asked; without a magnet it is ignored. |

An optional field with the wrong type is dropped. An entry without `title`, with a `magnet` that is present and not usable (not text, empty, too long, or no v1 info hash), or a repeat of one already listed is skipped, and the room says how many were skipped. A `magnet` that is absent or `null` is no magnet: the entry is kept. A file that is cut short or is not a JSON list is refused whole.

## Updates and DLC

Updates and DLC are listed inside their base game. They are never entries of their own, so the catalog's entry limit is not spent on them. A game with no `latest_version`, `updates` or `dlcs` works as before.

- The room reads each installed game's update and DLC versions from the console when the Library opens and after each install, never per frame. A game is installed when its base title ID is on the console.
- **Update available** is shown on a card and a row (as "Update") when the game is installed and `latest_version` is higher than the version of the update the console has. A game that is not installed shows no update.
- The "Only with an update" filter in the menu lists just those games. It is kept between runs, in `settings.json` as `updates_only`.
- The details show the latest version and the installed one, and the DLC list with the ones the console has marked. The list shows up to 40 DLC; the rest are counted.
- Versions are compared as the numbers the catalog gives. The room shows them as numbers too.

## Limits

- The catalog: 64 MiB and 50,000 entries; one entry, 256 KiB of JSON plus room for an `info_dict` of 4 MiB in base64, and 16 levels of lists and objects. With `info_dict` on many games the 64 MiB of the whole catalog comes first. Entries past the 50,000th and entries over those are skipped and counted.
- The file is read a piece at a time and never held whole in memory. Of each game the app keeps the title, the size, the year, the cover address, the title ID and the words the search looks in; the description, the screenshots, the languages and the magnet stay in the file and are read when the game is on the screen.
- Each picture: 2 MiB. The picture cache on the card: 200 MiB, the oldest go first; the room has an option that clears it.
- The room opens from the copy saved on the card and goes to the network only when you ask (+, "Update"). When an update fails, the saved copy stays.

## File list

A torrent's file list and size come from its info dictionary. The library asks for the lists of the games on the screen in the background, so Download shows the files at once: first the game whose details are open, then the focused one, then the rest of the page in its order, once the page's covers are here. Each comes:

- from the card, where every list fetched before is kept (`torrents/state/meta`, the last 1,024 used, 64 MiB at most; the page on the screen is never trimmed);
- else from the entry's `info_dict`, when it is the magnet's;
- else from the peers the magnet names (its trackers, HTTP or UDP, and `x.pe`), one game at a time, up to 20 seconds a game, or 1 minute for the game whose details are open: opening the details of the game being asked gives that same fetch the minute, and closing them gives it back the 20 seconds, counted from when it began. No DHT, no peer exchange.

Until a list comes, the details show the catalog's `size`. Another page forgets the games that still wait; the one being asked finishes and is kept. A game that failed is asked again when its page is entered again, or with the whole minute when its details are opened. Leaving the library, a stream or a game stops it, and a download that waits for its own file list goes first. `library.log` says where each list came from and how long the peers took.

## Sources

A card says how many sources (seeders) its game has, and its details say how many are downloading too. They come from the trackers of the game's magnet link (its `tr=` parameters), asked for the page on the screen only:

- one request per tracker for the whole page (a scrape: HTTP, by the `/scrape` address next to `/announce`, or UDP), up to 5 seconds each, off the screen's thread;
- each answer is kept on the card (`library/cache/sources.json`, the 5,000 asked last) and shown at once the next time; a game is asked again only when its value is 30 minutes old, and a tracker gets at most one request every 10 seconds;
- nothing is asked for pages you do not open, or while a stream or a game runs;
- a link without trackers, or trackers that do not answer or have no scrape, shows "—"; an entry without a magnet shows "—" too, and asks nothing; when no tracker of a game answers at all (no network), nothing is kept and it is asked again on its next page;
- the catalog decides which hosts are contacted: opening a page asks the trackers its magnet links name.

## File sources

A file source is an index JSON in the Tinfoil style (`files` with a `url` and a `size` each, and `directories`). The user adds its address in **Options > File sources** (up to 8). Its files name their game by TitleID: `Name [0100CAFE00000000][v0].nsp`, where `[vN]` is the version.

- a file matches the catalog entry with the same TitleID; without an entry it shows its file name and no cover;
- updates (TitleID low bits `0x800`) and DLC (`0x001`–`0x7FF`) match their base game: base = `tid & ~0xFFF`, DLC base = `(tid & ~0xFFF) ^ 0x1000`;
- several files of a game (versions, formats) are offered in a sheet, newest first;
- with at least one source, the library shows only the games that have a file (installed and queued ones too); **Show every game** shows the whole catalog. With no source nothing changes;
- Download reads the file over HTTP with `Range` requests (`206 Partial Content` is required) and installs it through the PC packages' path, in the same queue as the other downloads;
- indexes are kept in `library/cache/files/`, and their last good copy shows when the server is away. `library/cache/file_sources.json` keeps the addresses and the filter. Limits: 8 MiB an index, 50,000 files, 2 levels of `directories`, 2 KiB an address;
- `directories`: the Tinfoil custom index page (https://blawar.github.io/tinfoil/custom_index/) gives the `directories` key a place in the format but does not say what it means. This build treats each entry as the address of another index in the same format, read as if the user had added it, followed two levels down, each address read once. That is an assumption, not a documented rule; if the Tinfoil format defines it differently, this section changes with it;
- the logs never show an address' user or password. The queue file does not keep the address with its credentials: it keeps only the id of the configured source (a hash of the address without its user and password). When the install resumes, the address is looked up again among the sources the user has kept. If that source has been removed, the install fails with a message saying the source was removed, and the user adds it again to continue.

A local test setup is in `tools/library-index/README.md`.

## Statistics

Instead of asking the trackers, the sources of each game can come from a file of statistics, read with the catalog. Equinox ships no address for it:

1. A URL you type in the room (X, "Statistics URL", under "Library URL"). Empty by default. Only `http://` and `https://`.
2. Without one, a file beside the catalog on the card: `sdmc:/equinox/library/library_stats.json`, if it is there.

It is a JSON object: each key is a `topic_id` as text, each value an object with `seeds` and, optionally, `leeches`, whole numbers from 0 to 2147483647. Made-up example:

```json
{
  "100001": {"seeds": 42, "leeches": 3},
  "100002": {"seeds": 0},
  "100003": {"seeds": 7, "leeches": 12}
}
```

- A game whose `topic_id` is in the file shows its `seeds` as its sources and its `leeches` as downloading, over what the catalog itself says, and its trackers are not asked. A game that is not in it goes on as above: its trackers, then the peers an announce gave ("N+ peers").
- An entry whose key is not digits, or whose `seeds` is missing, negative, not whole or past 2147483647, is left out; `leeches` like that is not shown. A file that is not a JSON object is not used.
- At most 16 MiB. From a URL it is downloaded when you update the catalog, or when the copy kept is a day old; the copy is kept on the card (`library/cache/stats.json`) and used when a download fails, for a week at most: past that its games go back to their trackers. Typing another address deletes the copy of the old one.

X, "Sort by", "Most sources" orders by the values kept when you pick it: it does not wait for the trackers, and it does not move while they answer. Games without a value go last.
