"""Black-box tests: real TCP, real files, and fresh server processes."""
import contextlib
from pathlib import Path
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

BIN = str(Path(sys.argv.pop(1)).resolve())


def frame(*items):
    items = [s.encode() if isinstance(s, str) else s for s in items]
    return b"*%d\r\n" % len(items) + b"".join(b"$%d\r\n%s\r\n" % (len(s), s) for s in items)


@contextlib.contextmanager
def server(wal):
    with subprocess.Popen([BIN, "0", str(wal)], stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE) as proc:
        try:
            if not select.select([proc.stdout], [], [], 8)[0]:
                raise AssertionError("server did not become ready")
            line = proc.stdout.readline().strip()
            if not line.startswith(b"Listening on 127.0.0.1:"):
                raise AssertionError(proc.stderr.read().decode(errors="replace"))
            yield proc, int(line.rsplit(b":", 1)[-1])
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait(timeout=8)
            stderr = proc.stderr.read()
            if stderr or proc.returncode not in (0, -9):
                raise AssertionError(f"server exit {proc.returncode}: {stderr!r}")


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=4)


def exchange(port, *commands):
    with connect(port) as s, s.makefile("rb") as stream:
        s.sendall(b"".join(frame(*c) for c in commands))
        replies = []
        for _ in commands:
            line = stream.readline()
            if line.startswith(b"$") and line != b"$-1\r\n":
                line += stream.read(int(line[1:]) + 2)
            replies.append(line)
        return replies


class Integration(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.wal = Path(self.temp.name) / "data.wal"

    def test_commands_and_binary_data(self):
        value = b"\x00\r\n\xff"
        with server(self.wal) as (_, port):
            self.assertEqual(exchange(port, ("ping",), ("GET", "missing"),
                                      ("SET", b"k\0", value), ("GET", b"k\0"),
                                      ("SET", "", ""), ("GET", ""), ("DEL", b"k\0"),
                                      ("DEL", b"k\0")),
                             [b"+PONG\r\n", b"$-1\r\n", b"+OK\r\n",
                              b"$4\r\n" + value + b"\r\n", b"+OK\r\n",
                              b"$0\r\n\r\n", b":1\r\n", b":0\r\n"])

    def test_fragmented_and_pipelined(self):
        with server(self.wal) as (_, port), connect(port) as s, s.makefile("rb") as stream:
            message = frame("SET", "score", "94")
            s.sendall(message[:-1])
            self.assertFalse(select.select([s], [], [], 0.12)[0], "premature response")
            s.sendall(message[-1:] + frame("GET", "score"))
            self.assertEqual(stream.readline(), b"+OK\r\n")
            self.assertEqual(stream.readline() + stream.readline(), b"$2\r\n94\r\n")

    def test_protocol_error_does_not_poison_next_connection(self):
        with server(self.wal) as (_, port):
            with connect(port) as s, s.makefile("rb") as stream:
                s.sendall(b"*1\r\n$1048577\r\n")
                self.assertEqual(stream.readline(), b"-ERR invalid RESP frame\r\n")
                self.assertEqual(stream.read(), b"")
            self.assertEqual(exchange(port, ("PING",)), [b"+PONG\r\n"])

    def test_acknowledged_write_recovery_after_sigkill(self):
        with server(self.wal) as (_, port):
            self.assertEqual(exchange(port, ("SET", "score", "91"), ("SET", "score", "94"),
                                      ("SET", "gone", "x"), ("DEL", "gone")),
                             [b"+OK\r\n", b"+OK\r\n", b"+OK\r\n", b":1\r\n"])
        with server(self.wal) as (_, port):
            self.assertEqual(exchange(port, ("GET", "score"), ("GET", "gone")),
                             [b"$2\r\n94\r\n", b"$-1\r\n"])

    def assert_recovers_from_partial_write(self, keep_bytes):
        # Obtain a real record from this version's writer rather than encoding one by hand.
        sample = self.wal.with_name("sample.wal")
        with server(sample) as (_, port):
            self.assertEqual(exchange(port, ("SET", "unfinished", "value")), [b"+OK\r\n"])
        record = sample.read_bytes()
        self.assertEqual(record[:4], b"TKV2")
        self.assertGreater(len(record), keep_bytes)

        with server(self.wal) as (_, port):
            self.assertEqual(exchange(port, ("SET", "first", "saved")), [b"+OK\r\n"])
        before = self.wal.read_bytes()
        with self.wal.open("ab") as log:
            log.write(record[:keep_bytes])

        with server(self.wal) as (_, port):
            self.assertEqual(self.wal.read_bytes(), before)
            self.assertEqual(exchange(port, ("SET", "second", "saved")), [b"+OK\r\n"])
        with server(self.wal) as (_, port):
            self.assertEqual(exchange(port, ("GET", "first"), ("GET", "second"),
                                      ("GET", "unfinished")),
                             [b"$5\r\nsaved\r\n", b"$5\r\nsaved\r\n", b"$-1\r\n"])

    def test_torn_header_then_new_write(self):
        self.assert_recovers_from_partial_write(6)

    def test_torn_payload_then_new_write(self):
        self.assert_recovers_from_partial_write(18)  # Full 16-byte header and part of payload.

    def test_header_checksum_failure_is_not_silently_truncated(self):
        with server(self.wal) as (_, port):
            self.assertEqual(exchange(port, ("SET", "a", "first")), [b"+OK\r\n"])
        record = bytearray(self.wal.read_bytes())
        record[12] ^= 1  # Change only the checksum, not the encoded length.
        self.wal.write_bytes(record)
        failed = subprocess.run([BIN, "0", str(self.wal)], capture_output=True, timeout=8)
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn(b"WAL header checksum mismatch", failed.stderr)
        self.assertEqual(self.wal.read_bytes(), bytes(record))

    def test_legacy_wal_is_rejected_without_changes(self):
        payload = b"S" + struct.pack("<I", 1) + b"aa"
        complete = b"TKV1" + struct.pack("<II", len(payload), zlib.crc32(payload)) + payload
        for contents in (complete, complete[:12]):
            with self.subTest(size=len(contents)):
                self.wal.write_bytes(contents)
                failed = subprocess.run([BIN, "0", str(self.wal)], capture_output=True, timeout=8)
                self.assertNotEqual(failed.returncode, 0)
                self.assertIn(b"legacy TKV1 WAL is not supported", failed.stderr)
                self.assertEqual(self.wal.read_bytes(), contents)

    def test_checksum_failure_is_not_silently_truncated(self):
        with server(self.wal) as (_, port):
            self.assertEqual(exchange(port, ("SET", "a", "first")), [b"+OK\r\n"])
        contents = self.wal.read_bytes()
        damaged = contents[:-1] + bytes([contents[-1] ^ 1])
        self.wal.write_bytes(damaged)
        failed = subprocess.run([BIN, "0", str(self.wal)], capture_output=True, timeout=8)
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn(b"WAL checksum mismatch", failed.stderr)
        self.assertEqual(self.wal.read_bytes(), damaged)

    def test_exclusive_writer(self):
        with server(self.wal):
            other = subprocess.run([BIN, "0", str(self.wal)], capture_output=True, timeout=8)
            self.assertNotEqual(other.returncode, 0)
            self.assertIn(b"lock WAL", other.stderr)

    @unittest.skipUnless(shutil.which("redis-cli"), "redis-cli not installed")
    def test_real_redis_cli(self):
        with server(self.wal) as (_, port):
            cli = ["redis-cli", "-p", str(port), "--raw"]
            self.assertEqual(subprocess.check_output(cli + ["SET", "demo", "94"], timeout=4), b"OK\n")
            self.assertEqual(subprocess.check_output(cli + ["GET", "demo"], timeout=4), b"94\n")


if __name__ == "__main__":
    unittest.main(verbosity=2)
