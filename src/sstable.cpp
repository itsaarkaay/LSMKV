#include "sstable.h"
#include "fs_util.h"
#include <stdexcept>
#include <filesystem>
#include <cstring>
#include <algorithm>

// ═══════════════════════════════════════════════════════════════════════════════
//  Shared I/O helpers
// ═══════════════════════════════════════════════════════════════════════════════

static void _write_u8 (std::ostream& os, uint8_t  v) { os.write((char*)&v, 1); }
static void _write_u32(std::ostream& os, uint32_t v) {
    uint8_t b[4]={uint8_t(v),uint8_t(v>>8),uint8_t(v>>16),uint8_t(v>>24)};
    os.write((char*)b,4);
}
static void _write_u64(std::ostream& os, uint64_t v) {
    uint8_t b[8];
    for(int i=0;i<8;i++) b[i]=uint8_t(v>>(8*i));
    os.write((char*)b,8);
}
static uint8_t  _read_u8 (std::istream& is){ uint8_t v; is.read((char*)&v,1); return v; }
static uint32_t _read_u32(std::istream& is){
    uint8_t b[4]; is.read((char*)b,4);
    return b[0]|(b[1]<<8)|(b[2]<<16)|(b[3]<<24);
}
static uint64_t _read_u64(std::istream& is){
    uint8_t b[8]; is.read((char*)b,8);
    uint64_t v=0; for(int i=0;i<8;i++) v|=uint64_t(b[i])<<(8*i); return v;
}

// ═══════════════════════════════════════════════════════════════════════════════
//  SSTableWriter
// ═══════════════════════════════════════════════════════════════════════════════

SSTableWriter::SSTableWriter(const std::string& path)
    : path_(path), bloom_(0)  // bloom resized lazily in finish()
{
    out_.open(path, std::ios::binary | std::ios::trunc);
    if (!out_) throw std::runtime_error("SSTableWriter: cannot open " + path);
}

SSTableWriter::~SSTableWriter() { if (out_.is_open()) out_.close(); }

void SSTableWriter::write_u8 (std::ostream& os, uint8_t  v){ _write_u8 (os,v); }
void SSTableWriter::write_u32(std::ostream& os, uint32_t v){ _write_u32(os,v); }
void SSTableWriter::write_u64(std::ostream& os, uint64_t v){ _write_u64(os,v); }

void SSTableWriter::add(RecordType type,
                        const std::string& key,
                        const std::string& value)
{
    // Every INDEX_STRIDE-th entry goes into the sparse index
    if (entry_count_ % INDEX_STRIDE == 0) {
        IndexEntry ie;
        ie.key    = key;
        ie.offset = static_cast<uint64_t>(out_.tellp());
        index_.push_back(std::move(ie));
    }

    write_u8 (out_, static_cast<uint8_t>(type));
    write_u32(out_, static_cast<uint32_t>(key.size()));
    out_.write(key.data(), static_cast<std::streamsize>(key.size()));
    write_u32(out_, static_cast<uint32_t>(value.size()));
    out_.write(value.data(), static_cast<std::streamsize>(value.size()));

    entry_count_++;
}

void SSTableWriter::finish() {
    uint64_t data_end = static_cast<uint64_t>(out_.tellp());

    // ── Sparse index ─────────────────────────────────────────────────────────
    uint64_t index_offset = data_end;
    for (auto& ie : index_) {
        write_u32(out_, static_cast<uint32_t>(ie.key.size()));
        out_.write(ie.key.data(), static_cast<std::streamsize>(ie.key.size()));
        write_u64(out_, ie.offset);
    }
    write_u32(out_, static_cast<uint32_t>(index_.size()));

    // ── Bloom filter (rebuild over all keys in index for compactness) ─────────
    // We use entry_count_ as the expected_keys for proper sizing
    uint64_t bloom_offset = static_cast<uint64_t>(out_.tellp());
    BloomFilter bf(std::max<size_t>(1, entry_count_), BLOOM_BITS_PER_KEY);
    // Flush write buffer to OS before re-reading the data section
    out_.flush();
    {
        std::ifstream in(path_, std::ios::binary);
        RecordType t; std::string k, v;
        while (SSTableReader::read_record(in, data_end, t, k, v))
            bf.add(k);
    }
    write_u32(out_, static_cast<uint32_t>(bf.num_probes()));
    const auto& bits = bf.raw_bits();
    write_u32(out_, static_cast<uint32_t>(bits.size()));
    out_.write(reinterpret_cast<const char*>(bits.data()),
               static_cast<std::streamsize>(bits.size()));

    // ── Footer (24 bytes) ─────────────────────────────────────────────────────
    write_u64(out_, data_end);
    write_u64(out_, index_offset);
    write_u64(out_, bloom_offset);

    out_.close();
    if (!out_) throw std::runtime_error("SSTableWriter: write failed: " + path_);
    fsync_path(path_);
}

// ═══════════════════════════════════════════════════════════════════════════════
//  SSTableReader
// ═══════════════════════════════════════════════════════════════════════════════

SSTableReader::SSTableReader(const std::string& path)
    : path_(path), file_size_(std::filesystem::file_size(path))
{
    if (file_size_ < SSTABLE_FOOTER_SIZE)
        throw std::runtime_error("SSTableReader: file too small: " + path);
    load_footer();
    load_index();
    load_bloom();
}

uint8_t  SSTableReader::read_u8 (std::istream& is){ return _read_u8 (is); }
uint32_t SSTableReader::read_u32(std::istream& is){ return _read_u32(is); }
uint64_t SSTableReader::read_u64(std::istream& is){ return _read_u64(is); }
void SSTableReader::write_u8 (std::ostream& os, uint8_t  v){ _write_u8 (os,v); }
void SSTableReader::write_u32(std::ostream& os, uint32_t v){ _write_u32(os,v); }
void SSTableReader::write_u64(std::ostream& os, uint64_t v){ _write_u64(os,v); }

void SSTableReader::load_footer() {
    std::ifstream in(path_, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(file_size_ - SSTABLE_FOOTER_SIZE));
    data_end_      = read_u64(in);
    index_offset_  = read_u64(in);
    bloom_offset_  = read_u64(in);
}

void SSTableReader::load_index() {
    std::ifstream in(path_, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(index_offset_));
    // Read all but the last 4 bytes of the index (those are index_count)
    // We'll just read until we hit bloom_offset_
    // last 4 bytes of index section = count
    // each entry = 4 + klen + 8 bytes; parse until count
    // Strategy: read count first, then re-read entries
    // Actually: count is at (bloom_offset_ - 4)
    in.seekg(static_cast<std::streamoff>(bloom_offset_ - 4));
    uint32_t count = read_u32(in);

    in.seekg(static_cast<std::streamoff>(index_offset_));
    index_.clear();
    for (uint32_t i = 0; i < count; i++) {
        uint32_t klen = read_u32(in);
        std::string key(klen, '\0');
        in.read(key.data(), klen);
        uint64_t offset = read_u64(in);
        index_.push_back({std::move(key), offset});
    }
}

void SSTableReader::load_bloom() {
    std::ifstream in(path_, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(bloom_offset_));
    uint32_t num_probes = read_u32(in);
    uint32_t bits_len   = read_u32(in);
    std::vector<uint8_t> bits(bits_len);
    in.read(reinterpret_cast<char*>(bits.data()), bits_len);
    bloom_ = std::make_unique<BloomFilter>(bits, static_cast<int>(num_probes));
}

uint64_t SSTableReader::lower_bound_offset(const std::string& key) const {
    if (index_.empty()) return 0;
    // Binary search: find the last index entry whose key <= search key
    int lo = 0, hi = static_cast<int>(index_.size()) - 1, best = 0;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (index_[mid].key <= key) { best = mid; lo = mid + 1; }
        else hi = mid - 1;
    }
    return index_[best].offset;
}

bool SSTableReader::read_record(std::ifstream& in, uint64_t data_end,
                                RecordType& type, std::string& key, std::string& val)
{
    if (static_cast<uint64_t>(in.tellg()) >= data_end || in.peek() == EOF)
        return false;
    uint8_t tb; in.read((char*)&tb, 1); if (!in) return false;
    type = static_cast<RecordType>(tb);
    uint32_t klen = _read_u32(in); if (!in) return false;
    key.assign(klen, '\0'); in.read(key.data(), klen); if (!in) return false;
    uint32_t vlen = _read_u32(in); if (!in) return false;
    val.assign(vlen, '\0'); in.read(val.data(), vlen); if (!in) return false;
    return true;
}

std::optional<std::string> SSTableReader::get(const std::string& key) const {
    // Step 1: Bloom filter check — avoids all disk I/O for absent keys
    if (bloom_ && !bloom_->possibly_contains(key)) return std::nullopt;

    // Step 2: Binary search the sparse index to find start offset
    uint64_t start_off = lower_bound_offset(key);

    // Step 3: Linear scan from start_off
    std::ifstream in(path_, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(start_off));

    RecordType type; std::string k, v;
    while (read_record(in, data_end_, type, k, v)) {
        if (k == key) return v; // may be TOMBSTONE
        if (k > key)  return std::nullopt; // passed it (sorted order)
    }
    return std::nullopt;
}

std::vector<SSTableReader::Record> SSTableReader::scan_all() const {
    std::ifstream in(path_, std::ios::binary);
    std::vector<Record> records;
    RecordType type; std::string k, v;
    while (read_record(in, data_end_, type, k, v))
        records.push_back({type, std::move(k), std::move(v)});
    return records;
}
