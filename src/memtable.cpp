#include "memtable.h"
#include <mutex>
#include <shared_mutex>

void MemTable::put(const std::string& key, const std::string& value) {
    std::unique_lock<std::shared_mutex> lk(mu_);
    auto it = table_.find(key);
    if (it != table_.end()) {
        // Subtract old size contribution
        size_.fetch_sub(it->second.size(), std::memory_order_relaxed);
        it->second = value;
    } else {
        table_.emplace(key, value);
        size_.fetch_add(key.size(), std::memory_order_relaxed);
    }
    size_.fetch_add(value.size(), std::memory_order_relaxed);
}

std::optional<std::string> MemTable::get(const std::string& key) const {
    std::shared_lock<std::shared_mutex> lk(mu_);
    auto it = table_.find(key);
    if (it == table_.end()) return std::nullopt;
    return it->second;   // May be TOMBSTONE — caller checks
}

void MemTable::del(const std::string& key) {
    put(key, TOMBSTONE);  // reuse put with sentinel value
}

size_t MemTable::count() const {
    std::shared_lock<std::shared_mutex> lk(mu_);
    return table_.size();
}

std::map<std::string, std::string> MemTable::snapshot() const {
    std::shared_lock<std::shared_mutex> lk(mu_);
    return table_;  // sorted copy
}

bool MemTable::empty() const {
    std::shared_lock<std::shared_mutex> lk(mu_);
    return table_.empty();
}
