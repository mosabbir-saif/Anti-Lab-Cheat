#include <chrono>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <sys/sendfile.h>

#include <iostream>
#include <map>
#include <string>
#include <vector>

struct RecentDirOpen {
    std::chrono::steady_clock::time_point ts;
    int count;
};

static bool add_watch(int inotify_fd, const std::string &path, std::map<int, std::string> &wd_map) {
    int wd = inotify_add_watch(inotify_fd, path.c_str(), IN_OPEN | IN_CREATE | IN_MOVED_TO);
    if (wd < 0) {
        std::cerr << "inotify_add_watch(" << path << ") failed: " << strerror(errno) << "\n";
        return false;
    }
    wd_map[wd] = path;
    return true;
}

static bool is_child_path(const std::string &path, const std::string &parent) {
    if (parent == "/") {
        return path.size() > 1 && path[0] == '/';
    }
    std::string prefix = parent;
    if (prefix.back() != '/') {
        prefix += '/';
    }
    return path.rfind(prefix, 0) == 0;
}

static void watch_subtree(int inotify_fd, const std::string &root, std::map<int, std::string> &wd_map) {
    std::vector<std::string> stack = {root};
    while (!stack.empty()) {
        std::string dir_path = stack.back();
        stack.pop_back();

        add_watch(inotify_fd, dir_path, wd_map);

        DIR *dir = opendir(dir_path.c_str());
        if (dir == nullptr) {
            continue;
        }

        struct dirent *entry;
        while ((entry = readdir(dir)) != nullptr) {
            if (entry->d_name[0] == '.') {
                continue;
            }

            std::string child_path = dir_path + "/" + entry->d_name;
            bool is_dir = false;
            if (entry->d_type == DT_DIR) {
                is_dir = true;
            } else if (entry->d_type == DT_UNKNOWN) {
                struct stat st;
                if (stat(child_path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
                    is_dir = true;
                }
            }

            if (is_dir) {
                stack.push_back(child_path);
            }
        }
        closedir(dir);
    }
}

static std::string resolve_watch_path() {
    const char *home = getenv("HOME");
    if (home == nullptr || home[0] == '\0') {
        home = "/home";
    }
    if (strcmp(home, "/root") == 0) {
        const char *sudo_user = getenv("SUDO_USER");
        if (sudo_user != nullptr && sudo_user[0] != '\0') {
            return std::string("/home/") + sudo_user;
        }
    }
    return std::string(home);
}

static std::string build_full_path(const std::string &dir, const struct inotify_event *event) {
    if (event->len > 0) {
        return dir + "/" + event->name;
    }
    return dir;
}

static bool is_root_path(const std::string &path) {
    return path == "/root" || path.rfind("/root/", 0) == 0;
}

static std::string default_copy_root() {
    const char *home = getenv("HOME");
    if (home == nullptr || home[0] == '\0') {
        return std::string("/tmp/accessed_files_copy");
    }
    return std::string("/tmp/accessed_files_copy");
}

static bool ensure_parent_dir(const std::string &path) {
    size_t pos = path.find_last_of('/');
    if (pos == std::string::npos) {
        return true;
    }
    std::string dir = path.substr(0, pos);
    if (dir.empty()) {
        return true;
    }
    struct stat st;
    if (stat(dir.c_str(), &st) == 0) {
        return S_ISDIR(st.st_mode);
    }
    std::string partial;
    if (dir[0] == '/') {
        partial = "/";
    }
    for (size_t i = 0; i < dir.size(); ++i) {
        if (dir[i] == '/' && i > 0) {
            std::string prefix = dir.substr(0, i);
            if (prefix.empty()) {
                continue;
            }
            if (stat(prefix.c_str(), &st) != 0) {
                if (mkdir(prefix.c_str(), 0755) != 0 && errno != EEXIST) {
                    return false;
                }
            }
        }
    }
    if (stat(dir.c_str(), &st) != 0) {
        if (mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
            return false;
        }
    }
    return true;
}

static std::string get_relative_path(const std::string &path, const std::string &base) {
    if (base.empty() || base == "/") {
        return path.size() > 1 && path[0] == '/' ? path.substr(1) : path;
    }
    std::string normalized_base = base;
    if (normalized_base.back() == '/') {
        normalized_base.pop_back();
    }
    if (path == normalized_base) {
        return std::string();
    }
    if (path.rfind(normalized_base + "/", 0) == 0) {
        return path.substr(normalized_base.size() + 1);
    }
    return path;
}

static bool copy_file_to_dir(const std::string &src_path, const std::string &dest_dir, const std::string &watch_root) {
    struct stat st;
    if (stat(src_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    std::string rel = get_relative_path(src_path, watch_root);
    if (rel.empty()) {
        return false;
    }
    std::string dest_path = dest_dir + "/" + rel;
    if (!ensure_parent_dir(dest_path)) {
        return false;
    }
    int src_fd = open(src_path.c_str(), O_RDONLY);
    if (src_fd < 0) {
        return false;
    }
    int dst_fd = open(dest_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
    if (dst_fd < 0) {
        close(src_fd);
        return false;
    }
    off_t offset = 0;
    ssize_t written;
    while (offset < st.st_size) {
        written = sendfile(dst_fd, src_fd, &offset, st.st_size - offset);
        if (written <= 0) {
            if (errno == EINTR) {
                continue;
            }
            close(src_fd);
            close(dst_fd);
            return false;
        }
    }
    close(src_fd);
    close(dst_fd);
    return true;
}

int main(int argc, char *argv[]) {
    std::string watch_path;
    std::string copy_root;
    if (argc > 1) {
        watch_path = argv[1];
    } else {
        watch_path = resolve_watch_path();
    }
    if (argc > 2) {
        copy_root = argv[2];
    } else {
        copy_root = default_copy_root();
    }

    if (!ensure_parent_dir(copy_root + "/.dummy")) {
        std::cerr << "Failed to create copy root directory: " << copy_root << "\n";
        return EXIT_FAILURE;
    }

    int inotify_fd = inotify_init();
    if (inotify_fd < 0) {
        std::cerr << "inotify_init failed: " << strerror(errno) << "\n";
        return EXIT_FAILURE;
    }

    std::map<int, std::string> wd_map;
    watch_subtree(inotify_fd, watch_path, wd_map);

    std::cout << "Monitoring file open events under: " << watch_path << "\n";
    std::cout << "Run as root for full coverage. Press Ctrl+C to stop.\n";
    std::cout << "Copying accessed files to: " << copy_root << "\n";

    const size_t buffer_size = (sizeof(struct inotify_event) + NAME_MAX + 1) * 1024;
    std::vector<char> buffer(buffer_size);
    std::map<std::string, RecentDirOpen> recent_dir_open;
    const auto scan_threshold = std::chrono::milliseconds(150);
    const int suppression_limit = 4;

    while (true) {
        ssize_t length = read(inotify_fd, buffer.data(), buffer.size());
        if (length < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::cerr << "read failed: " << strerror(errno) << "\n";
            break;
        }

        ssize_t offset = 0;
        const auto now = std::chrono::steady_clock::now();
        while (offset < length) {
            struct inotify_event *event = reinterpret_cast<struct inotify_event *>(buffer.data() + offset);
            auto it = wd_map.find(event->wd);
            if (it != wd_map.end()) {
                const std::string &dir = it->second;
                std::string full_path = build_full_path(dir, event);
                if (is_root_path(full_path)) {
                    offset += sizeof(struct inotify_event) + event->len;
                    continue;
                }
                bool is_dir = (event->mask & IN_ISDIR) != 0;
                bool is_self_dir_open = (event->len == 0) && is_dir;
                if ((event->mask & IN_OPEN) != 0) {
                    if (is_self_dir_open) {
                        recent_dir_open[full_path] = {now, 0};
                        std::cout << "OPEN: " << full_path << "\n";
                    } else {
                        bool suppress = false;
                        for (auto rit = recent_dir_open.begin(); rit != recent_dir_open.end();) {
                            if (now - rit->second.ts > scan_threshold) {
                                rit = recent_dir_open.erase(rit);
                                continue;
                            }
                            if (is_child_path(full_path, rit->first)) {
                                rit->second.count++;
                                if (rit->second.count > suppression_limit) {
                                    suppress = true;
                                }
                            }
                            ++rit;
                        }
                        if (!suppress) {
                            if (is_dir) {
                                std::cout << "OPEN: " << full_path << "\n";
                            } else {
                                std::cout << "ACCESSED: " << full_path << "\n";
                                if (!is_root_path(full_path) && full_path.rfind(copy_root + "/", 0) != 0) {
                                    copy_file_to_dir(full_path, copy_root, watch_path);
                                }
                            }
                        }
                    }
                }
                if ((event->mask & (IN_CREATE | IN_MOVED_TO)) && is_dir) {
                    std::string child_path = build_full_path(dir, event);
                    watch_subtree(inotify_fd, child_path, wd_map);
                }
            }
            offset += sizeof(struct inotify_event) + event->len;
        }
    }

    close(inotify_fd);
    return EXIT_SUCCESS;
}
