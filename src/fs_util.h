#pragma once
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <unistd.h>

// Force a file's contents, or a directory's entries, to disk. A new or renamed
// file is only durable once its parent directory has been synced too.
inline void fsync_path(const std::string& path) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        throw std::runtime_error("open " + path + ": " + std::strerror(errno));
    int rc = ::fsync(fd);
    int saved = errno;
    ::close(fd);
    if (rc != 0)
        throw std::runtime_error("fsync " + path + ": " + std::strerror(saved));
}
