// REVERSA sync plugin for x64dbg and x32dbg (Windows).
//
// Connects the debugger to a running REVERSA (Debugger > Start debugger sync) over 127.0.0.1:
//   x64dbg -> REVERSA: the disassembly cursor (REVERSA follows), labels and comments on request
//   REVERSA -> x64dbg: cursor, renames, comments, breakpoints
// The protocol is in src/sync/sync.hpp. Addresses travel as module + RVA, so ASLR does not matter.
//
// Commands in the x64dbg command bar: rvsync [PORT]   connect (default port 47100)
//                                     rvsyncstop      disconnect
//                                     rvpush          send all your labels and comments to REVERSA
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "_plugins.h"  // first: it sets up the types the other SDK headers use
#include "_dbgfunctions.h"
#include "_scriptapi_comment.h"
#include "_scriptapi_label.h"
#include "bridgemain.h"
#include "sync/sync.hpp"

using rv::sync::Message;

namespace {

#ifdef _WIN64
const char* TOOL = "x64dbg";
#else
const char* TOOL = "x32dbg";
#endif

enum MenuEntry { M_CONNECT = 1, M_DISCONNECT, M_PUSH };

int g_handle = 0;
rv::sync::Client g_client;
std::atomic<duint> g_remote_goto{0};  // where REVERSA just moved us: that selection change is not sent back

bool module_of(duint addr, std::string& module, duint& base) {
    char name[MAX_MODULE_SIZE] = {};
    if (!DbgFunctions()->ModNameFromAddr(addr, name, true)) return false;
    base = DbgFunctions()->ModBaseFromAddr(addr);
    module = name;
    return base != 0;
}

void on_message(const Message& m) {
    if (m.type == "hello" || !DbgIsDebugging()) return;
    duint base = m.module.empty() ? 0 : DbgFunctions()->ModBaseFromName(m.module.c_str());
    if (!base) return;  // the module is not loaded in the debuggee
    duint addr = base + duint(m.rva);
    if (m.type == "goto") {
        g_remote_goto = addr;
        GuiDisasmAt(addr, DbgValFromString("cip"));
    } else if (m.type == "name") {
        if (m.text.empty()) DbgClearLabelRange(addr, addr + 1);
        else DbgSetLabelAt(addr, m.text.c_str());
        GuiUpdateAllViews();
    } else if (m.type == "comment") {
        if (m.text.empty()) DbgClearCommentRange(addr, addr + 1);
        else DbgSetCommentAt(addr, m.text.c_str());
        GuiUpdateAllViews();
    } else if (m.type == "breakpoint") {
        char cmd[64];
        std::snprintf(cmd, sizeof cmd, "bp %p", reinterpret_cast<void*>(addr));
        DbgCmdExec(cmd);
        _plugin_logprintf("[REVERSA] breakpoint from REVERSA at %p (%s+0x%llx)\n", reinterpret_cast<void*>(addr),
                          m.module.c_str(), static_cast<unsigned long long>(m.rva));
    }
}

bool connect(uint16_t port, bool quiet) {
    if (g_client.connected()) {
        if (!quiet) _plugin_logputs("[REVERSA] already connected");
        return true;
    }
    g_client.on_message = on_message;
    g_client.on_disconnect = [] { _plugin_logputs("[REVERSA] disconnected"); };
    std::string err;
    if (!g_client.connect("127.0.0.1", port, &err)) {
        if (!quiet) _plugin_logprintf("[REVERSA] %s. In REVERSA open the file and choose Debugger > Start debugger sync.\n", err.c_str());
        return false;
    }
    g_client.send({"hello", "", 0, std::nullopt, TOOL});
    _plugin_logprintf("[REVERSA] connected to REVERSA on port %u\n", unsigned(port));
    return true;
}

// Labels and comments you typed yourself (not the automatic ones from symbols or analysis).
void push_annotations() {
    if (!g_client.connected()) {
        _plugin_logputs("[REVERSA] not connected: use rvsync first");
        return;
    }
    int names = 0, comments = 0;
    BridgeList<Script::Label::LabelInfo> labels;
    if (Script::Label::GetList(&labels))
        for (int i = 0; i < labels.Count(); i++)
            if (labels[i].manual && g_client.send({"name", labels[i].mod, labels[i].rva, std::nullopt, labels[i].text})) names++;
    BridgeList<Script::Comment::CommentInfo> list;
    if (Script::Comment::GetList(&list))
        for (int i = 0; i < list.Count(); i++)
            if (list[i].manual && g_client.send({"comment", list[i].mod, list[i].rva, std::nullopt, list[i].text})) comments++;
    _plugin_logprintf("[REVERSA] sent %d labels and %d comments\n", names, comments);
}

void on_selection(CBTYPE, void* info) {
    auto* sel = static_cast<PLUG_CB_SELCHANGED*>(info);
    if (sel->hWindow != GUI_DISASSEMBLY || !g_client.connected()) return;
    if (g_remote_goto.exchange(0) == sel->VA) return;
    std::string module;
    duint base = 0;
    if (module_of(sel->VA, module, base)) g_client.send({"goto", module, sel->VA - base, std::nullopt, ""});
}

void on_init_debug(CBTYPE, void*) { connect(rv::sync::DEFAULT_PORT, true); }  // REVERSA may already be waiting

void on_menu(CBTYPE, void* info) {
    switch (static_cast<PLUG_CB_MENUENTRY*>(info)->hEntry) {
        case M_CONNECT: connect(rv::sync::DEFAULT_PORT, false); break;
        case M_DISCONNECT: g_client.close(); _plugin_logputs("[REVERSA] disconnected"); break;
        case M_PUSH: push_annotations(); break;
    }
}

bool cmd_sync(int argc, char** argv) {
    unsigned long port = argc > 1 ? std::strtoul(argv[1], nullptr, 0) : rv::sync::DEFAULT_PORT;
    if (port == 0 || port > 65535) {
        _plugin_logputs("[REVERSA] usage: rvsync [PORT]");
        return false;
    }
    return connect(uint16_t(port), false);
}

bool cmd_stop(int, char**) {
    g_client.close();
    _plugin_logputs("[REVERSA] disconnected");
    return true;
}

bool cmd_push(int, char**) {
    push_annotations();
    return true;
}

}  // namespace

extern "C" __declspec(dllexport) bool pluginit(PLUG_INITSTRUCT* init) {
    init->pluginVersion = 1;
    init->sdkVersion = PLUG_SDKVERSION;
    strncpy_s(init->pluginName, "REVERSA sync", _TRUNCATE);
    g_handle = init->pluginHandle;
    _plugin_registercallback(g_handle, CB_SELCHANGED, on_selection);
    _plugin_registercallback(g_handle, CB_INITDEBUG, on_init_debug);
    _plugin_registercallback(g_handle, CB_MENUENTRY, on_menu);
    _plugin_registercommand(g_handle, "rvsync", cmd_sync, false);
    _plugin_registercommand(g_handle, "rvsyncstop", cmd_stop, false);
    _plugin_registercommand(g_handle, "rvpush", cmd_push, true);
    return true;
}

extern "C" __declspec(dllexport) void plugsetup(PLUG_SETUPSTRUCT* setup) {
    _plugin_menuaddentry(setup->hMenu, M_CONNECT, "Connect to REVERSA");
    _plugin_menuaddentry(setup->hMenu, M_DISCONNECT, "Disconnect");
    _plugin_menuaddseparator(setup->hMenu);
    _plugin_menuaddentry(setup->hMenu, M_PUSH, "Send my labels and comments to REVERSA");
}

extern "C" __declspec(dllexport) bool plugstop() {
    _plugin_unregistercallback(g_handle, CB_SELCHANGED);
    _plugin_unregistercallback(g_handle, CB_INITDEBUG);
    _plugin_unregistercallback(g_handle, CB_MENUENTRY);
    _plugin_unregistercommand(g_handle, "rvsync");
    _plugin_unregistercommand(g_handle, "rvsyncstop");
    _plugin_unregistercommand(g_handle, "rvpush");
    g_client.close();
    return true;
}
