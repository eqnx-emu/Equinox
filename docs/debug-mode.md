# Equinox debug mode: data format (v1)

The contract between Equinox, the runners and Solstice. One JSON object per line (JSON lines, UTF-8).
A value that is not known is `null` or left out. Never an address, a key or a personal name; the only
name is the console's (`client`).

## Common fields

- `t`: Unix time in milliseconds (console clock).
- `k`: the kind of line, below.

## Kinds

### `info` (once per session, first line)
`equinox` (version), `fw` (firmware), `model` (Switch model), `client` (console name),
`host_app` (the GameStream version the PC reports; Solstice adds its own version on its side),
`video`: `{w, h, fps, kbps, codec, hdr, queue (frames queue size), decoder ("hw" or "sw"), handheld}`,
`debug_version`: 1. A session without a stream has no `host_app` and no `video`.

### `s`: a sample from Equinox, once per second
Stream (null without a stream):
`rx_fps`, `dec_fps`, `shown_fps` (new frames put on screen, not redraws of the last one),
`gap_ms` (the longest wait for a new frame this second), `net_lost` (frames lost on the network this second),
`queue_drop` (frames dropped by the frame queue), `kbps_ask` (the bitrate the PC encodes at: the chosen
one, or what the network allows when the PC adjusts it), `kbps_real`, `w`, `h`, `fps`, `codec`,
`loss_pct`, `rtt_ms`, `rtt_var_ms`, `host_ms` (average frameHostProcessingLatency), `host_ms_max`,
`recv_ms`, `dec_ms`, `queue_ms` (frames in the queue after the draw × a frame time), `render_ms`,
`total_ms` (estimated end-to-end), `wait_ms_avg` and `wait_ms_p95` (from the decoder to the screen, for
the frames shown this second), `hold_late` (Lowest latency only: a late frame is shown instead of
dropped, up to 4 draws behind; switched in the in-game menu in debug mode), `poor` (bool),
`idr` (keyframe requests this second), `dec_mhz`.

Controller: `poll_ms` (real interval between polls, average), `poll_max_ms` (longest interval
since the last sample), `send_ms` (read to send, average).

Console: `cpu` (array, % busy per core), `mem_used_mb` (in use by malloc), `mem_heap_mb` (the part of the
heap malloc has taken), `mem_total_mb` (what the app may use),
`cpu_mhz`, `gpu_mhz`, `emc_mhz`, `temp_c`, `bat_pct`, `charging` (bool), `bat_mv`, `docked` (bool).

Network: `net` (`"wifi"`, `"ethernet"` or null), `wifi_bars` (0-3), `ts_path` (`"direct"`, `"relay"`,
`"peer_relay"` or null when Tailscale is off).

Cost: `dbg_us` (time spent building this sample, microseconds), `dbg_send_us` (time the sending thread
spent in its last round, microseconds), `dbg_queue` (bytes of this session waiting to be sent).

### `e`: an event
`ev`: one of `stream_start`, `stream_end`, `error`, `reconnect`, `poor_on`, `poor_off`, `docked`,
`handheld`, `sleep`, `wake`, `resolution`, `capacity_test`, `mark` (marked by the user), `bitrate` (the PC
changed the stream's bitrate to fit the network; `msg` "old > new kbps"), `runner_start`,
`runner_end`; from the runners also `menu_open`, `menu_close`, `save_state`, `load_state`, `resume`,
`reset`, `speed`. `msg`: free text, short. Readers keep events they do not know.

A runner's own `info` line has `core`, `version` (the runner's), `game` (title) and `debug_version`.

### `r`: a sample from a runner (emulator), once per second
`core` (snes9x, mgba, gambatte, fceumm, pcsx-rearmed), `game_fps`, `frame_ms`, `frame_ms_max`, `speed` (1, 2, 3),
`audio_underruns`, `audio_overruns`, `cpu` (% of the runner's core), `bat_pct`. Above 1x speed no audio is played, so
the two audio counts are left out.

### `h`: a sample from the host (written by Solstice, never sent by the client)
`cap_ms`, `enc_ms`, `cap_fps`, `sent_fps`, `gpu_pct`, `enc_pct`, `game_fps` (null when it cannot be
read without injecting into the game).

## Transport (Equinox to Solstice)

`POST https://<host>:<https port>/solstice/debug?uniqueid=<client id>&session=<session id>`

- Body: JSON lines, at most 256 KB per request. Only paired clients (client certificate).
- `session`: made by the client, `YYYYMMDD-HHMMSS-xxxx` (4 hex digits). One per stream; a card file
  sent later keeps its own, so runner files arrive as `runner-YYYYMMDD-HHMMSS-<core>`. The host accepts
  1 to 64 characters of `[A-Za-z0-9-]` and answers 400 to anything else. Several requests with the
  same session append to the same file.
- Answer: `<root status_code="200"/>`. A host without the endpoint answers 404: then the client only
  keeps the card copy.
- The client sends in batches from a low-priority thread, never blocking video or input. When the PC
  is away it keeps the lines and sends them later, within a size limit.

## Files

- Console: `sdmc:/equinox/debug/<session>.jsonl` (no stream, or not sent yet). At most 20 MB in all,
  oldest removed first.
- Runners: when `sdmc:/equinox/debug/enabled` exists, a runner writes
  `sdmc:/equinox/debug/runner-<YYYYMMDD-HHMMSS>-<core>.jsonl` (`info`, `r` and `e` lines). Equinox sends
  these at the next stream with their own session id, or leaves them on the card.
- Solstice: `<config dir>/debug/<session>.jsonl`, the client's lines plus `h` lines, one file per
  session; at most 20 MB per session and 200 MB in all, oldest removed first.
