#pragma once
#include "common.h"
#include <vector>
#include <string>
#include <cstdint>
#include <cstddef>

// ─────────────────────────────────────────────
//  Bloom Filter
//  False-positive rate ≈ (1 - e^(-k*n/m))^k
//  With bits_per_key=10, k≈7: FPR ≈ 1%
// ─────────────────────────────────────────────
class BloomFilter {
public:
    // Build an empty filter sized for expected_keys entries
    explicit BloomFilter(size_t expected_keys, int bits_per_key = BLOOM_BITS_PER_KEY);

    // Deserialize from raw bytes (used when loading an SSTable from disk)
    BloomFilter(const std::vector<uint8_t>& bits_data, int num_probes);

    // Insert a key into the filter
    void add(const std::string& key);

    // Returns false  → key is DEFINITELY NOT present
    // Returns true   → key is POSSIBLY present (small FP chance)
    bool possibly_contains(const std::string& key) const;

    // Serialization helpers
    const std::vector<uint8_t>& raw_bits()  const { return bits_; }
    int                          num_probes() const { return num_probes_; }

private:
    std::vector<uint8_t> bits_;      // bit-packed array
    int                  num_probes_; // k (number of hash functions)
    size_t               num_bits_;   // m

    // Double-hashing: h_i(x) = h1(x) + i * h2(x)
    uint32_t hash1(const std::string& key) const;
    uint32_t hash2(const std::string& key) const;

    void   set_bit(size_t pos);
    bool   get_bit(size_t pos) const;
};
