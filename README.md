# LSM-KV

A key-value store in C++17 built on a log-structured merge tree, with crash
recovery and a TCP server.

## How it works

- **Writes** go to a write-ahead log (CRC-32 per record, `fsync` before the
  reply), then to an in-memory MemTable.
- **Flush:** a full MemTable is written to an immutable, sorted SSTable by a
  background thread. New writes go to a fresh MemTable and a fresh log.
- **Reads** check the MemTable, then SSTables from newest to oldest. A Bloom
  filter skips tables that cannot contain the key.
- **Compaction** merges all SSTables in the background and drops overwritten
  and deleted keys.
- **Server:** one edge-triggered `epoll` loop with non-blocking sockets.

## Build and run

Linux or WSL, with `g++`, `make` and `python3`.

    make
    make test     # self-test, then the crash test
    make run      # listens on port 7379

    $ nc 127.0.0.1 7379
    PUT city Varanasi
    OK
    GET city
    VALUE Varanasi

Commands: `PUT key value`, `GET key`, `DELETE key`, `STATS`, `PING`.

## Crash test

`tests/crash_test.py` kills the server with SIGKILL during writes, restarts it
and checks that every acknowledged write is still there, 12 times per run.
It covers process crashes, not power loss.

## Limits

- Single node, no replication.
- Commands run on the `epoll` thread; the thread pool is not used yet.
- No transactions or range queries. Empty values are not supported.

## Authors

Saptarshi Banerjee and Ritesh Kuila, for CSO-221 Operating Systems at
IIT (BHU) Varanasi. The course report in `report/` describes the original
March 2026 version.
