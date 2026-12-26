#pragma once
#include <string>
#include <optional>
#include <vector>

// ─────────────────────────────────────────────────────────────────────────────
//  Application Protocol (text-based, Redis-inspired)
//
//  Client → Server:
//    PUT <key> <value>\n
//    GET <key>\n
//    DELETE <key>\n
//    STATS\n
//    PING\n
//
//  Server → Client:
//    OK\n                     (PUT / DELETE success)
//    VALUE <value>\n          (GET hit)
//    NOT_FOUND\n              (GET miss)
//    STATS mem=<N> ssts=<N>\n
//    PONG\n
//    ERROR <message>\n
//
//  Keys and values may NOT contain spaces. For binary data a Base64 layer
//  would be added in production; here we keep it simple.
// ─────────────────────────────────────────────────────────────────────────────

enum class CommandType { PUT, GET, DELETE, STATS, PING, UNKNOWN };

struct Command {
    CommandType type = CommandType::UNKNOWN;
    std::string key;
    std::string value;   // only for PUT
};

class Protocol {
public:
    // Parse one command from a null-terminated C string.
    // Returns nullopt if the line is incomplete (needs more data).
    static std::optional<Command> parse(const std::string& line);

    // Format a response string (includes trailing \n)
    static std::string ok();
    static std::string value_response(const std::string& val);
    static std::string not_found();
    static std::string pong();
    static std::string stats(size_t mem_bytes, size_t sst_count);
    static std::string error(const std::string& msg);

    // Split a newline-terminated stream buffer into complete lines.
    // Returns complete lines; leaves any partial line in `buf`.
    static std::vector<std::string> extract_lines(std::string& buf);
};
