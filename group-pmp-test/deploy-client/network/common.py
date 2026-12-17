"""Bounded HTTP/1.1 framing and private IPC for the signing experiment."""
import asyncio
import json
import socket
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "vendor"))
import h11

REVISION = "sign-http-v1-20261211"
HEADER = struct.Struct("!IIQ")
HELLO, START, REQUEST, RESPONSE, ACK, FINISH, VERIFIED, ABORT = range(1, 9)
WATERMARK = 9
MAX_BODY = 65536


def raw_ns():
    return time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW)


def json_bytes(value):
    return json.dumps(value, separators=(",", ":"), allow_nan=False).encode("ascii")


def json_load(data):
    def unique(pairs):
        out = {}
        for key, value in pairs:
            if key in out:
                raise ValueError("duplicate JSON key")
            out[key] = value
        return out
    return json.loads(data, object_pairs_hook=unique)


def integer(value, low, high):
    if type(value) is not int or not low <= value <= high:
        raise ValueError("integer outside protocol limits")
    return value


async def message(conn, reader, *, status_poll=False):
    head, body = None, bytearray()
    while True:
        event = conn.next_event()
        if event is h11.NEED_DATA:
            data = await asyncio.wait_for(reader.read(16384), 600)
            # A per-round gateway can exit mid-poll. h11 treats this EOF as a
            # protocol error; only the read-only status query may be retried.
            if status_poll and not data:
                raise EOFError("gateway closed during status poll")
            conn.receive_data(data)
        elif isinstance(event, (h11.Request, h11.Response)):
            head = event
        elif isinstance(event, h11.Data):
            body.extend(event.data)
            if len(body) > MAX_BODY:
                raise ValueError("HTTP body exceeds bound")
        elif isinstance(event, h11.EndOfMessage):
            if head is None:
                raise ValueError("missing HTTP headers")
            return head, bytes(body)
        elif isinstance(event, h11.ConnectionClosed):
            raise EOFError("HTTP peer closed")
        else:
            raise ValueError("unsupported HTTP state")


async def send_json(conn, writer, status, value):
    body = json_bytes(value)
    await send_body(conn, writer, status, body)


async def send_body(conn, writer, status, body, extra_headers=()):
    writer.write(conn.send(h11.Response(status_code=status, headers=[
        ("Content-Type", "application/json"), ("Content-Length", str(len(body))),
        ("Cache-Control", "no-store")] + list(extra_headers))) + conn.send(h11.Data(data=body)) + conn.send(h11.EndOfMessage()))
    await writer.drain()


class HttpClient:
    def __init__(self, host, port, token):
        self.host, self.port, self.token = host, port, token
        self.reader = self.writer = self.conn = None

    async def connect(self):
        self.reader, self.writer = await asyncio.wait_for(asyncio.open_connection(self.host, self.port), 5)
        self.writer.get_extra_info("socket").setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.conn = h11.Connection(h11.CLIENT, max_incomplete_event_size=8192)

    async def call(self, method, path, value=None):
        if self.writer is None:
            await self.connect()
        body = b"" if value is None else json_bytes(value)
        headers = [("Host", self.host), ("Authorization", "Bearer " + self.token),
                   ("Content-Length", str(len(body))), ("Content-Type", "application/json")]
        self.writer.write(self.conn.send(h11.Request(method=method, target=path, headers=headers)) +
                          self.conn.send(h11.Data(data=body)) + self.conn.send(h11.EndOfMessage()))
        await self.writer.drain()
        head, data = await message(self.conn, self.reader,
                                   status_poll=method == "GET" and path == "/status")
        received = raw_ns()
        self.last_headers = dict(head.headers)
        self.conn.start_next_cycle()
        result = json_load(data)
        if head.status_code != 200:
            raise RuntimeError("HTTP %s: %s" % (head.status_code, result))
        return result, received

    async def close(self):
        if self.writer:
            self.writer.close()
            try:
                await self.writer.wait_closed()
            except (ConnectionError, OSError):
                pass
            self.writer = None


async def read_frame(reader):
    kind, size, ident = HEADER.unpack(await reader.readexactly(HEADER.size))
    if size > 4096:
        raise ValueError("IPC frame too large")
    return kind, ident, await reader.readexactly(size)


async def write_frame(writer, kind, ident=0, body=b""):
    if len(body) > 4096:
        raise ValueError("IPC frame too large")
    writer.write(HEADER.pack(kind, len(body), ident) + body)
    await writer.drain()
