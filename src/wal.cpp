#include "wal.h"
#include "fs_util.h"
#include <cstring>
#include <stdexcept>
#include <unistd.h>   // fsync, fileno
#include <fcntl.h>
#include <filesystem>

// ─── Little-endian helpers ────────────────────────────────────────────────────

void WAL::write_u8(std::ostream& os, uint8_t v) {
    os.write(reinterpret_cast<const char*>(&v), 1);
}

void WAL::write_u32(std::ostream& os, uint32_t v) {
    // explicit little-endian byte order
    uint8_t buf[4] = {
        static_cast<uint8_t>(v & 0xFF),
        static_cast<uint8_t>((v >> 8) & 0xFF),
        static_cast<uint8_t>((v >> 16) & 0xFF),
        static_cast<uint8_t>((v >> 24) & 0xFF)
    };
    os.write(reinterpret_cast<const char*>(buf), 4);
}

uint8_t WAL::read_u8(std::istream& is) {
    uint8_t v; is.read(reinterpret_cast<char*>(&v), 1); return v;
}

uint32_t WAL::read_u32(std::istream& is) {
    uint8_t buf[4]; is.read(reinterpret_cast<char*>(buf), 4);
    return buf[0] | (buf[1] << 8) | (buf[2] << 16) | (buf[3] << 24);
}

// ─── Constructor: open or create the WAL file ────────────────────────────────

WAL::WAL(const std::string& path) : path_(path) {
    // First write: emit header if file is new
    bool is_new = !std::filesystem::exists(path);

    out_.open(path, std::ios::binary | std::ios::app);
    if (!out_) throw std::runtime_error("WAL: cannot open " + path);

    if (is_new) {
        write_u32(out_, WAL_MAGIC);
        write_u8 (out_, WAL_VERSION);
        out_.flush();
    }
    sync_fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (sync_fd_ < 0) throw std::runtime_error("WAL: cannot open " + path);
    if (is_new) {
        sync();
        // The new directory entry must be durable as well
        fsync_path(std::filesystem::path(path).parent_path().string());
    }
}

WAL::~WAL() { if (sync_fd_ >= 0) ::close(sync_fd_); }

void WAL::sync() {
    out_.flush();
    if (!out_ || ::fsync(sync_fd_) != 0)
        throw std::runtime_error("WAL: write failed for " + path_);
}

// ─── Core write path ─────────────────────────────────────────────────────────

void WAL::write_record(RecordType type,
                       const std::string& key,
                       const std::string& value)
{
    // Build the payload (everything before the CRC)
    std::string payload;
    payload.push_back(static_cast<char>(type));
    uint32_t klen = static_cast<uint32_t>(key.size());
    uint32_t vlen = static_cast<uint32_t>(value.size());
    payload.append(reinterpret_cast<const char*>(&klen), 4);
    payload.append(key);
    payload.append(reinterpret_cast<const char*>(&vlen), 4);
    payload.append(value);

    uint32_t checksum = crc32::compute(payload);

    std::lock_guard<std::mutex> lk(mu_);
    out_.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    write_u32(out_, checksum);
    sync(); // only after this returns may the client be told OK
}

void WAL::append_put(const std::string& key, const std::string& value) {
    write_record(RecordType::PUT, key, value);
}

void WAL::append_delete(const std::string& key) {
    write_record(RecordType::DELETE, key, "");
}

// ─── Recovery: replay log on restart ─────────────────────────────────────────

std::vector<WALEntry> WAL::recover(const std::string& path) {
    std::vector<WALEntry> entries;
    if (!std::filesystem::exists(path)) return entries;

    std::ifstream in(path, std::ios::binary);
    if (!in) return entries;

    // Crash while the file was being created: no record can exist yet
    if (std::filesystem::file_size(path) < 5) return entries;

    // Validate header
    uint32_t magic   = read_u32(in);
    uint8_t  version = read_u8(in);
    if (magic != WAL_MAGIC || version != WAL_VERSION) {
        throw std::runtime_error("WAL: corrupt header in " + path);
    }

    while (in.peek() != EOF) {
        // Record the position so we can skip a corrupt tail
        auto record_start = in.tellg();

        // Read payload byte-by-byte
        uint8_t type_byte;
        in.read(reinterpret_cast<char*>(&type_byte), 1);
        if (!in) break;

        uint32_t klen = read_u32(in); if (!in) break;
        std::string key(klen, '\0');
        in.read(key.data(), klen);    if (!in) break;

        uint32_t vlen = read_u32(in); if (!in) break;
        std::string val(vlen, '\0');
        in.read(val.data(), vlen);    if (!in) break;

        uint32_t stored_crc = read_u32(in); if (!in) break;

        // Verify CRC
        std::string payload;
        payload.push_back(static_cast<char>(type_byte));
        payload.append(reinterpret_cast<const char*>(&klen), 4);
        payload.append(key);
        payload.append(reinterpret_cast<const char*>(&vlen), 4);
        payload.append(val);
        uint32_t actual_crc = crc32::compute(payload);

        if (actual_crc != stored_crc) {
            // Tail corruption (common after a crash mid-write) — stop here
            fprintf(stderr, "[WAL] CRC mismatch at offset %ld — stopping recovery\n",
                    static_cast<long>(record_start));
            break;
        }

        WALEntry e;
        e.type  = static_cast<RecordType>(type_byte);
        e.key   = std::move(key);
        e.value = std::move(val);
        entries.push_back(std::move(e));
    }

    fprintf(stderr, "[WAL] Recovered %zu entries from %s\n", entries.size(), path.c_str());
    return entries;
}
