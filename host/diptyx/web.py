# SPDX-License-Identifier: MIT
#
# Copyright © 2026 Keith Packard
#
# Permission is hereby granted, free of charge, to any person obtaining a copy of this
# software and associated documentation files (the "Software"), to deal in the Software
# without restriction, including without limitation the rights to use, copy, modify, merge,
# publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
# to whom the Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all copies or
# substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
# PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
# FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
# OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.

"""The Diptyx's web transfer API, which the device serves while "Transfer files over Wi-Fi"
runs: GET /api/list?path= (a folder's entries), GET, PUT, and DELETE /api/file?path=, and
POST /api/mkdir?path=, with paths from the card's root. With a password set on the device,
every request is answered by HTTP Digest, under any user name.
"""

import getpass
import json
import os
import socket
import struct
import sys
import time
import urllib.parse

import requests
from requests.auth import HTTPDigestAuth

HOST = "diptyx.local"


def add_arguments(ap):
    ap.add_argument("--host", default=os.environ.get("DIPTYX_HOST", HOST),
                    help=f"the device's name or address (default $DIPTYX_HOST, else {HOST})")
    ap.add_argument("--password", default=os.environ.get("DIPTYX_PASSWORD"),
                    help="the web page's password, if the device has one (default $DIPTYX_PASSWORD; "
                         "asked for when needed)")


def card_path(path):
    """A path on the card, from its root: "books/a.epub" and "/books/a.epub" are the same."""
    path = "/" + path.strip("/")
    return path


def resolve(host):
    """The host's address: the system's resolver first, then, for a .local name, a one-shot
    mDNS query (RFC 6762, section 5.1) sent from an ordinary port, which responders answer
    directly, for hosts without an mDNS resolver of their own."""
    try:
        return socket.gethostbyname(host)
    except OSError:
        if not host.endswith(".local"):
            return None
    query = struct.pack(">HHHHHH", 0, 0, 1, 0, 0, 0)
    query += b"".join(bytes([len(p)]) + p.encode() for p in host.rstrip(".").split(".")) + b"\0"
    query += struct.pack(">HH", 1, 1)  # A, IN
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 255)
        sock.settimeout(0.5)
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            sock.sendto(query, ("224.0.0.251", 5353))
            try:
                while True:
                    reply, _ = sock.recvfrom(1500)
                    address = answer_address(reply)
                    if address:
                        return address
            except socket.timeout:
                continue
    return None


def answer_address(reply):
    """The first A record's address in a DNS reply, or None."""
    def skip_name(offset):
        while reply[offset]:
            if reply[offset] & 0xC0 == 0xC0:
                return offset + 2
            offset += reply[offset] + 1
        return offset + 1
    try:
        questions, answers = struct.unpack_from(">HH", reply, 4)
        offset = 12
        for _ in range(questions):
            offset = skip_name(offset) + 4
        for _ in range(answers):
            offset = skip_name(offset)
            kind, _, _, length = struct.unpack_from(">HHIH", reply, offset)
            offset += 10
            if kind == 1 and length == 4:
                return socket.inet_ntoa(reply[offset:offset + 4])
            offset += length
    except (struct.error, IndexError):
        pass
    return None


class Device:
    def __init__(self, args):
        address = resolve(args.host)
        if not address:
            sys.exit(f"could not find {args.host}: start \"Transfer files over Wi-Fi\" in the Diptyx's "
                     "main menu, or give its address with --host")
        self.base = f"http://{address}"
        self.session = requests.Session()
        self.password = args.password
        if self.password is not None:
            self.session.auth = HTTPDigestAuth("diptyx", self.password)
        self.ready = False

    def connect(self):
        """Reach the device once, asking for its password if it has one. The device refuses an
        upload before reading it when the password is missing, so the Digest challenge is
        taken here, from a listing, and each later request answers it from the start."""
        if self.ready:
            return
        listing = f"{self.base}/api/list?path=%2F"
        try:
            probe = self.session.get(listing, timeout=15)
            if probe.status_code == 401 and self.password is None:
                if not sys.stdin.isatty():
                    sys.exit("the Diptyx asks for its web page's password: give it with --password or $DIPTYX_PASSWORD")
                self.session.auth = HTTPDigestAuth("diptyx", getpass.getpass("The Diptyx's web page password: "))
                probe = self.session.get(listing, timeout=15)
        except requests.ConnectionError:
            sys.exit(f"could not reach {self.base}: start \"Transfer files over Wi-Fi\" in the Diptyx's "
                     "main menu, or give its address with --host")
        except requests.Timeout:
            sys.exit(f"{self.base} did not answer: the Diptyx may be busy, or have restarted")
        if probe.status_code == 401:
            sys.exit("the device refused the password")
        self.ready = True

    def request(self, method, api, path, **kwargs):
        self.connect()
        url = f"{self.base}/api/{api}?path={urllib.parse.quote(path, safe='')}"
        try:
            return self.session.request(method, url, timeout=600, **kwargs)
        except (requests.ConnectionError, requests.Timeout) as e:
            sys.exit(f"the connection to {self.base} failed: {e}")

    def list(self, path):
        """A folder's entries, each {"name", "dir", "size"}, or None if it is not a folder."""
        response = self.request("GET", "list", path)
        return json.loads(response.text) if response.ok else None

    def get(self, path, out):
        """Write a file into the open file out; returns the device's error, or None."""
        response = self.request("GET", "file", path, stream=True)
        if not response.ok:
            return response.text
        for chunk in response.iter_content(65536):
            out.write(chunk)
        return None

    def put(self, path, data):
        response = self.request("PUT", "file", path, data=data)
        return None if response.ok else response.text

    def delete(self, path):
        response = self.request("DELETE", "file", path)
        return None if response.ok else response.text

    def mkdir(self, path):
        """Make a folder and those above it; one that exists already is fine."""
        parts = [p for p in path.split("/") if p]
        for i in range(len(parts)):
            self.request("POST", "mkdir", "/" + "/".join(parts[:i + 1]))  # refused when it exists
