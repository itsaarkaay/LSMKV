#pragma once
#include "common.h"
#include "bloom_filter.h"
#include <string>
#include <vector>
#include <map>
#include <optional>
#include <fstream>
#include <memory>

// ─────────────────────────────────────────────────────────────────────────────
//  SSTable (Sorted String Table) — immutable on-disk sorted file
//
//  File layout (byte-exact):
//  ┌──────────────────────────────────────────────┐
//  │  DATA SECTION                                │
//  │  [TYPE:1][KLEN:4][KEY:KLEN][VLEN:4][VAL:VLEN]│  × N entries
//  │  (tombstones: TYPE=2, VLEN=0)                │
//  ├──────────────────────────────────────────────┤
//  │  SPARSE INDEX (every INDEX_STRIDE-th entry)  │
//  │  [KLEN:4][KEY:KLEN][OFFSET:8]  × M entries  │
//  │  [INDEX_COUNT:4]                             │
//  ├──────────────────────────────────────────────┤
//  │  BLOOM FILTER                                │
//  │  [NUM_PROBES:4][BITS_LEN:4][BITS:BITS_LEN]  │
//  ├──────────────────────────────────────────────┤
//  │  FOOTER (24 bytes, fixed)                   │
//  │  [DATA_END:8][INDEX_OFF:8][BLOOM_OFF:8]      │
//  └──────────────────────────────────────────────┘
// ─────────────────────────────────────────────────────────────────────────────

struct IndexEntry {
    std::string key;
    uint64_t    offset;
};

// ─── Writer ──────────────────────────────────────────────────────────────────

class SSTableWriter {
public:
    explicit SSTableWriter(const std::string& path);

    // Entries MUST be written in sorted key order
    void add(RecordType type, const std::string& key, const std::string& value);

    // Flush index + bloom filter + footer and close
    void finish();

    ~SSTableWriter();

private:
    std::string             path_;
    std::ofstream           out_;
    std::vector<IndexEntry> index_;
    BloomFilter             bloom_;
    uint64_t                entry_count_ = 0;

    static void write_u8 (std::ostream& os, uint8_t  v);
    static void write_u32(std::ostream& os, uint32_t v);
    static void write_u64(std::ostream& os, uint64_t v);
};

// ─── Reader ──────────────────────────────────────────────────────────────────

class SSTableReader {
public:
    explicit SSTableReader(const std::string& path);

    // Returns the value (possibly TOMBSTONE) or nullopt if key absent
    std::optional<std::string> get(const std::string& key) const;

    // Iterate all entries in order (used by compaction)
    struct Record {
        RecordType  type;
        std::string key;
        std::string value;
    };
    std::vector<Record> scan_all() const;

    const std::string& path() const { return path_; }

    // File size in bytes (useful for compaction heuristics)
    uint64_t file_size() const { return file_size_; }

    // Public: needed by SSTableWriter::finish() for bloom filter construction
    static bool read_record(std::ifstream& in, uint64_t data_end,
                            RecordType& type, std::string& key, std::string& val);

private:
    std::string             path_;
    uint64_t                file_size_;
    uint64_t                data_end_;
    uint64_t                index_offset_;
    uint64_t                bloom_offset_;
    std::vector<IndexEntry> index_;
    std::unique_ptr<BloomFilter> bloom_;

    void load_footer();
    void load_index();
    void load_bloom();

    // Find the data offset to start a linear scan for `key`
    uint64_t lower_bound_offset(const std::string& key) const;

    static uint8_t  read_u8 (std::istream& is);
    static uint32_t read_u32(std::istream& is);
    static uint64_t read_u64(std::istream& is);
    static void     write_u8 (std::ostream& os, uint8_t  v);
    static void     write_u32(std::ostream& os, uint32_t v);
    static void     write_u64(std::ostream& os, uint64_t v);
};
