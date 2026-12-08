# TinyKV

A small persistent key-value server written in C++20 for Linux. It implements
a subset of RESP2 and runs independently of Redis. The intended demo is simple:
acknowledge a write, kill the process, restart it, and read the value again.

## Build and try it

Requirements: Linux (or WSL2), a C++20 compiler, and Make. Python 3 runs the
integration tests. Install redis-tools to use redis-cli for the demo and its
optional integration test.

    make
    make test
    ./build/tinykv 6380 tinykv-v2.wal

In another terminal:

    redis-cli -p 6380 PING
    redis-cli -p 6380 SET score 94
    redis-cli -p 6380 GET score
    redis-cli -p 6380 DEL score

To try recovery, set the key again, stop the server, then run the same server
command with the same WAL path. The test suite uses SIGKILL, not a clean exit.
A CMake build is also provided:

    cmake -S . -B build-cmake
    cmake --build build-cmake
    ctest --test-dir build-cmake --output-on-failure

## What the server supports

- PING, SET key value, GET key, and single-key DEL. No full Redis compatibility.
- Binary-safe keys and values, each up to 1 MiB. Commands may be split over TCP
  reads or pipelined in one connection.
- IPv4 loopback only; one client is served at a time, with a five-second
  per-read/write inactivity timeout. Do not expose this service remotely.

## Storage and failure semantics

    RESP2 over TCP -> command -> Store -> hash map (reads)
                                   |
                                   +-- append WAL, fsync, then update map (writes)

Every mutating write is appended to the log and fsynced before the success
reply. On startup, the server locks the log exclusively and replays records.
An incomplete final header or payload is truncated before new writes are
accepted. A complete record with a bad checksum or invalid structure fails
startup rather than being silently discarded. After a storage error, the
process exits instead of accepting more commands with uncertain state.

Record layout: TKV2 magic (4 bytes), payload size (uint32 LE), payload CRC32
(uint32 LE), header CRC32 (uint32 LE), then the payload: operation byte, key size
(uint32 LE), key and value bytes. The header checksum covers the first 12 bytes
and is checked before using the payload size. A delete record carries only the
operation and key. There is no separate index.

TKV2 does not migrate TKV1 logs. Keep the old file and start with a new path such
as `tinykv-v2.wal`. If TinyKV recognizes a TKV1 header, it rejects the file
without modifying it. Use the earlier version to read an old log if needed.

A reply lost in transit is ambiguous: a write can be on disk even if the
client never saw its reply. The tests simulate process crashes and partial
log tails, not power failures, bad disks, or arbitrary filesystem corruption.

## Tests and scope

    make sanitize

Tests cover binary data, reassembly and pipelining, malformed frame rejection,
exclusive log ownership, recovery of acknowledged writes after SIGKILL, partial
header and payload recovery, checksum failures in both parts, and preservation
of legacy WAL files. They use
temporary files and actual loopback connections. A redis-cli test runs when
the client is installed. Linux CI builds and runs the tests.

The current version keeps the whole keyspace in memory and never compacts the
log. There is no epoll event loop, LSM tree, authentication, or Redis benchmark.
Introduce sorted files and compaction only after defining crash-safe file
publication; benchmark only with explicitly comparable durability settings.
