/* How Equinox names itself to trackers and peers. */
#pragma once

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif

#define TORRENT_USER_AGENT "Equinox/" APP_VERSION
/* Azureus-style peer id prefix, 8 bytes; 12 random bytes follow. */
#define TORRENT_PEER_ID_PREFIX "-EQ0001-"
