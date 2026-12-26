#include "protocol.h"
#include <sstream>
#include <algorithm>

std::optional<Command> Protocol::parse(const std::string& raw_line) {
    // Strip trailing \r\n
    std::string line = raw_line;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r'))
        line.pop_back();
    if (line.empty()) return std::nullopt;

    std::istringstream iss(line);
    std::string verb;
    iss >> verb;
    // Uppercase the verb for case-insensitivity
    std::transform(verb.begin(), verb.end(), verb.begin(), ::toupper);

    Command cmd;

    if (verb == "PING") {
        cmd.type = CommandType::PING;
    } else if (verb == "STATS") {
        cmd.type = CommandType::STATS;
    } else if (verb == "GET") {
        cmd.type = CommandType::GET;
        if (!(iss >> cmd.key)) return std::nullopt; // malformed
    } else if (verb == "DELETE") {
        cmd.type = CommandType::DELETE;
        if (!(iss >> cmd.key)) return std::nullopt;
    } else if (verb == "PUT") {
        cmd.type = CommandType::PUT;
        if (!(iss >> cmd.key)) return std::nullopt;
        // Value is everything after the key (may contain spaces if quoted,
        // but for simplicity we read the rest of the line)
        std::getline(iss, cmd.value);
        // Trim leading space
        if (!cmd.value.empty() && cmd.value.front() == ' ')
            cmd.value = cmd.value.substr(1);
        if (cmd.value.empty()) return std::nullopt;
    } else {
        cmd.type = CommandType::UNKNOWN;
    }
    return cmd;
}

std::string Protocol::ok()                        { return "OK\n"; }
std::string Protocol::pong()                      { return "PONG\n"; }
std::string Protocol::not_found()                 { return "NOT_FOUND\n"; }
std::string Protocol::value_response(const std::string& v) { return "VALUE " + v + "\n"; }
std::string Protocol::error(const std::string& m) { return "ERROR " + m + "\n"; }
std::string Protocol::stats(size_t mem, size_t ssts) {
    return "STATS mem=" + std::to_string(mem) + " ssts=" + std::to_string(ssts) + "\n";
}

std::vector<std::string> Protocol::extract_lines(std::string& buf) {
    std::vector<std::string> lines;
    size_t pos;
    while ((pos = buf.find('\n')) != std::string::npos) {
        lines.push_back(buf.substr(0, pos + 1));
        buf = buf.substr(pos + 1);
    }
    return lines;
}
