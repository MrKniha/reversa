// Debugger sync: protocol, server/client over TCP, and `reversa gdb` with a real GDB (Linux).
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#include "session/session.hpp"
#include "sync/sync.hpp"
#include "test.hpp"

using namespace rv;
using namespace std::chrono_literals;

namespace {

template <class F>
bool wait_for(F cond, std::chrono::milliseconds limit = 5000ms) {
    for (auto end = std::chrono::steady_clock::now() + limit; std::chrono::steady_clock::now() < end;) {
        if (cond()) return true;
        std::this_thread::sleep_for(20ms);
    }
    return cond();
}

}  // namespace

TEST("sync: messages encode and decode") {
    sync::Message m{"name", "Login.exe", 0x1234, 0x401234, "check_password"};
    std::string line = sync::encode(m);
    CHECK(line.back() == '\n');
    auto d = sync::decode(line);
    CHECK(d.has_value());
    CHECK_EQ(d->type, std::string("name"));
    CHECK_EQ(d->module, std::string("Login.exe"));
    CHECK_EQ(d->rva, uint64_t(0x1234));
    CHECK(d->va == std::optional<uint64_t>(0x401234));
    CHECK_EQ(d->text, std::string("check_password"));
    // unknown fields are ignored; unknown types, bad JSON and bad addresses are rejected
    CHECK(sync::decode(R"({"type":"goto","rva":16,"future":true})").has_value());
    CHECK(!sync::decode(R"({"type":"format_disk","rva":16})"));
    CHECK(!sync::decode("not json"));
    CHECK(!sync::decode(R"({"type":"goto","rva":"16"})"));
    CHECK(!sync::decode(R"({"type":"goto","rva":-1})"));
    CHECK(!sync::decode("[1,2]"));
    CHECK(sync::same_module("C:\\Tools\\LOGIN.EXE", "login.exe"));
    CHECK(sync::same_module("/home/a/login_x64.elf", "login_x64.elf"));
    CHECK(!sync::same_module("login.exe", "login.dll"));
}

TEST("sync: server and client exchange messages") {
    sync::Server server;
    std::string err;
    CHECK(server.start(0, &err));
    CHECK(server.port() != 0);
    sync::Client client;
    std::vector<sync::Message> got;
    std::mutex m;
    client.on_message = [&](const sync::Message& msg) {
        std::lock_guard<std::mutex> g(m);
        got.push_back(msg);
    };
    CHECK(client.connect("127.0.0.1", server.port(), &err));
    CHECK(client.send({"hello", "", 0, std::nullopt, "x64dbg"}));
    CHECK(client.send({"goto", "login.exe", 0x1000, std::nullopt, ""}));
    std::vector<sync::Message> in;
    CHECK(wait_for([&] {
        for (auto& x : server.take()) in.push_back(x);
        return in.size() >= 2;
    }));
    CHECK(in.size() == 2 && in[1].type == "goto" && in[1].rva == 0x1000);
    CHECK(server.clients() == std::vector<std::string>{"x64dbg"});
    server.send({"comment", "login.exe", 0x1004, std::nullopt, "compares the key"});
    CHECK(wait_for([&] {
        std::lock_guard<std::mutex> g(m);
        return got.size() >= 2;
    }));
    {
        std::lock_guard<std::mutex> g(m);
        CHECK(got.size() >= 2 && got[0].type == "hello" && got[0].text == "reversa");
        CHECK(got.size() >= 2 && got[1].type == "comment" && got[1].text == "compares the key");
    }
    client.close();
    CHECK(wait_for([&] { return server.clients().empty(); }));
    server.stop();
    CHECK(!server.running());
}

#ifdef __linux__
TEST("sync: reversa gdb follows a real GDB session") {
    if (std::system("gdb --version > /dev/null 2>&1") != 0) {
        std::printf("  (skipped: gdb is not installed)\n");
        return;
    }
    std::string sample = rvtest::sample("login_x64.elf");
    auto s = Session::open(sample);
    s->analyze();
    Addr main = *s->resolve("main");
    sync::Server server;
    CHECK(server.start(0));
    auto out = std::filesystem::temp_directory_path() / ("rvtest-gdb-" + std::to_string(std::rand()) + ".txt");
    // stdin is a pipe, so GDB reads the commands one by one and handles the bridge's MI commands in between
    std::string cmd = "(printf 'break *main\\nrun\\n'; sleep 3; printf 'info breakpoints\\nkill\\nquit\\n') | \"" +
                      std::string(REVERSA_EXE) + "\" gdb --port " + std::to_string(server.port()) + " -q -nx \"" + sample +
                      "\" > \"" + out.string() + "\" 2>&1";
    int rc = -1;
    std::thread gdb([&] { rc = std::system(cmd.c_str()); });
    std::optional<sync::Message> stop;
    bool hello = false;
    wait_for([&] {
        for (auto& m : server.take()) {
            if (m.type == "hello" && m.text == "gdb") hello = true;
            if (m.type == "goto") {
                stop = m;
                server.send({"breakpoint", "login_x64.elf", 0x1200, std::nullopt, ""});
            }
        }
        return stop.has_value();
    }, 15000ms);
    gdb.join();
    std::ifstream f(out);
    std::stringstream text;
    text << f.rdbuf();
    std::filesystem::remove(out);
    CHECK(rc == 0);
    CHECK(hello);
    CHECK(stop.has_value());
    if (stop) {
        CHECK_EQ(stop->module, std::string("login_x64.elf"));
        CHECK_EQ(stop->rva, uint64_t(main - s->binary.base));  // load base 0x400000 matches REVERSA's ELF base
    }
    bool bp = text.str().find("0x0000000000401200") != std::string::npos;  // breakpoint from REVERSA, at base + rva
    CHECK(bp);
    if (!bp || !stop) std::printf("%s\n", text.str().c_str());
}
#endif
