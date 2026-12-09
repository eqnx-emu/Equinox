# Third-Party Notices

Equinox is licensed under the GNU General Public License v3.0 (see [LICENSE](LICENSE)).
The components below were copied into this repository and keep their own license and
authorship. Libraries used as submodules or system packages are credited in the
[README](README.md#credits).

## PiPEnx torrent engine

Source: <https://github.com/i3sey/pipensx>, commit `5f1bcae52635ab3fe1efc18167fb86e1d8d31659`.

`app/src/torrent/core/` is a port of the BitTorrent core of PiPEnx (`src/core` and
`src/platform/storage.c`): `bencode`, `metainfo`, `sha1`, `piece`, `peer`, `tracker`, `net`,
`util`, `storage`, `torrent`, `mse`, `seed_cache` and `dht` (the glue over jech's DHT, below). Copyright the PiPEnx authors. Licensed under the GNU General
Public License v3.0, the same license as Equinox.

Changed by Equinox (December 2026): holepunch, magnet links, web seeds, UPnP,
the peer handoff, the log file and the telemetry switch were removed; the buffer limits were
lowered; a Winsock branch and UTF-8 path handling were added for the desktop build; MSE uses
mbedTLS on every target and gained the receiving side, for peers that dial in. Each file names its origin in its first
comment.

The DHT came back later in December 2026, with its tables capped for the Switch's memory and a
hold that stops it during a stream or while a runner is open.

`sha1.c` contains, for platforms other than the Switch, a public domain SHA-1 implementation
based on Steve Reid's code.

## DHT

Source: <https://github.com/jech/dht>, as embedded in PiPEnx (`vendor/dht`, same commit as
above).

`app/src/torrent/vendor/dht/` is copyright Juliusz Chroboczek and licensed under the MIT
license. Its source files are unchanged and retain the full notice.

## PiPEnx package installer

Source: <https://github.com/i3sey/pipensx>, commit `5f1bcae52635ab3fe1efc18167fb86e1d8d31659`.

`app/src/install/` is a port of the NSP/NSZ installer of PiPEnx (`src/install`):
`package_stream`, `install_journal`, `install_backend` with its Switch and PC backends,
`content_meta`, `content_registration`, `ticket_rights`, and `discardSavedInstall` of
`system_cleanup` (as `install_cleanup.cpp`). Copyright the PiPEnx authors. Licensed under the
GNU General Public License v3.0, the same license as Equinox.

Changed by Equinox (December 2026): the benchmark mode, the diagnostic reports, the install
liveness marker, the title footprint and removal helpers and the console-wide orphan cleanup
were removed; the telemetry calls compile to nothing; off the Switch, AES comes from mbedTLS
and the PC backend uses `std::filesystem`; a write-ahead ledger of what an install creates on
the console was added to the Switch backend. Each file names its origin in its first comment.
`parted_file.hpp` is Equinox's own.

## libutp

Source: the copy in `vendor/libutp` of PiPEnx (<https://github.com/i3sey/pipensx>, commit
`5f1bcae52635ab3fe1efc18167fb86e1d8d31659`), which is BitTorrent's libutp
(<https://github.com/bittorrent/libutp>).

`extern/libutp/` holds those sources: the uTP transport (BEP 29) of the torrent engine.
Copyright (c) 2010-2013 BitTorrent, Inc. MIT License, in `extern/libutp/LICENSE`.

Changed by Equinox (December 2026): `CMakeLists.txt` was added; `utp_types.h` no longer defines
`bool` where C already has it (C23); destroying a context frees the sockets still open
(`utp_free_sockets`). Each change is marked "Equinox" in the source.

## libnx-ipcext

Source: <https://github.com/XorTroll/libnx-ext>, commit
`ddd3977033f81af583fe05d34a8feacb09c0c3e9`.

`extern/libnx-ipcext/` holds the part of libnx-ipcext the installer calls on the Switch: the
`es`, `ns-ext` and `ncm-ext` headers, `es.c`, `ns-ext.c` and the two helper headers they
include (`ext.h`, `guard.h`). Copyright (c) 2025 XorTroll. MIT License, in
`extern/libnx-ipcext/LICENSE`. `include/switch-ipcext.h` was cut down to those three headers.

Zstandard (BSD license) is not copied: the installer links the `zstd` package the build already
uses.

## picohttpparser

Source: <https://github.com/h2o/picohttpparser>, commit
`dd573d8fa9264c646a400e96ce9f07dea6f156e4`.

`extern/picohttpparser/` holds `picohttpparser.c` and `picohttpparser.h` unchanged: the request
parser of the browser manager (`app/src/web/`). Copyright (c) 2009-2014 Kazuho Oku, Tokuhiro
Matsuno, Daisuke Murase, Shigeo Mitsunari. MIT License (or the Perl license), in the header of
both files.
