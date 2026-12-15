// A temporary file in a folder of our own, for hosts whose tmpfile() fails (hle_fs.cpp temp_file): Android, where
// bionic's tmpfile() tries only /tmp and /data/local/tmp, which an app can't write, and consoles, which have no
// writable /tmp at all. Not on Windows, whose tmpfile() is used as it is.
#pragma once

#if !defined(_WIN32)
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

namespace nx {

// A new file in `dir` (made when missing, only the last part of the path), unlinked at once: nothing is left behind
// when it is closed or the process ends. nullptr when it can't be made (errno says why).
inline FILE* temp_file_in(const std::string& dir) {
    if (dir.empty()) {
        errno = ENOENT;
        return nullptr;
    }
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) return nullptr;
    std::string path = dir + "/virtual.XXXXXX";
    int fd = mkstemp(path.data());
    if (fd < 0) return nullptr;
    unlink(path.c_str());
    FILE* f = fdopen(fd, "w+b");
    if (!f) close(fd);
    return f;
}

}  // namespace nx
#endif
