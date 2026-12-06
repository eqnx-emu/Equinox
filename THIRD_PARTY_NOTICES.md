# Third-Party Notices

Equinox is licensed under the GNU General Public License v3.0 (see [LICENSE](LICENSE)).
The components below were copied into this repository and keep their own license and
authorship. Libraries used as submodules or system packages are credited in the
[README](README.md#credits).

## PiPEnx torrent engine

Source: <https://github.com/i3sey/pipensx>, commit `5f1bcae52635ab3fe1efc18167fb86e1d8d31659`.

`app/src/torrent/core/` is a port of the BitTorrent core of PiPEnx (`src/core` and
`src/platform/storage.c`): `bencode`, `metainfo`, `sha1`, `piece`, `peer`, `tracker`, `net`,
`util`, `storage` and `torrent`. Copyright the PiPEnx authors. Licensed under the GNU General
Public License v3.0, the same license as Equinox.

Changed by Equinox (December 2026): the DHT, uTP, MSE/RC4 encryption, peer exchange,
holepunch, magnet links, web seeds, UPnP, seeding and uploading, the log file and the
telemetry switch were removed; the peer and buffer limits were lowered; a Winsock branch and
UTF-8 path handling were added for the desktop build. Each file names its origin in its first
comment.

`sha1.c` contains, for platforms other than the Switch, a public domain SHA-1 implementation
based on Steve Reid's code.
