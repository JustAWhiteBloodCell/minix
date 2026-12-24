#!/usr/bin/env python3
"""Give the files of a directory over HTTP, with byte ranges.

    python3 harness/mxh/httpserve.py [--bind ADDRESS] PORT [DIRECTORY]

The network boot needs ranges (RFC 9110, "Range" and "206 Partial
Content"): with UEFI, iPXE reads the boot image as a disk (HTTP SAN boot),
one part at a time. "python3 -m http.server" gives only full files.
"""
import os
import sys

# Python puts the directory of a program first on the module path. Here that
# is harness/mxh, and its inspect.py hides the module inspect of Python,
# which argparse uses.
if __name__ == "__main__" and sys.path[:1] == [os.path.dirname(os.path.abspath(__file__))]:
    del sys.path[0]

import argparse
import functools
import http.server
import re
import shutil


class RangeHandler(http.server.SimpleHTTPRequestHandler):
    """A request handler that also gives one byte range of a file. The
    connection stays open after a request (HTTP/1.1): iPXE sends many."""

    protocol_version = "HTTP/1.1"

    def send_head(self):
        match = re.fullmatch(r"bytes=(\d*)-(\d*)", self.headers.get("Range", ""))
        path = self.translate_path(self.path)
        if match is None or not os.path.isfile(path) or match[0] == "bytes=-":
            return super().send_head()
        size = os.path.getsize(path)
        if match[1]:
            first = int(match[1])
            last = min(int(match[2]), size - 1) if match[2] else size - 1
        else:
            first, last = max(size - int(match[2]), 0), size - 1
        if first > last or first >= size:
            self.send_response(416)
            self.send_header("Content-Range", f"bytes */{size}")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return None
        f = open(path, "rb")
        f.seek(first)
        self.send_response(206)
        self.send_header("Content-Type", self.guess_type(path))
        self.send_header("Content-Range", f"bytes {first}-{last}/{size}")
        self.send_header("Content-Length", str(last - first + 1))
        self.send_header("Accept-Ranges", "bytes")
        self.end_headers()
        self.range_left = last - first + 1
        return f

    def copyfile(self, source, outputfile):
        left = getattr(self, "range_left", None)
        if left is None:
            return shutil.copyfileobj(source, outputfile)
        self.range_left = None
        while left > 0:
            data = source.read(min(left, 1 << 20))
            if not data:
                break
            outputfile.write(data)
            left -= len(data)

    def end_headers(self):
        if not self._headers_buffer or b"Accept-Ranges" not in b"".join(self._headers_buffer):
            self.send_header("Accept-Ranges", "bytes")
        super().end_headers()


def server(port: int, directory: str, bind: str = "") -> http.server.ThreadingHTTPServer:
    """Return a server for directory on port (0: a free port)."""
    handler = functools.partial(RangeHandler, directory=directory)
    return http.server.ThreadingHTTPServer((bind, port), handler)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--bind", default="", help="the address to listen on (all)")
    parser.add_argument("port", type=int)
    parser.add_argument("directory", nargs="?", default=os.getcwd())
    args = parser.parse_args()
    with server(args.port, args.directory, args.bind) as httpd:
        print(f"serving {args.directory} on port {httpd.server_address[1]}", flush=True)
        httpd.serve_forever()
    return 0


if __name__ == "__main__":
    sys.exit(main())
