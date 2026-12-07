// Debugger sync: REVERSA and a debugger (x64dbg on Windows, GDB on Linux) follow each other.
//
// Protocol: TCP on 127.0.0.1, one JSON object per line (UTF-8). REVERSA listens; each debugger
// integration connects as a client. Addresses travel as RVAs (offset from the module's load base),
// so they stay valid when the debugger loads the module at another address (ASLR, PIE).
//
//   {"type":"hello","text":"x64dbg"}                                   who is on the other side
//   {"type":"goto","module":"login.exe","rva":4096}                     the other side is now at this address
//   {"type":"name","module":"login.exe","rva":4096,"text":"check"}      rename ("" = remove the name)
//   {"type":"comment","module":"login.exe","rva":4100,"text":"key"}     comment ("" = remove the comment)
//   {"type":"breakpoint","module":"login.exe","rva":4096}               REVERSA -> debugger: set a breakpoint
//
// REVERSA also sends "va" (the static address in the file) so a debugger without a running process
// can still place a breakpoint. Unknown types and fields are ignored, which keeps old and new versions compatible.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace rv::sync {

constexpr uint16_t DEFAULT_PORT = 47100;

struct Message {
    std::string type;    // hello | goto | name | comment | breakpoint
    std::string module;  // file name of the module ("login.exe"); empty = the analysed file
    uint64_t rva = 0;
    std::optional<uint64_t> va;
    std::string text;  // hello: tool name; name: new name; comment: comment text
};

std::string encode(const Message& m);                      // one JSON line, ends with '\n'
std::optional<Message> decode(const std::string& line);    // nullopt for malformed or unknown messages
std::string module_name(const std::string& path);          // "C:\\a\\Login.EXE" -> "Login.EXE"
bool same_module(const std::string& a, const std::string& b);  // file names, case-insensitive

// REVERSA side: accepts any number of debuggers on 127.0.0.1. Thread-safe.
class Server {
public:
    Server();
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool start(uint16_t port = DEFAULT_PORT, std::string* error = nullptr);  // port 0 = any free port
    void stop();
    bool running() const { return running_; }
    uint16_t port() const { return port_; }
    std::vector<std::string> clients() const;  // tool names from "hello" ("?" until it arrives)
    void send(const Message& m);               // to every connected debugger
    std::vector<Message> take();               // messages received since the last call

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    uint16_t port_ = 0;
    void loop();
};

// Debugger side. on_message and on_disconnect run on the reader thread.
class Client {
public:
    Client();
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    bool connect(const std::string& host, uint16_t port, std::string* error = nullptr);
    void close();
    bool connected() const { return connected_; }
    bool send(const Message& m);

    std::function<void(const Message&)> on_message;
    std::function<void()> on_disconnect;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::thread reader_;
    std::atomic<bool> connected_{false};
    std::mutex send_lock_;
};

// `reversa gdb [--port N] [--gdb PATH] [GDB ARGUMENTS...]` (Linux): starts GDB with a sync bridge.
int gdb_main(const std::vector<std::string>& args);

}  // namespace rv::sync
