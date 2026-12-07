#pragma once

#include <cerrno>
#include <fcntl.h>
#include <string>
#include <sys/file.h>
#include <unistd.h>

namespace wsm::core {

inline std::string desktop_view_lock_path(const std::string& root) {
    return root + "/runtime/config/desktop-view.lock";
}

// The native viewer holds this lock for as long as it displays the guest desktop.
inline bool desktop_view_active(const std::string& root) {
    int fd = ::open(desktop_view_lock_path(root).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    bool active = ::flock(fd, LOCK_SH | LOCK_NB) < 0 && errno == EWOULDBLOCK;
    ::close(fd);
    return active;
}

} // namespace wsm::core
