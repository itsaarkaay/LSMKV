#pragma once
#include "common.h"
#include "memtable.h"
#include "wal.h"
#include "sstable.h"
#include "thread_pool.h"

#include <string>
#include <optional>
#include <vector>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <condition_variable>
#include <atomic>
#include <thread>

// ─────────────────────────────────────────────────────────────────────────────
//  LSMEngine — the heart of the database
//
//  Architecture:
//
//   WRITE PATH:
//     Client → WAL (disk, durable) → MemTable (RAM) → [if full] flush → SSTable
//
//   READ PATH:
//     MemTable → MemTable being flushed → SSTables[newest..oldest]
//     SSTables use Bloom filter to skip irrelevant files entirely.
//
//   COMPACTION:
//     Background thread merges L0 SSTables when count exceeds threshold.
//     Merging removes stale values and tombstones.
//
//  OS concepts:
//   • std::shared_mutex  — concurrent reads; exclusive writes
//   • Background threads — flush and compaction run without blocking clients
//   • Condition variables — flush thread sleeps until signalled
//   • WAL + fsync        — crash durability (ACID-D)
// ─────────────────────────────────────────────────────────────────────────────

class LSMEngine {
public:
    struct Config {
        std::string data_dir           = "./data";
        size_t      flush_threshold    = MEMTABLE_FLUSH_THRESHOLD;
        int         compaction_trigger = L0_COMPACTION_TRIGGER;
        int         compaction_interval_ms = 5000;
        Config() = default;
    };

    // Constructor: pass a Config or rely on defaults
    LSMEngine();
    explicit LSMEngine(Config cfg);
    ~LSMEngine();

    // ── Public API ─────────────────────────────────────────────────────────

    // Write key → value. Thread-safe.
    void put(const std::string& key, const std::string& value);

    // Read key. Returns value or nullopt if not found (or deleted).
    std::optional<std::string> get(const std::string& key);

    // Logical delete (writes tombstone). Thread-safe.
    void del(const std::string& key);

    // Force an immediate flush (useful for testing / clean shutdown)
    void flush_now();

    // Statistics
    size_t memtable_size()  const;
    size_t sstable_count()  const;

private:
    Config  cfg_;

    // Active mutable structures
    mutable std::mutex        mem_mu_;  // protects mem_, imm_ and wal_
    std::shared_ptr<MemTable> mem_;     // active MemTable
    std::shared_ptr<MemTable> imm_;     // being flushed; still readable
    std::unique_ptr<WAL>      wal_;     // holds exactly the writes in mem_
    uint64_t                  wal_counter_{0};

    // Immutable on-disk tables, ordered newest → oldest
    mutable std::shared_mutex  sstables_mu_;
    std::vector<std::shared_ptr<SSTableReader>> sstables_;

    // Flush and compaction never overlap, so a higher SSTable number
    // always means newer data. Lock order: disk_mu_, then mem_mu_ or sstables_mu_.
    std::mutex                disk_mu_;
    std::condition_variable   flush_cv_;
    std::condition_variable   stop_cv_;
    std::atomic<bool>         flush_needed_{false};
    std::atomic<bool>         stop_{false};
    std::thread               flush_thread_;
    std::thread               compact_thread_;

    uint64_t                  sst_counter_{0}; // for unique SSTable filenames

    // ── Internal helpers ──────────────────────────────────────────────────

    void     recover();                    // replay WAL on startup
    void     flush_loop();                 // background flush thread
    void     compact_loop();               // background compaction thread
    void     maybe_request_flush();        // caller holds mem_mu_
    std::shared_ptr<SSTableReader> write_sstable(
                 const std::map<std::string,std::string>& entries);
    void     do_compaction();
    std::string next_sst_path();
    std::string next_wal_path();
    void     load_existing_sstables();     // on startup, re-open existing SSTables
};
