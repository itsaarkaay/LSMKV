#pragma once
#include "common.h"
#include <map>
#include <string>
#include <optional>
#include <shared_mutex>
#include <atomic>

// ─────────────────────────────────────────────────────────────────────────────
//  MemTable — the in-memory write buffer of the LSM tree
//
//  Backed by std::map (Red-Black Tree under the hood) for O(log N) ops and
//  naturally sorted iteration (critical for SSTable flush).
//
//  OS concepts:
//   • std::shared_mutex  → readers run concurrently; writer has exclusivity
//   • Sharded design     → in production this would be partitioned across
//                          multiple shards to reduce lock contention
//   • size_ tracks approximate byte footprint to trigger flush
// ─────────────────────────────────────────────────────────────────────────────
class MemTable {
public:
    MemTable() : size_(0) {}

    // Insert or overwrite. Value == TOMBSTONE marks a delete.
    void put(const std::string& key, const std::string& value);

    // Returns the value, TOMBSTONE (deleted), or nullopt (not found).
    std::optional<std::string> get(const std::string& key) const;

    // Logical delete: write a tombstone
    void del(const std::string& key);

    // Approximate memory footprint in bytes
    size_t size_bytes() const { return size_.load(std::memory_order_relaxed); }

    // Number of entries (including tombstones)
    size_t count() const;

    // Returns a sorted snapshot of all entries for flushing.
    // Callers must hold no other lock.
    std::map<std::string, std::string> snapshot() const;

    bool empty() const;

private:
    mutable std::shared_mutex mu_;
    std::map<std::string, std::string> table_;
    std::atomic<size_t> size_;   // approximate byte count
};
