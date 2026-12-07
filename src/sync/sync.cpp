#include "sync/sync.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "core/json.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
constexpr sock_t BAD_SOCK = INVALID_SOCKET;
static void close_sock(sock_t s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
constexpr sock_t BAD_SOCK = -1;
static void close_sock(sock_t s) { ::close(s); }
#endif
#ifndef MSG_NOSIGNAL  // Windows and macOS: no SIGPIPE from send()
#define MSG_NOSIGNAL 0
#endif

namespace rv::sync {

namespace {

constexpr size_t MAX_LINE = 1 << 20;  // longer lines are a broken or hostile peer: drop it

void net_init() {
#ifdef _WIN32
    static bool done = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    (void)done;
#endif
}

std::string last_error() {
#ifdef _WIN32
    return "socket error " + std::to_string(WSAGetLastError());
#else
    return std::strerror(errno);
#endif
}

bool send_all(sock_t s, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        int n = ::send(s, data.data() + off, int(data.size() - off), MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += size_t(n);
    }
    return true;
}

// Appends received bytes and splits complete lines. false = line too long.
bool split_lines(std::string& buf, const char* data, size_t n, std::vector<std::string>& lines) {
    buf.append(data, n);
    size_t pos;
    while ((pos = buf.find('\n')) != std::string::npos) {
        std::string line = buf.substr(0, pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) lines.push_back(std::move(line));
        buf.erase(0, pos + 1);
    }
    return buf.size() <= MAX_LINE;
}

}  // namespace

// ------------------------------------------------------------ messages
std::string encode(const Message& m) {
    Json j = Json::object();
    j.set("type", m.type);
    if (!m.module.empty()) j.set("module", m.module);
    if (m.type != "hello") j.set("rva", m.rva);
    if (m.va) j.set("va", *m.va);
    if (m.type == "hello" || m.type == "name" || m.type == "comment") j.set("text", m.text);
    return j.dump() + "\n";
}

std::optional<Message> decode(const std::string& line) {
    Json j;
    try {
        j = Json::parse(line);
    } catch (const std::exception&) {
        return std::nullopt;
    }
    if (!j.is_object()) return std::nullopt;
    Message m;
    m.type = j.get("type").as_string();
    if (m.type != "hello" && m.type != "goto" && m.type != "name" && m.type != "comment" && m.type != "breakpoint")
        return std::nullopt;
    m.module = j.get("module").as_string();
    if (m.type != "hello") {
        if (!j.get("rva").is_int() || j.get("rva").as_int() < 0) return std::nullopt;
        m.rva = uint64_t(j.get("rva").as_int());
    }
    if (j.get("va").is_int()) m.va = uint64_t(j.get("va").as_int());
    m.text = j.get("text").as_string();
    return m;
}

std::string module_name(const std::string& path) {
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? path : path.substr(p + 1);
}

bool same_module(const std::string& a, const std::string& b) {
    std::string x = module_name(a), y = module_name(b);
    return x.size() == y.size() && std::equal(x.begin(), x.end(), y.begin(), [](unsigned char c, unsigned char d) {
               return std::tolower(c) == std::tolower(d);
           });
}

// ------------------------------------------------------------ server
struct Server::Impl {
    struct Peer {
        sock_t s;
        std::string buf, tool = "?";
    };
    mutable std::mutex lock;
    sock_t listener = BAD_SOCK;
    std::vector<Peer> peers;
    std::vector<Message> inbox;
};

Server::Server() : impl_(std::make_unique<Impl>()) {}
Server::~Server() { stop(); }

bool Server::start(uint16_t port, std::string* error) {
    stop();
    net_init();
    sock_t l = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (l == BAD_SOCK) {
        if (error) *error = last_error();
        return false;
    }
#ifdef _WIN32
    BOOL excl = TRUE;  // no other program may take over the port
    setsockopt(l, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&excl), sizeof excl);
#else
    int yes = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // local only: never reachable from the network
    if (::bind(l, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(l, 8) != 0) {
        if (error) *error = "cannot listen on 127.0.0.1:" + std::to_string(port) + " (" + last_error() + ")";
        close_sock(l);
        return false;
    }
    socklen_t len = sizeof a;
    getsockname(l, reinterpret_cast<sockaddr*>(&a), &len);
    port_ = ntohs(a.sin_port);
    impl_->listener = l;
    running_ = true;
    thread_ = std::thread([this] { loop(); });
    return true;
}

void Server::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
    std::lock_guard<std::mutex> g(impl_->lock);
    for (auto& p : impl_->peers) close_sock(p.s);
    impl_->peers.clear();
    if (impl_->listener != BAD_SOCK) close_sock(impl_->listener);
    impl_->listener = BAD_SOCK;
}

void Server::loop() {
    Message hello{"hello", "", 0, std::nullopt, "reversa"};
    while (running_) {
        fd_set rd;
        FD_ZERO(&rd);
        sock_t top = impl_->listener;
        FD_SET(impl_->listener, &rd);
        {
            std::lock_guard<std::mutex> g(impl_->lock);
            for (auto& p : impl_->peers) {
                FD_SET(p.s, &rd);
                top = std::max(top, p.s);
            }
        }
        timeval tv{0, 100 * 1000};  // wake up regularly to notice stop()
        if (::select(int(top + 1), &rd, nullptr, nullptr, &tv) <= 0) continue;
        std::lock_guard<std::mutex> g(impl_->lock);
        if (FD_ISSET(impl_->listener, &rd)) {
            sock_t c = ::accept(impl_->listener, nullptr, nullptr);
            if (c != BAD_SOCK && impl_->peers.size() < FD_SETSIZE - 1) {
                int one = 1;
                setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
                if (send_all(c, encode(hello))) impl_->peers.push_back({c, {}, "?"});
                else close_sock(c);
            } else if (c != BAD_SOCK) {
                close_sock(c);
            }
        }
        for (size_t i = 0; i < impl_->peers.size();) {
            auto& p = impl_->peers[i];
            bool alive = true;
            if (FD_ISSET(p.s, &rd)) {
                char data[4096];
                int n = ::recv(p.s, data, sizeof data, 0);
                std::vector<std::string> lines;
                alive = n > 0 && split_lines(p.buf, data, size_t(n), lines);
                for (auto& line : lines) {
                    auto m = decode(line);
                    if (!m) continue;
                    if (m->type == "hello") p.tool = m->text.empty() ? "?" : m->text.substr(0, 64);
                    impl_->inbox.push_back(std::move(*m));
                }
            }
            if (alive) {
                i++;
            } else {
                close_sock(p.s);
                impl_->peers.erase(impl_->peers.begin() + long(i));
            }
        }
    }
}

std::vector<std::string> Server::clients() const {
    std::lock_guard<std::mutex> g(impl_->lock);
    std::vector<std::string> out;
    for (auto& p : impl_->peers) out.push_back(p.tool);
    return out;
}

void Server::send(const Message& m) {
    std::string line = encode(m);
    std::lock_guard<std::mutex> g(impl_->lock);
    for (auto& p : impl_->peers) send_all(p.s, line);  // a dead peer is removed by the loop
}

std::vector<Message> Server::take() {
    std::lock_guard<std::mutex> g(impl_->lock);
    return std::exchange(impl_->inbox, {});
}

// ------------------------------------------------------------ client
struct Client::Impl {
    sock_t s = BAD_SOCK;
};

Client::Client() : impl_(std::make_unique<Impl>()) {}
Client::~Client() { close(); }

bool Client::connect(const std::string& host, uint16_t port, std::string* error) {
    close();
    net_init();
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) {
        if (error) *error = "unknown host " + host;
        return false;
    }
    sock_t s = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    bool ok = s != BAD_SOCK && ::connect(s, res->ai_addr, int(res->ai_addrlen)) == 0;
    freeaddrinfo(res);
    if (!ok) {
        if (error) *error = "cannot connect to REVERSA at " + host + ":" + std::to_string(port) + " (" + last_error() + ")";
        if (s != BAD_SOCK) close_sock(s);
        return false;
    }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
    impl_->s = s;
    connected_ = true;
    reader_ = std::thread([this, s] {
        std::string buf;
        char data[4096];
        for (;;) {
            int n = ::recv(s, data, sizeof data, 0);
            std::vector<std::string> lines;
            if (n <= 0 || !split_lines(buf, data, size_t(n), lines)) break;
            for (auto& line : lines)
                if (auto m = decode(line); m && on_message) on_message(*m);
        }
        bool was = connected_.exchange(false);
        if (was && on_disconnect) on_disconnect();
    });
    return true;
}

void Client::close() {
    connected_ = false;
    if (impl_->s != BAD_SOCK) {
#ifdef _WIN32
        shutdown(impl_->s, SD_BOTH);
#else
        shutdown(impl_->s, SHUT_RDWR);
#endif
    }
    if (reader_.joinable()) {
        if (reader_.get_id() == std::this_thread::get_id()) reader_.detach();
        else reader_.join();
    }
    if (impl_->s != BAD_SOCK) close_sock(impl_->s);
    impl_->s = BAD_SOCK;
}

bool Client::send(const Message& m) {
    std::lock_guard<std::mutex> g(send_lock_);
    return connected_ && send_all(impl_->s, encode(m));
}

}  // namespace rv::sync
