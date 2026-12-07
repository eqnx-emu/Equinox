# Manage Equinox from the browser

A page served by the console on your network: change settings, see and delete installed games
(base, update and DLC apart), back up saves as a .zip, and install .nsp/.nsz files by dropping
them on the page.

## Turning it on

Settings > System > Manage from the browser. It is off by default. On, the screen shows the
address (and a QR code for it), a 6-digit PIN, how many browsers are connected and the last
thing done from one. The server runs while the setting is on and Equinox is open; it stops
during a stream or a game and comes back after.

Open the address in a browser on a PC or phone on the same network and type the PIN.

## Security

- **No HTTPS.** Everything, the PIN included, crosses the network in clear text. Use it on
  your own network only.
- Only private addresses may connect: 10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16 and
  100.64.0.0/10 (Tailscale). Anything else is closed at once. The page must be opened by the
  console's IP address: a host name, Tailscale's MagicDNS name included, is refused (against
  DNS rebinding).
- The PIN gives a session cookie (HttpOnly, SameSite=Strict) for up to 12 hours, 2 hours idle.
  At most 8 sessions. "End sessions" on the console signs every browser out; a new PIN does not.
- After 5 wrong PINs the login waits 30 s, doubling up to 15 minutes. After 20 wrong PINs in a
  row the console draws a new PIN. The lock is the same for every browser: someone on your
  network typing wrong PINs keeps everyone out until it ends (a session already open goes on).
- Changes need a header only the page sends (against cross-site requests). Deleting a game or
  content, cancelling an install and saving settings ask for confirmation on the page.

## Away from home (Tailscale)

In builds with Equinox's own Tailscale (`EQX_TAILSCALE`), with "Play away from home" on and
signed in, the server also answers on the console's tailnet address (100.x), shown on the same
screen with the same PIN. The server restarts by itself when that address comes or goes.

Without it, a Tailscale subnet router at home (a PC or router advertising your LAN, e.g.
`tailscale up --advertise-routes=192.168.0.0/24`) reaches the LAN address from the tailnet.
The console then sees the router's LAN address, which the filter accepts.

## Installing

Drop .nsp and .nsz files (several at once). Other files are left out. The page checks the
space first: the files wait in `sdmc:/equinox/web/uploads/<batch>/` until installed (the SD card
needs room for them plus 256 MB, and for the install too when it goes to the SD card; the
console memory needs room for the install plus 512 MB). Equinox installs the base game first,
then updates, then DLC, and deletes the files when it is done. A file over 4 GiB is kept as a
folder of parts (`00`, `01`, ...), which a FAT32 card takes; the installer reads it the same. A cut upload is deleted at once;
folders left by a power cut are deleted at the next start.

A game, its update or DLC is not deleted while that game runs (suspended behind Equinox).

Installs started from the browser show on the page, not in the Downloads room. A failed one is
removed from the page (Cancel), which deletes its files.

## Save backups

A .zip with one folder per game and per user (`Game [0100…]/Luiz/…`, `Console/` for device
saves). Each save is opened read-only. A save the console will not open (the game behind
Equinox holds it) becomes an `ERROR.txt` in its folder; the others are still in the archive. The zip has no ZIP64: more than 65 535 files or 4 GiB is
refused.

Restoring is not there yet. It would need: writing a save opened read-write
(`fsOpenSaveDataFileSystem`) with commit (`fsdevCommitDevice`), creating the save when the game
has none for that user (`fsCreateSaveDataFileSystem` with the size from the game's control
data), checks that the zip belongs to that game and fits the save's size and journal, and
refusing while the game runs.

## When something fails

A route that fails answers 500 with the reason (`{"error":"internal","detail":...}`), shown on
the page; the app goes on. Failures, changes and answers other than 2xx/3xx go to
`sdmc:/equinox/library.log` (written in the background: a crash right after may lose the last
line). A build with `-DEQX_NXLINK=ON` sends every request and the app's log to `nxlink -s` on
the PC that sent the NRO, as it happens.

## Cost

The server is one thread with at most 4 connections and fixed buffers (64 KB in and 32 KB out
each, 384 KB) allocated when it starts and freed when it stops: nothing while it is off. The
page (HTML, CSS, JS) is about 28 KB in romfs.
