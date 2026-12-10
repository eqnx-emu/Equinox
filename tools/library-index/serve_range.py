#!/usr/bin/env python3
"""Serve a folder over HTTP with Range support, for testing Equinox file sources.

Python's own http.server ignores the Range header, and the library's install
path needs a 206 Partial Content answer. This server answers Range requests
for files and serves the index JSON as-is.

Usage:
    python serve_range.py <folder> [port]

Example:
    python serve_range.py tools/library-index/sample 8000
    # then add  http://<this PC's LAN IP>:8000/index.json  in the Library options

Only use it on your own network. It serves the folder and nothing outside it.
"""

import os
import re
import sys
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote, urlsplit

RANGE_RE = re.compile(r"^bytes=(\d*)-(\d*)$")


class RangeHandler(SimpleHTTPRequestHandler):
    def send_head(self):
        path = self.translate_path(self.path)
        if os.path.isdir(path) or not os.path.isfile(path):
            return super().send_head()

        size = os.path.getsize(path)
        header = self.headers.get("Range")
        if not header:
            return super().send_head()

        match = RANGE_RE.match(header.strip())
        if not match or (match.group(1) == "" and match.group(2) == ""):
            self.send_error(416, "Bad Range")
            return None

        start_s, end_s = match.groups()
        if start_s == "":
            # Suffix range: the last N bytes.
            length = int(end_s)
            start = max(0, size - length)
            end = size - 1
        else:
            start = int(start_s)
            end = int(end_s) if end_s else size - 1
            end = min(end, size - 1)
        if start >= size or start > end:
            self.send_response(416)
            self.send_header("Content-Range", f"bytes */{size}")
            self.end_headers()
            return None

        f = open(path, "rb")
        f.seek(start)
        self.send_response(206)
        self.send_header("Content-Type", self.guess_type(path))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.send_header("Content-Length", str(end - start + 1))
        self.send_header("Last-Modified", self.date_time_string(os.path.getmtime(path)))
        self.end_headers()
        # Hand the open file to copyfile via a bounded reader.
        self._range_left = end - start + 1
        return f

    def copyfile(self, source, outputfile):
        left = getattr(self, "_range_left", None)
        if left is None:
            return super().copyfile(source, outputfile)
        while left > 0:
            chunk = source.read(min(65536, left))
            if not chunk:
                break
            outputfile.write(chunk)
            left -= len(chunk)
        self._range_left = None

    def end_headers(self):
        self.send_header("Accept-Ranges", "bytes")
        super().end_headers()

    def log_message(self, fmt, *args):
        # Log the path only: no query strings or Authorization headers.
        path = urlsplit(self.path).path
        sys.stderr.write(f"{self.address_string()} {self.command} {unquote(path)} -> {args[1] if len(args) > 1 else ''}\n")


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    root = os.path.abspath(sys.argv[1])
    port = int(sys.argv[2]) if len(sys.argv) > 2 else 8000
    if not os.path.isdir(root):
        print(f"Not a folder: {root}")
        return 2

    os.chdir(root)
    server = ThreadingHTTPServer(("0.0.0.0", port), RangeHandler)
    print(f"Serving {root} on http://0.0.0.0:{port}/ (Ctrl+C to stop)")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
