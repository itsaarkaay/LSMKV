#include "lsm_engine.h"
#include "server.h"
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <string>
#include <thread>
#include <chrono>

// ─────────────────────────────────────────────────────────────────────────────
//  Globals for signal handling
// ─────────────────────────────────────────────────────────────────────────────
static TCPServer* g_server = nullptr;

static void signal_handler(int sig) {
    fprintf(stderr, "\n[Main] Caught signal %d — shutting down gracefully...\n", sig);
    if (g_server) g_server->stop();
}

// ─────────────────────────────────────────────────────────────────────────────
//  Built-in self-test: clean restart and compaction.
//  Real crashes (SIGKILL) are covered by tests/crash_test.py.
//  Run with: ./lsmkv --test
// ─────────────────────────────────────────────────────────────────────────────
static bool run_self_test() {
    fprintf(stderr, "\n=== LSM-KV Self-Test ===\n\n");

    LSMEngine::Config cfg;
    cfg.data_dir         = "./test_data";
    cfg.flush_threshold  = 512; // tiny threshold so flush triggers immediately

    // Phase 1: Write 100 keys, then shut down cleanly
    {
        fprintf(stderr, "[Test] Phase 1: Writing 100 keys...\n");
        LSMEngine engine(cfg);
        for (int i = 0; i < 100; i++) {
            engine.put("key:" + std::to_string(i), "value:" + std::to_string(i));
        }
        engine.put("survivor", "yes");
        engine.del("key:50");  // delete one key
        fprintf(stderr, "[Test] Phase 1 done.\n");
    }

    // Phase 2: Restart and verify the data
    {
        fprintf(stderr, "\n[Test] Phase 2: Restarting engine...\n");
        LSMEngine engine2(cfg);

        bool ok = true;
        for (int i = 0; i < 100; i++) {
            if (i == 50) continue; // was deleted
            auto v = engine2.get("key:" + std::to_string(i));
            if (!v || *v != "value:" + std::to_string(i)) {
                fprintf(stderr, "  FAIL: key:%d not recovered!\n", i);
                ok = false;
            }
        }
        // Deleted key must be absent
        if (engine2.get("key:50").has_value()) {
            fprintf(stderr, "  FAIL: key:50 should be deleted!\n");
            ok = false;
        }
        // Survivor
        auto sv = engine2.get("survivor");
        if (!sv || *sv != "yes") {
            fprintf(stderr, "  FAIL: 'survivor' not recovered!\n");
            ok = false;
        }

        if (!ok) return false;
        fprintf(stderr, "[Test] ✓ All keys present after restart. "
                        "Tombstone respected.\n");

        // Phase 3: Write more data and trigger compaction
        fprintf(stderr, "\n[Test] Phase 3: Triggering compaction...\n");
        for (int i = 100; i < 1000; i++)
            engine2.put("bigkey:" + std::to_string(i),
                        std::string(64, 'X'));  // 64-byte values
        engine2.flush_now();
        std::this_thread::sleep_for(std::chrono::seconds(7)); // let compaction run
        fprintf(stderr, "[Test] After compaction: %zu SSTables\n",
                engine2.sstable_count());
    }

    fprintf(stderr, "\n=== Self-Test Complete ===\n");
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Main
// ─────────────────────────────────────────────────────────────────────────────
int main(int argc, char** argv) {
    // Parse optional arguments
    int         port       = 7379;
    std::string data_dir   = "./data";
    bool        run_test   = false;
    size_t      flush_bytes = MEMTABLE_FLUSH_THRESHOLD;
    int         compact_ms  = 5000;
    size_t      workers    = std::thread::hardware_concurrency();
    if (workers == 0) workers = 4;

    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--test") {
            run_test = true;
        } else if (arg == "--port" && i + 1 < argc) {
            port = std::stoi(argv[++i]);
        } else if (arg == "--data" && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (arg == "--workers" && i + 1 < argc) {
            workers = std::stoul(argv[++i]);
        } else if (arg == "--flush-bytes" && i + 1 < argc) {
            flush_bytes = std::stoul(argv[++i]);
        } else if (arg == "--compact-ms" && i + 1 < argc) {
            compact_ms = std::stoi(argv[++i]);
        } else if (arg == "--help") {
            fprintf(stderr,
                "Usage: %s [--port N] [--data DIR] [--workers N] [--test]\n"
                "\n"
                "  --port N      TCP port to listen on (default: 7379)\n"
                "  --data DIR    Data directory for WAL and SSTables (default: ./data)\n"
                "  --workers N   Thread pool size (default: hardware concurrency)\n"
                "  --flush-bytes N  Flush the MemTable at this size (default: 2 MB)\n"
                "  --compact-ms N   Compaction check interval (default: 5000)\n"
                "  --test        Run built-in self-test\n"
                "\n"
                "Protocol (text, newline-terminated):\n"
                "  PUT <key> <value>\n"
                "  GET <key>\n"
                "  DELETE <key>\n"
                "  STATS\n"
                "  PING\n",
                argv[0]);
            return 0;
        }
    }

    if (run_test) {
        return run_self_test() ? 0 : 1;
    }

    // ── Normal server mode ────────────────────────────────────────────────────
    LSMEngine::Config cfg;
    cfg.data_dir           = data_dir;
    cfg.flush_threshold    = flush_bytes;
    cfg.compaction_interval_ms = compact_ms;
    cfg.compaction_trigger = L0_COMPACTION_TRIGGER;

    LSMEngine engine(cfg);
    TCPServer server(engine, port, workers);
    g_server = &server;

    // Graceful SIGINT / SIGTERM handling
    signal(SIGINT,  signal_handler);
    signal(SIGTERM, signal_handler);

    fprintf(stderr, "[Main] LSM-KV server starting on port %d\n"
                    "       data_dir=%s  workers=%zu\n"
                    "       Press Ctrl+C to stop.\n",
            port, data_dir.c_str(), workers);

    server.run();   // blocks until stop() is called

    fprintf(stderr, "[Main] Server stopped. Flushing remaining data...\n");
    engine.flush_now();
    fprintf(stderr, "[Main] Clean shutdown complete.\n");
    return 0;
}
