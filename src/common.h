#pragma once
#include <string>
#include <optional>
#include <cstdint>
#include <stdexcept>
#include <array>

// ─────────────────────────────────────────────
//  Shared types & constants
// ─────────────────────────────────────────────

// WAL / SSTable record type
enum class RecordType : uint8_t {
    PUT    = 0x01,
    DELETE = 0x02,   // tombstone
};

// A deleted key is stored as an empty value, in the MemTable and in SSTables.
// The protocol rejects empty values, so clients cannot collide with this.
static const std::string TOMBSTONE;

// SSTable level constants
static constexpr size_t MEMTABLE_FLUSH_THRESHOLD = 2 * 1024 * 1024; // 2 MB
static constexpr int    L0_COMPACTION_TRIGGER    = 4;
static constexpr int    INDEX_STRIDE             = 16;   // one index entry per 16 data entries
static constexpr int    BLOOM_BITS_PER_KEY       = 10;

// WAL magic header
static const uint32_t WAL_MAGIC   = 0x57414C58; // "WALX"
static const uint8_t  WAL_VERSION = 0x01;

// SSTable footer size in bytes (data_end:8 + index_off:8 + bloom_off:8 = 24)
static constexpr size_t SSTABLE_FOOTER_SIZE = 24;

// ─────────────────────────────────────────────
//  Lightweight CRC-32 (table-based, no external dep)
// ─────────────────────────────────────────────
namespace crc32 {

inline uint32_t compute(const void* buf, size_t len) {
    static const auto make_table = []() {
        std::array<uint32_t,256> table{};
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int j = 0; j < 8; j++)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        return table;
    };
    static auto table = make_table();

    uint32_t crc = 0xFFFFFFFFu;
    auto* p = static_cast<const uint8_t*>(buf);
    for (size_t i = 0; i < len; i++)
        crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

inline uint32_t compute(const std::string& s) {
    return compute(s.data(), s.size());
}

} // namespace crc32
