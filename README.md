# TinyKV

[![Linux CI](https://github.com/ophbra22/tinykv/actions/workflows/ci.yml/badge.svg)](https://github.com/ophbra22/tinykv/actions/workflows/ci.yml)

A small persistent key-value server in C++20 for Linux that keeps its promise
after `kill -9`: once it replies `OK`, the write is already in a checksummed,
fsync'ed write-ahead log. It speaks a subset of the Redis protocol (RESP2), so
`redis-cli` works against it, but it does not use or depend on Redis.

## Demo

Write a value, kill the server with SIGKILL, restart it on the same log and
read the value back:

    $ ./build/tinykv 6380 demo.wal &
    Listening on 127.0.0.1:6380
    $ redis-cli -p 6380 SET score 94
    OK
    $ kill -9 %1
    $ ./build/tinykv 6380 demo.wal &
    Listening on 127.0.0.1:6380
    $ redis-cli -p 6380 GET score
    "94"

The integration tests do the same thing automatically.

## Build and test

Requirements: Linux (or WSL2), a C++20 compiler and Make. Python 3 runs the
integration tests, clang runs the fuzzer, and redis-tools provides `redis-cli`
for the demo and an optional test.

    make            # builds build/tinykv
    make test       # integration tests
    make sanitize   # the same tests under AddressSanitizer and UBSan
    make fuzz       # fuzzes the RESP parser with libFuzzer (30 s by default)

A CMake build is also provided:

    cmake -S . -B build-cmake
    cmake --build build-cmake
    ctest --test-dir build-cmake --output-on-failure

## What the server supports

- `PING`, `SET key value`, `GET key` and single-key `DEL`. Other commands get
  `-ERR unknown command`, and a wrong number of arguments gets an arity error;
  in both cases the connection stays open. This is not full Redis compatibility.
- Binary-safe keys and values of up to 1 MiB each. A request may be split
  across TCP reads, and several requests may be pipelined on one connection.
- IPv4 loopback only. There is no authentication, so do not expose it to a
  network.

## How writes are stored

    RESP2 over TCP -> command -> Store -> hash map (reads)
                                   |
                                   +-- append to WAL, fsync, then update map (writes)

Every write is appended to the log and fsynced before the reply is sent. On
startup the server takes an exclusive lock on the log and replays it into an
in-memory hash map.

Record layout: `TKV1` magic (4 bytes), payload size (uint32 LE), payload CRC32
(uint32 LE), then the operation byte, key size (uint32 LE), and the key and
value bytes. A delete record carries only the operation and the key. There is
no separate index.

### Design decisions

- **fsync before every acknowledgment.** Durability comes before throughput:
  each write costs one fsync. Group commit would raise throughput without
  weakening that promise; it is listed under next steps.
- **Truncate a torn tail, refuse a bad checksum.** A short final record is what
  a crash in the middle of an append leaves behind, so it is cut off. A complete
  record that fails its CRC32 or structure checks means something else went
  wrong, so startup stops instead of silently discarding data.
- **Exit after a storage error.** After a failed write or fsync the state on
  disk is uncertain (Linux may drop unwritten pages after an fsync error), so
  the process stops instead of serving more commands.
- **One writer per log.** An exclusive `flock` stops a second server from
  interleaving records in the same file.

A reply lost in transit is ambiguous: a write can be on disk even if the
client never saw its reply.

## Tests

- **Integration tests** (`tests/integration.py`) start the real binary on real
  loopback sockets and temporary files. They cover binary data, split and
  pipelined requests, command and protocol errors, the exclusive lock, recovery
  of acknowledged writes after SIGKILL, truncation of torn tails, refusal to
  start on a checksum failure, and a real `redis-cli` session when it is
  installed.
- **Fuzzing** (`tests/fuzz_parse.cpp`) runs the RESP parser on random input
  under libFuzzer, ASan and UBSan, and checks the properties the server loop
  relies on, such as "every strict prefix of a complete request is incomplete,
  never invalid".
- **CI** builds with CMake and runs the tests on every push, runs them again
  under ASan and UBSan, and fuzzes the parser for 60 seconds.

## Known limitations

- **One client at a time.** The five-second timeout applies to each read or
  write, not to the whole connection, so a client that sends a byte every few
  seconds can hold the server while others wait.
- The whole keyspace lives in memory, the log is never compacted, and startup
  replays the entire log.
- Crash testing covers process crashes, not power failures or disk faults. A
  tail of zero bytes, which some filesystems can leave after a power loss,
  stops startup with `bad WAL magic`.

## Next steps

- Replace the one-client loop with a non-blocking `epoll` event loop.
- Measure throughput and latency with `redis-benchmark`, comparing fsync per
  write with group commit at the same durability guarantee.
- Add snapshots and log compaction with crash-safe file replacement: write a
  temporary file, fsync it, rename it, then fsync the directory.

## License

MIT, see [LICENSE](LICENSE).
