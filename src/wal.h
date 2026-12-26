#pragma once
#include "common.h"
#include <string>
#include <vector>
#include <fstream>
#include <mutex>

// ─────────────────────────────────────────────────────────────────────────────
//  Write-Ahead Log (WAL)
//
//  File layout:
//   [MAGIC:4][VERSION:1]
//   Per record:
//     [TYPE:1][KEY_LEN:4][KEY:KEY_LEN][VAL_LEN:4][VAL:VAL_LEN][CRC32:4]
//   DELETE records have VAL_LEN = 0 and no value bytes.
//
//  OS concepts demonstrated:
//   • Append-only sequential writes → maximum disk throughput
//   • fsync() after each record   → crash durability (ACID-D)
//   • CRC-32 per record           → corruption detection on recovery
// ─────────────────────────────────────────────────────────────────────────────

struct WALEntry {
    RecordType  type;
    std::string key;
    std::string value; // empty for DELETE
};

class WAL {
public:
    explicit WAL(const std::string& path);
    ~WAL();

    // Append a PUT record; throws on I/O error
    void append_put(const std::string& key, const std::string& value);

    // Append a DELETE (tombstone) record
    void append_delete(const std::string& key);

    // Read all valid records from the log (used on startup for recovery)
    static std::vector<WALEntry> recover(const std::string& path);

    const std::string& path() const { return path_; }

private:
    std::string   path_;
    std::ofstream out_;
    int           sync_fd_ = -1; // kept open so each append can fsync cheaply
    std::mutex    mu_;       // ensures serial writes from concurrent threads

    void write_record(RecordType type,
                      const std::string& key,
                      const std::string& value);

    // Flush the stream and force it to disk; throws if either fails
    void sync();

    // Low-level helpers for little-endian I/O
    static void     write_u8 (std::ostream& os, uint8_t  v);
    static void     write_u32(std::ostream& os, uint32_t v);
    static uint8_t  read_u8  (std::istream& is);
    static uint32_t read_u32 (std::istream& is);
};
