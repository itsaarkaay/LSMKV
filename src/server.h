#pragma once
#include "lsm_engine.h"
#include "thread_pool.h"
#include "protocol.h"
#include <string>
#include <unordered_map>
#include <atomic>

// ─────────────────────────────────────────────────────────────────────────────
//  TCPServer — multi-client server using epoll
//
//  OS concepts demonstrated:
//   ┌─────────────────────────────────────────────────────────────────────┐
//   │  epoll (Linux)     — O(1) event notification for N connections      │
//   │  Non-blocking I/O  — no thread blocked waiting for a single client  │
//   │  Edge-triggered    — EPOLLET: notified only on new data arrivals    │
//   │  SO_REUSEPORT      — fast server restart without TIME_WAIT          │
//   └─────────────────────────────────────────────────────────────────────┘
//
//  Architecture:
//   • One epoll thread monitors all FDs
//   • On readable client FD: read data into per-connection buffer,
//     parse complete lines and run each command on the same thread
//   • pool_ is created but not used yet; dispatching to it is future work
// ─────────────────────────────────────────────────────────────────────────────

class TCPServer {
public:
    TCPServer(LSMEngine& engine, int port, size_t num_workers = 4);
    ~TCPServer();

    // Blocking: enter the epoll event loop.  Returns only after stop().
    void run();

    // Signal the event loop to terminate gracefully.
    void stop();

private:
    LSMEngine&  engine_;
    int         port_;
    int         listen_fd_ = -1;
    int         epoll_fd_  = -1;
    int         event_fd_  = -1;   // used to wake up epoll on stop()
    std::atomic<bool> running_{false};
    ThreadPool  pool_;

    // Per-connection state
    struct ConnState {
        std::string recv_buf;
        std::string send_buf;
    };
    std::unordered_map<int, ConnState> conns_;   // fd → state (epoll thread only)

    void setup_listen_socket();
    void setup_epoll();
    void accept_clients();
    void handle_readable(int fd);
    void handle_command(int fd, const Command& cmd, ConnState& state);
    void send_response(int fd, const std::string& resp);
    void close_conn(int fd);

    void set_nonblocking(int fd);
    void epoll_add(int fd, uint32_t events);
    void epoll_del(int fd);
};
