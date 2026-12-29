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

"""A 9P2000.L client for the Diptyx's file server on its second USB serial port.

Linux can mount the card with its own 9P client (duodecimo mount); this one serves the
commands that copy files without mounting (duodecimo cp, ls, rm over USB) and the tests.
"""

import errno
import os
import struct
import time

import serial

NOFID = 0xFFFFFFFF
NOTAG = 0xFFFF

Rlerror = 7
Tstatfs, Tlopen, Tlcreate = 8, 12, 14
Trename, Tgetattr, Tsetattr = 20, 24, 26
Treaddir, Tfsync = 40, 50
Tmkdir, Trenameat, Tunlinkat = 72, 74, 76
Tversion, Tattach, Twalk = 100, 104, 110
Tread, Twrite, Tclunk, Tremove = 116, 118, 120, 122

O_RDONLY, O_WRONLY, O_RDWR = 0, 1, 2
O_CREAT, O_TRUNC = 0o100, 0o1000
AT_REMOVEDIR = 0x200


class Error(OSError):
    pass


def _s(text):
    data = text.encode()
    return struct.pack("<H", len(data)) + data


class Reader:
    def __init__(self, data):
        self.data, self.pos = data, 0

    def take(self, fmt):
        values = struct.unpack_from(fmt, self.data, self.pos)
        self.pos += struct.calcsize(fmt)
        return values if len(values) > 1 else values[0]

    def str(self):
        n = self.take("<H")
        value = self.data[self.pos:self.pos + n].decode()
        self.pos += n
        return value

    def qid(self):
        return self.take("<BIQ")

    def rest(self):
        return self.data[self.pos:]


class Client:
    """A session with the file server; use as a context manager."""

    def __init__(self, port, msize=16384, timeout=30, console=False, private=None):
        # private: "ro" or "rw" shows the firmware's own data (book_data), read-only or not;
        # hidden otherwise.
        self.private = private
        self.port = serial.Serial()
        self.port.port = port
        self.port.baudrate = 115200
        self.port.timeout = timeout
        # DTR set and RTS clear before opening: on the X3's USB-Serial/JTAG port, the lines
        # the kernel raises on open would otherwise reset the chip.
        self.port.dtr, self.port.rts = True, False
        self.port.open()
        # A reply the device was sending when the last session's port closed comes as soon
        # as the port is open again: let it arrive, and drop it.
        time.sleep(0.1)
        self.port.reset_input_buffer()
        self.console = console
        if console:
            self._begin_console_session()
        self.tag = 0
        self.next_fid = 1
        self.msize = self.version(msize)
        self.root = 0
        self.attach(self.root)

    # The X3 has one port, its console, which a session borrows: its "9p" command lends it
    # once the main loop has closed the book's view ("9p: serving"), and END in place of a
    # message gives it back ("9p: ended").
    END = b"~9p end\n"

    def _console_line(self, prefix, timeout):
        """The next console line beginning with prefix, skipping the log's lines."""
        end = time.time() + timeout
        line = b""
        while time.time() < end:
            c = self.port.read(1)
            if not c:
                continue
            if c != b"\n":
                line += c
                continue
            text = line.decode("utf-8", "replace").strip()
            line = b""
            if text.startswith(prefix):
                return text
        raise TimeoutError(f"the device did not answer {prefix!r}")

    def _begin_console_session(self):
        self.port.write(b"\n9p\n")
        # The main loop takes it between passes, which a chapter compiling can make long.
        self._console_line("9p: serving", 120)

    def close(self):
        if self.console and self.port.is_open:
            try:
                self.port.write(self.END)
                self.ended = self._console_line("9p:", 10)   # how the device says it ended
            except (OSError, TimeoutError):
                pass
        self.port.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    # --- messages ---

    def rpc(self, type_, body):
        tag = self.tag if type_ != Tversion else NOTAG
        self.tag = (self.tag + 1) % 0xFFFF
        msg = struct.pack("<IBH", 7 + len(body), type_, tag) + body
        self.port.write(msg)
        head = self.port.read(7)
        if len(head) < 7:
            raise TimeoutError("the Diptyx's file server did not answer")
        size, rtype, rtag = struct.unpack("<IBH", head)
        data = self.port.read(size - 7)
        if len(data) < size - 7 or rtag != tag:
            raise Error(errno.EPROTO, "garbled reply from the file server")
        if rtype == Rlerror:
            code = struct.unpack("<I", data[:4])[0]
            raise Error(code, os.strerror(code))
        if rtype != type_ + 1:
            raise Error(errno.EPROTO, f"unexpected reply {rtype} to {type_}")
        return Reader(data)

    def fid(self):
        self.next_fid += 1
        return self.next_fid

    def version(self, msize):
        r = self.rpc(Tversion, struct.pack("<I", msize) + _s("9P2000.L"))
        size = r.take("<I")
        if r.str() != "9P2000.L":
            raise Error(errno.EPROTO, "the file server does not speak 9P2000.L")
        return size

    def attach(self, fid):
        aname = "private=" + self.private if self.private else ""
        return self.rpc(Tattach, struct.pack("<II", fid, NOFID) + _s(os.environ.get("USER", "diptyx")) + _s(aname) +
                        struct.pack("<I", os.getuid() if hasattr(os, "getuid") else 0)).qid()

    def walk(self, path, fid=None):
        """A new fid for path (relative to the card's top), raising when it does not exist."""
        names = [n for n in path.split("/") if n]
        new = fid or self.fid()
        r = self.rpc(Twalk, struct.pack("<IIH", self.root, new, len(names)) + b"".join(_s(n) for n in names))
        if r.take("<H") != len(names):
            raise Error(errno.ENOENT, path)
        return new

    def clunk(self, fid):
        self.rpc(Tclunk, struct.pack("<I", fid))

    def getattr(self, fid):
        r = self.rpc(Tgetattr, struct.pack("<IQ", fid, 0x7FF))
        r.take("<Q")
        qid = r.qid()
        mode, uid, gid, nlink, rdev, size = r.take("<IIIQQQ")
        r.take("<QQ")
        atime = r.take("<QQ")[0]
        mtime = r.take("<QQ")[0]
        return {"qid": qid, "mode": mode, "size": size, "mtime": mtime, "dir": bool(qid[0] & 0x80)}

    def lopen(self, fid, flags):
        r = self.rpc(Tlopen, struct.pack("<II", fid, flags))
        r.qid()
        return r.take("<I")

    def lcreate(self, fid, name, flags, mode=0o644):
        r = self.rpc(Tlcreate, struct.pack("<I", fid) + _s(name) + struct.pack("<III", flags, mode, 0))
        r.qid()
        return r.take("<I")

    def read(self, fid, offset, count):
        r = self.rpc(Tread, struct.pack("<IQI", fid, offset, count))
        n = r.take("<I")
        return r.rest()[:n]

    def write(self, fid, offset, data):
        return self.rpc(Twrite, struct.pack("<IQI", fid, offset, len(data)) + data).take("<I")

    def readdir(self, fid):
        entries, offset = [], 0
        while True:
            r = self.rpc(Treaddir, struct.pack("<IQI", fid, offset, self.msize - 11))
            n = r.take("<I")
            end = r.pos + n
            if not n:
                return entries
            while r.pos < end:
                qid = r.qid()
                offset = r.take("<Q")
                r.take("<B")
                entries.append((r.str(), bool(qid[0] & 0x80)))

    # --- files ---

    def stat(self, path):
        fid = self.walk(path)
        try:
            return self.getattr(fid)
        finally:
            self.clunk(fid)

    def listdir(self, path):
        """(name, is_folder) for each entry of the folder at path"""
        fid = self.walk(path)
        try:
            self.lopen(fid, O_RDONLY)
            return self.readdir(fid)
        finally:
            self.clunk(fid)

    def read_file(self, path):
        fid = self.walk(path)
        try:
            iounit = self.lopen(fid, O_RDONLY) or self.msize - 24
            chunks, offset = [], 0
            while True:
                data = self.read(fid, offset, iounit)
                if not data:
                    return b"".join(chunks)
                chunks.append(data)
                offset += len(data)
        finally:
            self.clunk(fid)

    def write_file(self, path, data, progress=None):
        """Write data to path, replacing any file there"""
        folder, name = os.path.split(path.strip("/"))
        fid = self.walk(folder)
        try:
            iounit = self.lcreate(fid, name, O_WRONLY | O_CREAT | O_TRUNC) or self.msize - 24
            offset = 0
            while offset < len(data):
                offset += self.write(fid, offset, data[offset:offset + iounit])
                if progress:
                    progress(offset, len(data))
            self.rpc(Tfsync, struct.pack("<II", fid, 0))
        finally:
            self.clunk(fid)

    def remove(self, path, folder=False):
        parent, name = os.path.split(path.strip("/"))
        fid = self.walk(parent)
        try:
            self.rpc(Tunlinkat, struct.pack("<I", fid) + _s(name) + struct.pack("<I", AT_REMOVEDIR if folder else 0))
        finally:
            self.clunk(fid)

    def mkdir(self, path):
        parent, name = os.path.split(path.strip("/"))
        fid = self.walk(parent)
        try:
            self.rpc(Tmkdir, struct.pack("<I", fid) + _s(name) + struct.pack("<II", 0o755, 0))
        finally:
            self.clunk(fid)

    def rename(self, old, new):
        (op, on), (np_, nn) = os.path.split(old.strip("/")), os.path.split(new.strip("/"))
        a, b = self.walk(op), self.walk(np_)
        try:
            self.rpc(Trenameat, struct.pack("<I", a) + _s(on) + struct.pack("<I", b) + _s(nn))
        finally:
            self.clunk(a)
            self.clunk(b)

    def statfs(self):
        r = self.rpc(Tstatfs, struct.pack("<I", self.root))
        _type, bsize, blocks, bfree = r.take("<IIQQ")
        return {"total": blocks * bsize, "free": bfree * bsize}


class UsbDevice:
    """The file commands' device (as web.Device offers it) over the USB file server."""

    def __init__(self, port, console=False):
        self.client = Client(port, msize=8192 if console else 16384, console=console)
        if console:
            # The port is given back as the command ends, rather than after the X3's 30 s
            # of silence.
            import atexit
            atexit.register(self.client.close)

    def list(self, path):
        """The folder's entries ({name, dir, size}), or None when it is not a folder."""
        try:
            entries = self.client.listdir(path)
        except Error as e:
            if e.errno in (errno.ENOENT, errno.ENOTDIR):
                return None
            raise
        result = []
        for name, folder in entries:
            size = 0
            if not folder:
                try:
                    size = self.client.stat(path.rstrip("/") + "/" + name)["size"]
                except Error:
                    pass
            result.append({"name": name, "dir": folder, "size": size})
        return result

    def mkdir(self, folder):
        """Make folder and any folders above it."""
        made = ""
        for part in [p for p in folder.split("/") if p]:
            made += "/" + part
            try:
                self.client.mkdir(made)
            except Error as e:
                if e.errno != errno.EEXIST:
                    raise

    def put(self, path, f):
        try:
            self.client.write_file(path, f.read())
        except Error as e:
            return e.strerror or str(e)
        return None

    def get(self, path, out):
        try:
            out.write(self.client.read_file(path))
        except Error as e:
            return e.strerror or str(e)
        return None

    def delete(self, path):
        try:
            folder = self.client.stat(path)["dir"]
            self.client.remove(path, folder=folder)
        except Error as e:
            return "not empty" if e.errno == errno.ENOTEMPTY else (e.strerror or str(e))
        return None
