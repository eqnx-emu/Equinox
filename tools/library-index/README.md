# Library file sources: local test setup

A file source is an index JSON (Tinfoil style: `{"files": [{"url", "size"}], "directories": []}`)
that the Library reads from an address you add in **Options > File sources**.
Each file's name carries its TitleID and version, for example
`Name [0100CAFE00000800][v65536].nsp`. The Library matches a file to a game by TitleID.

## What you need

- A Switch with Equinox built from this branch (the `Equinox.nro` artifact).
- A PC on the same network as the Switch.
- **A free homebrew `.nsp` only.** Do not use a commercial game for this test.

## Steps

1. **Pick the file and read its TitleID.** Use the TitleID that is inside your homebrew
   (16 hex digits, starting `0100`). Call it `<TID>`.
2. **Make a folder** and copy the homebrew into it, named
   `Homebrew [<TID>][v0].nsp` (the `[v0]` part is the version; use the real one if you know it).
3. **Write `index.json`** in the same folder. Use the sample in `sample/index.json` as the model:
   - one entry in `files` per file: `"url"` is the file name (relative to the index, so it is
     resolved from where `index.json` is served), and `"size"` must be the **real size in bytes**
     of the file (`(Get-Item file).Length` in PowerShell, or `stat -c %s file` in bash).
4. **Serve the folder** with the Range-capable server (Range requests are needed for the install):

   ```
   python tools/library-index/serve_range.py <folder> 8000
   ```

   Check it answers: `curl -I http://127.0.0.1:8000/index.json` must give `200 OK`.
5. **Add the source on the Switch:** open the Library, press **Options**, then **File sources**,
   then **Add an index address**, and type `http://<PC-LAN-IP>:8000/index.json`.
6. **Check the list:** with at least one source, the Library shows only the games that have a
   file. Your homebrew's game must be there. Turn on **Show every game** to see the full catalog.
7. **Install:** open the game and press **Download**. Watch it in **Downloads**: the file
   should show progress and then install. A file that is already queued is not queued again.
8. **Credentials check:** if you put `user:pass@` in the address, the password must not appear in
   the Downloads room, in the notices, or in the logs.

## Expected results

| Check | Expected |
|---|---|
| Index loads with no catalog entry | The game shows its file name as the title and no cover |
| Game with a file, no sources | Library unchanged |
| Sources set, filter on | Only games with a file |
| Download | Read over HTTP with Range requests, then installed; progress in Downloads |
| Server down | The last good copy of the index still shows its files |

## Notes

- The sample in `sample/` uses fake TitleIDs (`0100CAFE...`) and no real files. Only the
  index and catalog shapes are an example; the install test needs your own homebrew file.
- Server must answer `206 Partial Content` for Range requests. A server that ignores Range
  cannot install a file, and Equinox says so.
