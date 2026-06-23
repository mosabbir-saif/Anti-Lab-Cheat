#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/connector.h>
#include <linux/netlink.h>
#include <linux/cn_proc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>
#include <vector>

static std::string read_proc_cmdline(pid_t pid) {
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
	std::ifstream f(path, std::ios::binary);
	if (!f.is_open()) {
		return std::string();
	}
	std::string cmdline;
	std::getline(f, cmdline, '\0');
	if (cmdline.empty()) {
		return std::string();
	}
	std::string result;
	f.clear();
	f.seekg(0);
	while (std::getline(f, cmdline, '\0')) {
		if (!result.empty()) {
			result += ' ';
		}
		result += cmdline;
	}
	return result;
}

static std::string basename_from_path(const std::string &path) {
	size_t pos = path.find_last_of("/");
	if (pos == std::string::npos) {
		return path;
	}
	return path.substr(pos + 1);
}

static std::string extract_app_name(const std::string &cmdline) {
	if (cmdline.empty()) {
		return std::string();
	}
	std::istringstream iss(cmdline);
	std::string first;
	if (!(iss >> first)) {
		return std::string();
	}
	std::string name = basename_from_path(first);

	if ((name == "sh" || name == "bash" || name == "zsh") && cmdline.find(" -c ") != std::string::npos) {
		std::string token;
		while (iss >> token) {
			if (token == "-c") {
				if (iss >> token) {
					// token may contain a quoted command string
					size_t cmd_start = token.find_first_not_of('"');
					if (cmd_start != std::string::npos) {
						token = token.substr(cmd_start);
					}
					size_t slash = token.find('/');
					if (slash != std::string::npos) {
						return basename_from_path(token);
					}
					return token;
				}
				break;
			}
		}
	}
	return name;
}

static bool should_skip_cmdline(const std::string &cmdline) {
	if (cmdline.find("cpuUsage.sh") != std::string::npos) {
		return true;
	}
	if (cmdline.find("/usr/bin/ps") != std::string::npos) {
		return true;
	}
	if (cmdline.find("which ps") != std::string::npos) {
		return true;
	}
	if (cmdline.find("/proc/") != std::string::npos && (cmdline.find("stat") != std::string::npos || cmdline.find("cmdline") != std::string::npos)) {
		return true;
	}
	return false;
}

static bool is_ignored_app(const std::string &name) {
	static const std::vector<std::string> ignored = {
		"sh", "bash", "zsh", "dash", "ps", "sed", "cat", "grep",
		"sleep", "which", "cpuUsage.sh", "fusermount", "umount", "mount",
		"dirname", "ld-linux-x86-64.so.2", "ld-linux.so.2", "plugin_host-3.3",
		"plugin_host-3.8", "crash_handler", "update-desktop-database", "id",
		"sshdig", "udpdump", "sdjournal", "ciscodump", "sshdump", "dpauxmon",
		"wifidump", "randpktdump", "dumpcap", "modprobe", "nfsrahead",
		"qtlauncher", "xdg-open", "klauncher"
	};
	for (const auto &entry : ignored) {
		if (name == entry) {
			return true;
		}
	}
	return false;
}

static bool is_gui_app_name(const std::string &name) {
	if (name.empty()) {
		return false;
	}
	if (is_ignored_app(name)) {
		return false;
	}
	if (name.size() < 4) {
		return false;
	}
	if (name.find(".") != std::string::npos && name.find("AppImage") == std::string::npos) {
		return false;
	}
	if (name == "node" || name == "python" || name == "python3" || name == "java" || name == "javaw") {
		return false;
	}
	return true;
}

static bool setup_proc_connector(int &sock_fd) {
	sock_fd = socket(PF_NETLINK, SOCK_DGRAM, NETLINK_CONNECTOR);
	if (sock_fd < 0) {
		perror("socket");
		return false;
	}

	struct sockaddr_nl sa;
	memset(&sa, 0, sizeof(sa));
	sa.nl_family = AF_NETLINK;
	sa.nl_groups = CN_IDX_PROC;

	if (bind(sock_fd, reinterpret_cast<struct sockaddr *>(&sa), sizeof(sa)) < 0) {
		perror("bind");
		close(sock_fd);
		return false;
	}

	char buf[NLMSG_SPACE(sizeof(struct cn_msg) + sizeof(enum proc_cn_mcast_op))];
	memset(buf, 0, sizeof(buf));
	struct nlmsghdr *nlh = reinterpret_cast<struct nlmsghdr *>(buf);
	struct cn_msg *cn_hdr = reinterpret_cast<struct cn_msg *>(NLMSG_DATA(nlh));
	enum proc_cn_mcast_op *op = reinterpret_cast<enum proc_cn_mcast_op *>(cn_hdr->data);

	nlh->nlmsg_len = NLMSG_LENGTH(sizeof(struct cn_msg) + sizeof(enum proc_cn_mcast_op));
	nlh->nlmsg_type = NLMSG_DONE;
	nlh->nlmsg_flags = 0;
	nlh->nlmsg_seq = 0;
	nlh->nlmsg_pid = getpid();
	cn_hdr->id.idx = CN_IDX_PROC;
	cn_hdr->id.val = CN_VAL_PROC;
	cn_hdr->len = sizeof(enum proc_cn_mcast_op);
	*op = PROC_CN_MCAST_LISTEN;

	if (send(sock_fd, buf, nlh->nlmsg_len, 0) < 0) {
		perror("send");
		close(sock_fd);
		return false;
	}

	return true;
}

int main() {
	int sock_fd;
	if (!setup_proc_connector(sock_fd)) {
		return EXIT_FAILURE;
	}

	std::cout << "Listening for real-time application launches..." << std::endl;
	std::cout << "Run as root if needed." << std::endl;

	while (true) {
		char buffer[4096];
		ssize_t len = recv(sock_fd, buffer, sizeof(buffer), 0);
		if (len <= 0) {
			continue;
		}

		struct nlmsghdr *nlh = reinterpret_cast<struct nlmsghdr *>(buffer);
		while (NLMSG_OK(nlh, len)) {
			struct cn_msg *cn_hdr = reinterpret_cast<struct cn_msg *>(NLMSG_DATA(nlh));
			if (cn_hdr->id.idx == CN_IDX_PROC && cn_hdr->id.val == CN_VAL_PROC) {
				struct proc_event *ev = reinterpret_cast<struct proc_event *>(cn_hdr->data);
				if (ev->what == PROC_EVENT_EXEC) {
					pid_t pid = ev->event_data.exec.process_pid;
					pid_t tgid = ev->event_data.exec.process_tgid;
					std::string cmdline = read_proc_cmdline(pid);
					if (cmdline.empty()) {
						cmdline = "[unknown command]";
					}
					std::string app_name = extract_app_name(cmdline);
					if (app_name.empty()) {
						app_name = cmdline;
					}
						if (should_skip_cmdline(cmdline) || !is_gui_app_name(app_name)) {
							nlh = NLMSG_NEXT(nlh, len);
							continue;
						}
					if (app_name == "ld-linux-x86-64.so.2" || app_name == "ld-linux.so.2") {
						nlh = NLMSG_NEXT(nlh, len);
						continue;
					}
					std::cout << "APP OPENED: " << app_name << std::endl;
				}
			}
			nlh = NLMSG_NEXT(nlh, len);
		}
	}

	close(sock_fd);
	return EXIT_SUCCESS;
}
