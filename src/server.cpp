#include "server.h"
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/eventfd.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <cstring>
#include <stdexcept>
#include <cassert>
#include <cstdio>
#include <mutex>

static constexpr int MAX_EVENTS  = 256;
static constexpr int RECV_BUFSIZE = 4096;

TCPServer::TCPServer(LSMEngine& engine, int port, size_t num_workers)
    : engine_(engine), port_(port), pool_(num_workers)
{}

TCPServer::~TCPServer() {
    if (epoll_fd_ != -1)  close(epoll_fd_);
    if (listen_fd_ != -1) close(listen_fd_);
    if (event_fd_  != -1) close(event_fd_);
}

void TCPServer::set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) throw std::runtime_error("fcntl F_GETFL failed");
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
        throw std::runtime_error("fcntl F_SETFL O_NONBLOCK failed");
}

void TCPServer::epoll_add(int fd, uint32_t events) {
    struct epoll_event ev{};
    ev.events  = events;
    ev.data.fd = fd;
    if (epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, fd, &ev) < 0)
        throw std::runtime_error(std::string("epoll_ctl ADD: ") + strerror(errno));
}

void TCPServer::epoll_del(int fd) {
    epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
}

void TCPServer::setup_listen_socket() {
    listen_fd_ = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) throw std::runtime_error("socket() failed");

    int opt = 1;
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
    // Disable Nagle's algorithm for lower latency
    setsockopt(listen_fd_, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

    set_nonblocking(listen_fd_);

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port        = htons(static_cast<uint16_t>(port_));

    if (bind(listen_fd_, (sockaddr*)&addr, sizeof(addr)) < 0)
        throw std::runtime_error(std::string("bind() failed: ") + strerror(errno));
    if (listen(listen_fd_, SOMAXCONN) < 0)
        throw std::runtime_error("listen() failed");
}

void TCPServer::setup_epoll() {
    epoll_fd_ = epoll_create1(EPOLL_CLOEXEC);
    if (epoll_fd_ < 0) throw std::runtime_error("epoll_create1() failed");

    // Add the listening socket
    epoll_add(listen_fd_, EPOLLIN);

    // eventfd for graceful shutdown
    event_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (event_fd_ < 0) throw std::runtime_error("eventfd() failed");
    epoll_add(event_fd_, EPOLLIN);
}

void TCPServer::run() {
    setup_listen_socket();
    setup_epoll();
    running_.store(true);

    fprintf(stderr, "[Server] Listening on port %d  workers=%zu\n",
            port_, pool_.thread_count());

    struct epoll_event events[MAX_EVENTS];

    while (running_.load()) {
        int n = epoll_wait(epoll_fd_, events, MAX_EVENTS, -1);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }

        for (int i = 0; i < n; i++) {
            int fd = events[i].data.fd;

            if (fd == event_fd_) {
                // Stop signal received
                running_.store(false);
                break;
            } else if (fd == listen_fd_) {
                accept_clients();
            } else {
                if (events[i].events & (EPOLLHUP | EPOLLERR)) {
                    close_conn(fd);
                } else if (events[i].events & EPOLLIN) {
                    handle_readable(fd);
                }
            }
        }
    }

    fprintf(stderr, "[Server] Shutting down.\n");
}

void TCPServer::stop() {
    uint64_t v = 1;
    write(event_fd_, &v, sizeof(v)); // wake up epoll_wait
}

void TCPServer::accept_clients() {
    for (;;) {
        sockaddr_in peer{};
        socklen_t plen = sizeof(peer);
        int cfd = accept4(listen_fd_, (sockaddr*)&peer, &plen, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            perror("accept4");
            break;
        }
        int opt = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));

        conns_[cfd] = ConnState{};
        // EPOLLIN | EPOLLET for edge-triggered non-blocking reads
        epoll_add(cfd, EPOLLIN | EPOLLET);

        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
        fprintf(stderr, "[Server] New connection fd=%d from %s:%d\n",
                cfd, ip, ntohs(peer.sin_port));
    }
}

void TCPServer::handle_readable(int fd) {
    auto it = conns_.find(fd);
    if (it == conns_.end()) return;
    ConnState& state = it->second;

    // Read until EAGAIN (edge-triggered requires draining the buffer)
    char buf[RECV_BUFSIZE];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            state.recv_buf.append(buf, n);
        } else if (n == 0) {
            // Graceful disconnect
            close_conn(fd);
            return;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            close_conn(fd);
            return;
        }
    }

    // Parse complete lines from receive buffer
    auto lines = Protocol::extract_lines(state.recv_buf);
    for (auto& line : lines) {
        auto cmd = Protocol::parse(line);
        if (!cmd) {
            send_response(fd, Protocol::error("malformed command"));
            continue;
        }
        handle_command(fd, *cmd, state);
    }
}

// Note: for simplicity, command execution happens synchronously on the epoll
// thread for now. In the thread-pool variant (production), we would capture
// the fd + command and dispatch to the pool, with a mutex-protected write path.
void TCPServer::handle_command(int fd, const Command& cmd, ConnState& /*state*/) {
    std::string resp;
    try {
        switch (cmd.type) {
        case CommandType::PING:
            resp = Protocol::pong();
            break;
        case CommandType::STATS:
            resp = Protocol::stats(engine_.memtable_size(), engine_.sstable_count());
            break;
        case CommandType::GET: {
            auto v = engine_.get(cmd.key);
            resp = v ? Protocol::value_response(*v) : Protocol::not_found();
            break;
        }
        case CommandType::PUT:
            engine_.put(cmd.key, cmd.value);
            resp = Protocol::ok();
            break;
        case CommandType::DELETE:
            engine_.del(cmd.key);
            resp = Protocol::ok();
            break;
        default:
            resp = Protocol::error("unknown command");
        }
    } catch (std::exception& e) {
        resp = Protocol::error(e.what());
    }
    send_response(fd, resp);
}

void TCPServer::send_response(int fd, const std::string& resp) {
    size_t total = 0;
    while (total < resp.size()) {
        ssize_t n = send(fd, resp.data() + total, resp.size() - total, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                // In production: buffer in send_buf and re-arm EPOLLOUT
                // For simplicity: spin-wait (acceptable for small responses)
                continue;
            }
            close_conn(fd);
            return;
        }
        total += n;
    }
}

void TCPServer::close_conn(int fd) {
    fprintf(stderr, "[Server] Closing fd=%d\n", fd);
    epoll_del(fd);
    close(fd);
    conns_.erase(fd);
}
