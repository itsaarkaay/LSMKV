#include "bloom_filter.h"
#include "common.h"
#include <cmath>
#include <algorithm>

BloomFilter::BloomFilter(size_t expected_keys, int bits_per_key)
{
    // Clamp k to [1, 30]
    num_probes_ = std::max(1, std::min(30,
        static_cast<int>(std::round(bits_per_key * 0.693147))));

    num_bits_ = std::max(static_cast<size_t>(64),
                         expected_keys * static_cast<size_t>(bits_per_key));
    // Round up to nearest byte boundary
    num_bits_ = ((num_bits_ + 7) / 8) * 8;
    bits_.assign(num_bits_ / 8, 0);
}

BloomFilter::BloomFilter(const std::vector<uint8_t>& bits_data, int num_probes)
    : bits_(bits_data), num_probes_(num_probes), num_bits_(bits_data.size() * 8)
{}

// ─── FNV-1a 32-bit ───────────────────────────────
uint32_t BloomFilter::hash1(const std::string& key) const {
    uint32_t h = 2166136261u;
    for (unsigned char c : key)
        h = (h ^ c) * 16777619u;
    return h;
}

// ─── Murmur-inspired second hash ─────────────────
uint32_t BloomFilter::hash2(const std::string& key) const {
    uint32_t h = 0x9747b28cu;
    for (size_t i = 0; i < key.size(); i++)
        h ^= ((uint32_t)(unsigned char)key[i] << ((i & 3) * 8));
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return h | 1; // keep odd to stay coprime with m
}

void BloomFilter::set_bit(size_t pos) {
    size_t idx = pos / 8, bit = pos % 8;
    bits_[idx] |= (uint8_t(1) << bit);
}

bool BloomFilter::get_bit(size_t pos) const {
    size_t idx = pos / 8, bit = pos % 8;
    return (bits_[idx] >> bit) & 1;
}

void BloomFilter::add(const std::string& key) {
    uint32_t h1 = hash1(key);
    uint32_t h2 = hash2(key);
    for (int i = 0; i < num_probes_; i++) {
        size_t pos = (h1 + static_cast<uint32_t>(i) * h2) % num_bits_;
        set_bit(pos);
    }
}

bool BloomFilter::possibly_contains(const std::string& key) const {
    uint32_t h1 = hash1(key);
    uint32_t h2 = hash2(key);
    for (int i = 0; i < num_probes_; i++) {
        size_t pos = (h1 + static_cast<uint32_t>(i) * h2) % num_bits_;
        if (!get_bit(pos)) return false;
    }
    return true;
}
