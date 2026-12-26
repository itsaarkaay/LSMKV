#include "lsm_engine.h"
#include "fs_util.h"
#include <filesystem>
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <sstream>
#include <iomanip>

namespace fs = std::filesystem;

// Files are named with an increasing number, zero-padded to 5 digits. Comparing
// length first keeps the order right even past 99999.
static bool older_file(const std::string& a, const std::string& b) {
    return a.size() != b.size() ? a.size() < b.size() : a < b;
}

// ─── Constructor / Destructor ────────────────────────────────────────────────

LSMEngine::LSMEngine() : LSMEngine(Config{}) {}

LSMEngine::LSMEngine(Config cfg) : cfg_(std::move(cfg)) {
    fs::create_directories(cfg_.data_dir);

    mem_ = std::make_shared<MemTable>();

    load_existing_sstables();
    recover();
    wal_ = std::make_unique<WAL>(next_wal_path());

    // Start background threads
    flush_thread_   = std::thread(&LSMEngine::flush_loop,   this);
    compact_thread_ = std::thread(&LSMEngine::compact_loop, this);

    fprintf(stderr, "[LSMEngine] Started. data_dir=%s  existing_ssts=%zu\n",
            cfg_.data_dir.c_str(), sstables_.size());
}

LSMEngine::~LSMEngine() {
    {
        std::lock_guard<std::mutex> lk(mem_mu_);
        stop_.store(true);
    }
    flush_cv_.notify_all();
    stop_cv_.notify_all();
    if (flush_thread_.joinable())   flush_thread_.join();
    if (compact_thread_.joinable()) compact_thread_.join();

    try {
        flush_now();
    } catch (std::exception& ex) {
        // Nothing is lost: the WAL is still there for the next start
        fprintf(stderr, "[LSMEngine] Final flush failed: %s\n", ex.what());
    }
}

// ─── WAL Recovery ────────────────────────────────────────────────────────────
//
//  A crash during a flush leaves two logs: the one being flushed and the active
//  one. Replay them oldest first, save the result as an SSTable, and only then
//  delete them. Crashing in here is safe: the next start replays them again.
//
void LSMEngine::recover() {
    std::vector<std::string> logs;
    for (auto& p : fs::directory_iterator(cfg_.data_dir))
        if (p.path().extension() == ".log") logs.push_back(p.path().string());
    std::sort(logs.begin(), logs.end(), older_file);

    for (auto& log : logs) {
        for (auto& e : WAL::recover(log)) {
            if (e.type == RecordType::PUT)
                mem_->put(e.key, e.value);
            else
                mem_->del(e.key);
        }
        std::string stem = fs::path(log).stem().string(); // e.g. "wal_00042"
        if (stem.size() > 4)
            wal_counter_ = std::max<uint64_t>(wal_counter_,
                                              std::stoull(stem.substr(4)) + 1);
    }

    if (!mem_->empty()) {
        sstables_.insert(sstables_.begin(), write_sstable(mem_->snapshot()));
        mem_ = std::make_shared<MemTable>();
    }
    for (auto& log : logs) fs::remove(log);
}

// ─── Load existing SSTables on startup ───────────────────────────────────────

void LSMEngine::load_existing_sstables() {
    std::vector<std::string> sst_paths;
    for (auto& p : fs::directory_iterator(cfg_.data_dir)) {
        if (p.path().extension() == ".tmp")
            fs::remove(p.path()); // unfinished when the last run crashed
        else if (p.path().extension() == ".sst")
            sst_paths.push_back(p.path().string());
    }
    // Sort by filename (they encode a monotone counter)
    std::sort(sst_paths.begin(), sst_paths.end(), older_file);

    std::unique_lock<std::shared_mutex> lk(sstables_mu_);
    for (auto it = sst_paths.rbegin(); it != sst_paths.rend(); ++it) {
        try {
            sstables_.push_back(std::make_shared<SSTableReader>(*it));
            // Derive counter from filename to keep sst_counter_ consistent
            std::string stem = fs::path(*it).stem().string(); // e.g. "sst_00042"
            if (stem.size() > 4) {
                uint64_t n = std::stoull(stem.substr(4));
                if (n >= sst_counter_) sst_counter_ = n + 1;
            }
        } catch (std::exception& ex) {
            fprintf(stderr, "[LSMEngine] Could not load SSTable %s: %s\n",
                    it->c_str(), ex.what());
        }
    }
}

// ─── Write path ──────────────────────────────────────────────────────────────

void LSMEngine::put(const std::string& key, const std::string& value) {
    std::lock_guard<std::mutex> lk(mem_mu_);
    wal_->append_put(key, value);
    mem_->put(key, value);
    maybe_request_flush();
}

void LSMEngine::del(const std::string& key) {
    std::lock_guard<std::mutex> lk(mem_mu_);
    wal_->append_delete(key);
    mem_->del(key);
    maybe_request_flush();
}

void LSMEngine::maybe_request_flush() {
    if (mem_->size_bytes() < cfg_.flush_threshold) return;
    flush_needed_.store(true);
    flush_cv_.notify_one();
}

// ─── Read path ────────────────────────────────────────────────────────────────

std::optional<std::string> LSMEngine::get(const std::string& key) {
    // 1. Active MemTable, then the one being flushed (if any)
    {
        std::lock_guard<std::mutex> lk(mem_mu_);
        for (auto& table : {mem_, imm_}) {
            if (!table) continue;
            if (auto v = table->get(key)) {
                if (*v == TOMBSTONE) return std::nullopt;
                return v;
            }
        }
    }

    // 2. SSTables, newest → oldest
    std::shared_lock<std::shared_mutex> lk(sstables_mu_);
    for (auto& sst : sstables_) {
        if (auto v = sst->get(key)) {
            if (*v == TOMBSTONE) return std::nullopt;
            return v;
        }
    }
    return std::nullopt;
}

// ─── Flush helpers ────────────────────────────────────────────────────────────

static std::string numbered(const std::string& prefix, uint64_t n,
                            const std::string& extension) {
    std::ostringstream oss;
    oss << prefix << std::setw(5) << std::setfill('0') << n << extension;
    return oss.str();
}

std::string LSMEngine::next_sst_path() {
    return numbered(cfg_.data_dir + "/sst_", sst_counter_++, ".sst");
}

std::string LSMEngine::next_wal_path() {
    return numbered(cfg_.data_dir + "/wal_", wal_counter_++, ".log");
}

// Write to a temporary name, sync, then rename: a crash can leave a stray .tmp
// file but never a half-written .sst.
std::shared_ptr<SSTableReader> LSMEngine::write_sstable(
    const std::map<std::string,std::string>& entries)
{
    std::string path = next_sst_path();
    std::string tmp  = path + ".tmp";
    SSTableWriter writer(tmp);
    for (auto& [k, v] : entries)
        writer.add(v == TOMBSTONE ? RecordType::DELETE : RecordType::PUT, k, v);
    writer.finish();
    fs::rename(tmp, path);
    fsync_path(cfg_.data_dir);
    return std::make_shared<SSTableReader>(path);
}

void LSMEngine::flush_now() {
    std::lock_guard<std::mutex> disk(disk_mu_);

    // Swap the MemTable and its WAL together, so that writes arriving during
    // the flush go to a new log and are untouched when the old one is deleted.
    std::shared_ptr<MemTable> flushing;
    std::string old_wal;
    {
        std::lock_guard<std::mutex> lk(mem_mu_);
        if (mem_->empty()) return;
        auto new_wal = std::make_unique<WAL>(next_wal_path());
        old_wal  = wal_->path();
        wal_     = std::move(new_wal);
        flushing = imm_ = mem_;
        mem_     = std::make_shared<MemTable>();
    }

    auto entries = flushing->snapshot();
    auto reader  = write_sstable(entries);
    fprintf(stderr, "[LSMEngine] Flushed %zu entries → %s\n",
            entries.size(), reader->path().c_str());
    {
        std::unique_lock<std::shared_mutex> lk(sstables_mu_);
        sstables_.insert(sstables_.begin(), std::move(reader));
    }
    {
        std::lock_guard<std::mutex> lk(mem_mu_);
        imm_.reset(); // readers can now find the data in the SSTable
    }
    fs::remove(old_wal);
}

// ─── Background flush loop ────────────────────────────────────────────────────

void LSMEngine::flush_loop() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(mem_mu_);
            flush_cv_.wait(lk, [this]{
                return flush_needed_.load() || stop_.load();
            });
            if (stop_) return;
            flush_needed_.store(false);
        }
        flush_now();
    }
}

// ─── Background compaction loop ───────────────────────────────────────────────

void LSMEngine::compact_loop() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(mem_mu_);
            stop_cv_.wait_for(
                lk, std::chrono::milliseconds(cfg_.compaction_interval_ms),
                [this]{ return stop_.load(); });
            if (stop_) return;
        }

        size_t count;
        {
            std::shared_lock<std::shared_mutex> lk(sstables_mu_);
            count = sstables_.size();
        }
        if (static_cast<int>(count) >= cfg_.compaction_trigger)
            do_compaction();
    }
}

// ─── Compaction ──────────────────────────────────────────────────────────────
//
//  Merge ALL SSTables into one. The newest version of each key wins, and deleted
//  keys are dropped since no older table is left for them to hide.
//  The old tables keep serving reads until the merged one replaces them.
//
void LSMEngine::do_compaction() {
    std::lock_guard<std::mutex> disk(disk_mu_);

    std::vector<std::shared_ptr<SSTableReader>> old_tables;
    {
        std::shared_lock<std::shared_mutex> lk(sstables_mu_);
        old_tables = sstables_;
    }
    fprintf(stderr, "[Compaction] Merging %zu SSTables...\n", old_tables.size());

    // Oldest → newest, so newer values overwrite older ones
    std::map<std::string, std::string> merged;
    for (auto it = old_tables.rbegin(); it != old_tables.rend(); ++it)
        for (auto& rec : (*it)->scan_all())
            merged[rec.key] = rec.value;
    for (auto it = merged.begin(); it != merged.end();)
        it = it->second == TOMBSTONE ? merged.erase(it) : std::next(it);

    auto reader = write_sstable(merged);
    fprintf(stderr, "[Compaction] Done → %s  (%zu live keys)\n",
            reader->path().c_str(), merged.size());
    {
        std::unique_lock<std::shared_mutex> lk(sstables_mu_);
        sstables_.assign(1, std::move(reader));
    }

    // Delete oldest first. If a crash interrupts this, a surviving tombstone is
    // then always newer than any surviving value, so no deleted key comes back.
    for (auto it = old_tables.rbegin(); it != old_tables.rend(); ++it) {
        fs::remove((*it)->path());
        fsync_path(cfg_.data_dir);
    }
}

// ─── Statistics ───────────────────────────────────────────────────────────────

size_t LSMEngine::memtable_size() const {
    std::lock_guard<std::mutex> lk(mem_mu_);
    return mem_->size_bytes();
}

size_t LSMEngine::sstable_count() const {
    std::shared_lock<std::shared_mutex> lk(sstables_mu_);
    return sstables_.size();
}
