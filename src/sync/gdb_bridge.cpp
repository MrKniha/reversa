// `reversa gdb`: GDB with REVERSA sync, written in C++ (GDB's Python API is not used).
//
// The bridge starts GDB on the user's terminal and gives it a second, machine-readable interface
// (GDB/MI) on a pseudo-terminal: `new-ui mi3 /dev/pts/N`. The user keeps the normal GDB console.
// From MI the bridge learns where the program stopped and tells REVERSA (goto); from REVERSA it
// receives breakpoints and sends them to GDB as MI commands. Load bases come from /proc/PID/maps.
#include "sync/sync.hpp"

#include <cstdio>
#include <iostream>

#ifdef __linux__
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#endif

namespace rv::sync {

namespace {

const char* GDB_HELP = R"(usage: reversa gdb [--port N] [--gdb PATH] [GDB ARGUMENTS...]

Starts GDB connected to REVERSA. In REVERSA choose Debugger > Start debugger sync first.
When the program stops in GDB, REVERSA jumps to the same place. "Set breakpoint in
debugger" in REVERSA sets the breakpoint in GDB.

options:
  --port N      REVERSA sync port (default 47100)
  --gdb PATH    GDB program to run (default: gdb)

example:
  reversa gdb ./login
)";

}  // namespace

#ifdef __linux__

namespace {

struct Mapping {
    uint64_t start, end;
    std::string path;
};

std::vector<Mapping> read_maps(int pid) {
    std::vector<Mapping> out;
    std::ifstream f("/proc/" + std::to_string(pid) + "/maps");
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream s(line);
        std::string range, perms, offset, dev, inode, path;
        s >> range >> perms >> offset >> dev >> inode;
        std::getline(s >> std::ws, path);
        size_t dash = range.find('-');
        if (dash == std::string::npos || path.empty() || path[0] != '/') continue;
        out.push_back({std::strtoull(range.c_str(), nullptr, 16), std::strtoull(range.c_str() + dash + 1, nullptr, 16), path});
    }
    return out;
}

// Lowest mapped address of a file = its load base (matches REVERSA's ELF base, the lowest PT_LOAD page).
std::optional<uint64_t> base_of(const std::vector<Mapping>& maps, const std::string& path) {
    std::optional<uint64_t> base;
    for (auto& m : maps)
        if (m.path == path && (!base || m.start < *base)) base = m.start;
    return base;
}

std::string mi_field(const std::string& line, const std::string& key) {  // key="value" -> value
    size_t p = line.find(key + "=\"");
    if (p == std::string::npos) return {};
    p += key.size() + 2;
    size_t e = line.find('"', p);
    return e == std::string::npos ? std::string() : line.substr(p, e - p);
}

std::string exe_path(int pid) {
    char buf[PATH_MAX];
    ssize_t n = readlink(("/proc/" + std::to_string(pid) + "/exe").c_str(), buf, sizeof buf - 1);
    return n > 0 ? std::string(buf, size_t(n)) : std::string();
}

}  // namespace

int gdb_main(const std::vector<std::string>& args) {
    uint16_t port = DEFAULT_PORT;
    std::string gdb = "gdb";
    std::vector<std::string> gdb_args;
    for (size_t i = 0; i < args.size(); i++) {
        const std::string& a = args[i];
        if (gdb_args.empty() && (a == "-h" || a == "--help")) {
            std::cout << GDB_HELP;
            return 0;
        } else if (gdb_args.empty() && (a == "--port" || a == "--gdb") && i + 1 < args.size()) {
            if (a == "--gdb") {
                gdb = args[++i];
                continue;
            }
            char* end = nullptr;
            unsigned long p = std::strtoul(args[++i].c_str(), &end, 10);
            if (*end || p == 0 || p > 65535) {
                std::cerr << "reversa: error: invalid port '" << args[i] << "'\n";
                return 2;
            }
            port = uint16_t(p);
        } else {
            gdb_args.push_back(a);
        }
    }

    Client client;
    std::string err;
    if (!client.connect("127.0.0.1", port, &err)) {
        std::cerr << "reversa: " << err << "\nOpen a file in REVERSA and choose Debugger > Start debugger sync first.\n";
        return 1;
    }
    client.send({"hello", "", 0, std::nullopt, "gdb"});

    // pseudo-terminal for GDB/MI, in raw mode so GDB's output arrives unchanged
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) {
        std::cerr << "reversa: cannot create a pseudo-terminal\n";
        return 1;
    }
    std::string pts = ptsname(master);
    int slave = open(pts.c_str(), O_RDWR | O_NOCTTY);  // kept open: the terminal settings stay while GDB starts
    termios t{};
    if (slave < 0 || tcgetattr(slave, &t) != 0) {
        std::cerr << "reversa: cannot open " << pts << "\n";
        return 1;
    }
    cfmakeraw(&t);
    tcsetattr(slave, TCSANOW, &t);

    std::vector<std::string> argv_s = {gdb, "-ex", "new-ui mi3 " + pts};
    argv_s.insert(argv_s.end(), gdb_args.begin(), gdb_args.end());
    pid_t child = fork();
    if (child < 0) {
        std::cerr << "reversa: fork failed\n";
        return 1;
    }
    if (child == 0) {
        close(master);
        close(slave);
        std::vector<char*> argv;
        for (auto& s : argv_s) argv.push_back(s.data());
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        std::fprintf(stderr, "reversa: cannot start %s: %s\n", gdb.c_str(), std::strerror(errno));
        _exit(127);
    }
    // Ctrl+C belongs to GDB (it interrupts the program); the bridge must survive it.
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);

    std::atomic<int> target_pid{0};
    std::mutex write_lock;
    auto mi = [&](const std::string& cmd) {
        std::lock_guard<std::mutex> g(write_lock);
        std::string line = cmd + "\n";
        if (write(master, line.data(), line.size()) < 0) return;
    };
    client.on_message = [&](const Message& m) {
        if (m.type != "breakpoint") return;  // GDB has no names or comments to sync, and no cursor to move
        std::optional<uint64_t> addr;
        if (int pid = target_pid) {
            auto maps = read_maps(pid);
            std::string path = exe_path(pid);
            if (!m.module.empty() && !same_module(m.module, path)) {
                path.clear();
                for (auto& x : maps)
                    if (same_module(m.module, x.path)) path = x.path;
            }
            if (auto base = base_of(maps, path)) addr = *base + m.rva;
        }
        if (!addr) addr = m.va;  // no running program: GDB uses the static addresses of the file
        if (!addr) return;
        char cmd[64];
        std::snprintf(cmd, sizeof cmd, "-break-insert *0x%llx", static_cast<unsigned long long>(*addr));
        mi(cmd);
    };

    std::thread reader([&] {
        std::string buf;
        char data[4096];
        for (;;) {
            ssize_t n = read(master, data, sizeof data);
            if (n <= 0) break;
            buf.append(data, size_t(n));
            size_t pos;
            while ((pos = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, pos);
                buf.erase(0, pos + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.rfind("=thread-group-started", 0) == 0) {
                    target_pid = std::atoi(mi_field(line, "pid").c_str());
                } else if (line.rfind("=thread-group-exited", 0) == 0) {
                    target_pid = 0;
                } else if (line.rfind("^error", 0) == 0) {
                    std::fprintf(stderr, "[reversa] GDB: %s\n", mi_field(line, "msg").c_str());
                } else if (line.rfind("*stopped", 0) == 0) {
                    size_t f = line.find("frame={");
                    if (f == std::string::npos) continue;
                    uint64_t addr = std::strtoull(mi_field(line.substr(f), "addr").c_str(), nullptr, 16);
                    Message m{"goto", "", 0, std::nullopt, ""};
                    int pid = target_pid;
                    auto maps = pid ? read_maps(pid) : std::vector<Mapping>{};
                    for (auto& x : maps)
                        if (addr >= x.start && addr < x.end) {
                            m.module = module_name(x.path);
                            m.rva = addr - *base_of(maps, x.path);
                        }
                    if (m.module.empty()) m.va = addr;  // remote target or no /proc: send the address as it is
                    client.send(m);
                }
            }
            if (buf.size() > (1 << 20)) buf.clear();
        }
    });

    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    close(slave);  // GDB is gone: reading the master now ends with EIO
    reader.join();
    close(master);
    client.close();
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

#else

int gdb_main(const std::vector<std::string>& args) {
    for (auto& a : args)
        if (a == "-h" || a == "--help") {
            std::cout << GDB_HELP;
            return 0;
        }
    std::cerr << "reversa: `reversa gdb` works on Linux. On Windows use the x64dbg plugin (docs/debugger-sync.md).\n";
    return 1;
}

#endif

}  // namespace rv::sync
