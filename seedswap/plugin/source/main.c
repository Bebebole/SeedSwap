// SPDX-License-Identifier: GPL-2.0-only
// SeedSwap's signature patch plugin for kaiHEN: SD:/kaihen/plugins/seedswap-sig.nso.
//
// kaiHEN starts it before HEN's homebrew can run and lists its service as "seedswap-sig" (sigcmd.h). It patches
// FS through RO's private ro:dmnt session (libkaihen's kaihen/patch.h), which needs FS's process handle. From
// kaiHEN 20261201.1 (HEN protocol 14) HEN gives it: a thread of the plugin asks (henGetFilesystemProcess) until
// startup has given HEN the handle, so it works with every entry point. On 20261201 the Seedsow launcher sends
// a copy instead (SIGCMD_GIVE_FS_PROCESS); the first one counts. The patches (sig.h) go in when FS's process
// is there if SeedSwap's choice (SIGCMD_SETTING) is on, and SeedSwap turns them on or off with SIGCMD_SET.
// The plugin never exits: RO restores the patches of a session that closes.
#include <stdio.h>
#include <string.h>
#include <switch.h>
#include <kaihen.h>
#include <kaihen/patch.h>
#include <kaihen/plugin.h>

#include "sig.h"
#include "sigcmd.h"

u32 __nx_applet_type = AppletType_None;
size_t __nx_heap_size = 0x200000;   // a multiple of 2 MiB, or the runtime aborts
void __appInit(void) {}
void __appExit(void) {}

#define FS_PROGRAM 0x0400000000000000ULL
#define MAX_SESSIONS 8
#define MAX_PATCHES 48   // SIG_SITES words and the programs' caves (24 in the known FS)
#define MESSAGE_SIZE 0x100

// Everything below is shared by the service (main thread) and the thread that asks HEN: g_lock guards it.
static Mutex g_lock;
static Service g_ro;
static bool g_ro_open;
static Result g_ro_result;
static Handle g_fs = INVALID_HANDLE;
// where FS's process came from, and how asking HEN for it went
static enum { FS_NONE, FS_FROM_HEN, FS_FROM_LAUNCHER } g_fs_from;
static enum { ASK_RUNNING, ASK_DONE, ASK_OLD_HEN, ASK_NO_THREAD } g_ask;
static Result g_ask_result;   // HEN's last answer
static u32 g_hen_protocol;
static Sig g_sig;
static bool g_located;
static bool g_want;
static Result g_result;
static OuncehenCodePatch g_patches[MAX_PATCHES];
static FsFileSystem g_sd;
static bool g_sd_open;

// ---- RO, for sig.c
static int ro_read(void *ctx, uint64_t address, void *out, size_t size) {
    (void)ctx;
    return (int)ouncehenReadFsCode(&g_ro, g_fs, address, out, size);
}

static int ro_install(void *ctx, uint64_t address, const void *expected, const void *replacement, size_t size,
                      bool staging, int *id) {
    (void)ctx;
    *id = -1;
    int slot = -1;
    for (int i = 0; i < MAX_PATCHES && slot < 0; i++)
        if (!g_patches[i].active) slot = i;
    if (slot < 0) return (int)MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    OuncehenCodePatch *p = &g_patches[slot];
    memset(p, 0, sizeof(*p));
    Result rc = staging ? ouncehenInstallFsStagingPatch(&g_ro, g_fs, address, expected, replacement, size, p)
                        : ouncehenInstallFsCodePatch(&g_ro, g_fs, address, expected, replacement, size, p);
    if (p->active) *id = slot;
    return (int)rc;
}

static int ro_remove(void *ctx, int id) {
    (void)ctx;
    if (id < 0 || id >= MAX_PATCHES) return (int)MAKERESULT(Module_Libnx, LibnxError_BadInput);
    return (int)ouncehenRemoveFsCodePatch(&g_ro, &g_patches[id]);
}

static const SigOps OPS = {NULL, ro_read, ro_install, ro_remove};

// FS's text: its static code mapping that can run. kaiHEN's LayeredFS may have made the last page readable,
// a mapping of its own; it counts too.
static Result find_text(u64 *base, u64 *size) {
    u64 address = 0;
    for (int i = 0; i < 4096; i++) {
        MemoryInfo mi = {0};
        Result rc = ouncehenQueryFsMemory(&g_ro, g_fs, address, &mi);
        if (R_FAILED(rc)) return rc;
        if (mi.type == MemType_CodeStatic && (mi.perm & Perm_X)) {
            u64 n = mi.size;
            MemoryInfo tail = {0};
            if (mi.perm == Perm_X && R_SUCCEEDED(ouncehenQueryFsMemory(&g_ro, g_fs, mi.addr + mi.size, &tail)) &&
                tail.type == MemType_CodeStatic && tail.perm == Perm_Rx && tail.size == 0x1000)
                n += 0x1000;
            *base = mi.addr;
            *size = n;
            return 0;
        }
        if (!mi.size || mi.addr + mi.size <= address) break;
        address = mi.addr + mi.size;
    }
    return MAKERESULT(Module_Libnx, LibnxError_NotFound);
}

// ---- the SD card: the kept choice and the status file
static char *read_sd(const char *path, char *buf, size_t n) {
    char p[FS_MAX_PATH] = {0};
    snprintf(p, sizeof(p), "%s", path);
    FsFile f;
    if (!g_sd_open || R_FAILED(fsFsOpenFile(&g_sd, p, FsOpenMode_Read, &f))) return NULL;
    u64 got = 0;
    Result rc = fsFileRead(&f, 0, buf, n - 1, FsReadOption_None, &got);
    fsFileClose(&f);
    if (R_FAILED(rc)) return NULL;
    buf[got] = 0;
    return buf;
}

static void write_sd(const char *path, const char *text) {
    if (!g_sd_open) return;
    char p[FS_MAX_PATH] = {0};
    snprintf(p, sizeof(p), "%s", path);
    size_t n = strlen(text);
    fsFsCreateFile(&g_sd, p, 0, 0);   // fails when it's there already
    FsFile f;
    if (R_FAILED(fsFsOpenFile(&g_sd, p, FsOpenMode_Write, &f))) return;
    if (R_SUCCEEDED(fsFileSetSize(&f, (s64)n))) fsFileWrite(&f, 0, text, n, FsWriteOption_Flush);
    fsFileClose(&f);
}

static const char *fs_text(void) {
    if (g_fs_from == FS_FROM_HEN) return "from kaiHEN";
    if (g_fs_from == FS_FROM_LAUNCHER) return "from the Seedsow launcher";
    if (g_ask == ASK_RUNNING) return "not yet (kaiHEN is still starting)";
    if (g_ask == ASK_OLD_HEN) return "no (needs kaiHEN 20261201.1 or newer)";
    if (g_ask == ASK_NO_THREAD) return "no (the plugin couldn't start its thread)";
    return "no";
}

static void write_status(void) {
    char t[640];
    snprintf(t, sizeof(t),
             "seedswap-sig %d\nfs process: %s\nhen protocol: %u\nhen answer: 0x%x\nchoice: %s\nfound: 0x%x\n"
             "on: 0x%x\ntext: 0x%lx +0x%lx\ncaves: %d\nro:dmnt: 0x%x\nresult: 0x%x\n%s%s",
             SIGCMD_VERSION, fs_text(), g_hen_protocol, g_ask_result, g_want ? "on" : "off", g_sig.found,
             g_sig.on, (unsigned long)g_sig.base, (unsigned long)g_sig.size, g_sig.ncaves, g_ro_result, g_result,
             g_sig.why[0] ? g_sig.why : "", g_sig.why[0] ? "\n" : "");
    write_sd(SIGCMD_STATUS_FILE, t);
}

// Brings FS to the kept choice, once FS's process is there.
static Result apply(void) {
    if (g_fs == INVALID_HANDLE) return 0;
    if (!g_ro_open) return g_result = g_ro_result;
    if (!g_located) {
        u64 base = 0, size = 0;
        Result rc = find_text(&base, &size);
        if (R_FAILED(rc)) {
            snprintf(g_sig.why, sizeof(g_sig.why), "FS's code wasn't found");
            write_status();
            return g_result = rc;
        }
        sig_locate(&g_sig, &OPS, base, size);   // keeps what it found, and why the rest wasn't
        g_located = true;
    }
    g_result = (Result)sig_set(&g_sig, &OPS, g_want ? SIG_ALL : 0);
    // what wasn't found stays out (the status file says so); without these, games on HOME don't start
    if (!g_result && g_want && (g_sig.on & SIGCMD_NEEDED) != SIGCMD_NEEDED)
        g_result = (Result)(g_sig.result ? g_sig.result : SIG_ERR_NOT_FOUND);
    write_status();
    return g_result;
}

// FS's process, from HEN or the launcher: the first one counts. *kept: the plugin keeps h (else the caller
// closes it). Under g_lock.
static Result take_fs(Handle h, int from, bool *kept) {
    *kept = false;
    u64 program = 0;
    Result rc = svcGetInfo(&program, InfoType_ProgramId, h, 0);
    if (R_SUCCEEDED(rc) && program != FS_PROGRAM) rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    if (R_FAILED(rc) || g_fs != INVALID_HANDLE) return rc;
    g_fs = h;
    g_fs_from = from;
    *kept = true;
    return apply();
}

// ---- FS's process from HEN: kaiHEN 20261201.1 and newer (HEN protocol 14, homebrew command 27)
#define HEN_FS_PROTOCOL 14
#define ASK_FAST_TRIES 300   // every 100 ms for the first 30 s, then every second

// One ask. *old: this HEN doesn't give it (older than protocol 14; the HEN of ouncebrew/kaihen#34 has another
// command 27). Before startup has given HEN the handle it answers NotInitialized, and RO or HEN may not
// answer at all yet.
static Result ask_hen(Handle *out, bool *old) {
    *out = INVALID_HANDLE;
    *old = false;
    Service ldr, hen;
    Result rc = smGetService(&ldr, "ldr:ro");
    if (R_FAILED(rc)) return rc;
    rc = kaihenAttachProcess(&ldr);
    if (R_SUCCEEDED(rc)) rc = kaihenOpenHomebrewSession(&ldr, &hen);
    if (R_SUCCEEDED(rc)) {
        HenStatus st = {0};
        rc = henGetStatus(&hen, &st);
        if (R_SUCCEEDED(rc)) {
            mutexLock(&g_lock);
            g_hen_protocol = st.protocol_version;
            mutexUnlock(&g_lock);
            if (st.protocol_version < HEN_FS_PROTOCOL) *old = true;
            else rc = henGetFilesystemProcess(&hen, out);
            if (rc == KAIHEN_RESULT_UNKNOWN_COMMAND) *old = true;
        }
        serviceClose(&hen);
    }
    serviceClose(&ldr);
    return rc;
}

static void ask_thread(void *arg) {
    (void)arg;
    for (int tries = 0;; tries++) {
        Handle h = INVALID_HANDLE;
        bool old = false;
        Result rc = ask_hen(&h, &old);
        mutexLock(&g_lock);
        g_ask_result = rc;
        if (old) {
            g_ask = g_fs != INVALID_HANDLE ? ASK_DONE : ASK_OLD_HEN;
        } else if (R_SUCCEEDED(rc)) {
            bool kept = false;
            Result taken = take_fs(h, FS_FROM_HEN, &kept);
            if (!kept) {
                svcCloseHandle(h);
                if (g_fs == INVALID_HANDLE) g_ask_result = taken;   // not FS's process
            }
            g_ask = ASK_DONE;
        } else if (g_fs != INVALID_HANDLE) {
            g_ask = ASK_DONE;   // the launcher gave it meanwhile
        }
        bool stop = g_ask != ASK_RUNNING;
        if (stop) write_status();
        mutexUnlock(&g_lock);
        if (stop) return;
        svcSleepThread(tries < ASK_FAST_TRIES ? 100000000LL : 1000000000LL);
    }
}

// SIGCMD_GET_STATUS's answer. Under g_lock.
static SigCmdStatus status_now(void) {
    SigCmdStatus st = {0};
    st.version = SIGCMD_VERSION;
    st.flags = (g_fs != INVALID_HANDLE ? SIGCMD_HAS_FS : 0) | (g_want ? SIGCMD_WANTED : 0) |
               (g_fs == INVALID_HANDLE && g_ask == ASK_OLD_HEN ? SIGCMD_OLD_HEN : 0);
    st.found = g_sig.found;
    st.on = g_sig.on;
    st.result = g_result;
    return st;
}

// ---- the service: HEN's control session (a session for each program that opens the plugin) and those sessions
static Handle g_control = INVALID_HANDLE;
static Handle g_sessions[MAX_SESSIONS];

static void write_reply(void *msg, Result result, const void *data, size_t size, const Handle *copies, u32 ncopies) {
    memset(msg, 0, MESSAGE_SIZE);
    HipcRequest reply = hipcMakeRequestInline(msg,
        .num_data_words = (u32)((0x10 + sizeof(CmifOutHeader) + size + 3) / 4),
        .num_copy_handles = ncopies,
    );
    for (u32 i = 0; i < ncopies; i++) reply.copy_handles[i] = copies[i];
    CmifOutHeader *h = cmifGetAlignedDataStart(reply.data_words, msg);
    h->magic = CMIF_OUT_HEADER_MAGIC;
    h->result = result;
    if (size) memcpy(h + 1, data, size);
}

static Result send_reply(Handle session) {
    s32 index = -1;
    Result rc = svcReplyAndReceive(&index, NULL, 0, session, 0);
    return rc == KERNELRESULT(TimedOut) ? 0 : rc;
}

typedef struct {
    HipcParsedRequest hipc;
    bool valid;
    u32 command;
    const u8 *data;
    size_t size;
} Request;

static Request parse(void *msg) {
    Request r = {0};
    r.hipc = hipcParseRequest(msg);
    const CmifInHeader *h = cmifGetAlignedDataStart(r.hipc.data.data_words, msg);
    const u8 *data = (const u8 *)(h + 1);
    const u8 *end = (const u8 *)(r.hipc.data.data_words + r.hipc.meta.num_data_words);
    r.valid = end <= (const u8 *)msg + MESSAGE_SIZE && data <= end && h->magic == CMIF_IN_HEADER_MAGIC;
    if (r.valid) {
        r.command = h->command_id;
        r.data = data;
        r.size = (size_t)(end - data);
    }
    return r;
}

// closes the handles a request carried, except a kept one
static void close_handles(const Request *r, Handle keep) {
    for (u32 i = 0; i < r->hipc.meta.num_copy_handles; i++)
        if (r->hipc.data.copy_handles[i] != keep) svcCloseHandle(r->hipc.data.copy_handles[i]);
    for (u32 i = 0; i < r->hipc.meta.num_move_handles; i++)
        if (r->hipc.data.move_handles[i] != keep) svcCloseHandle(r->hipc.data.move_handles[i]);
}

static void serve_control(void) {
    void *msg = armGetTls();
    Request r = parse(msg);
    Result rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    Handle client = INVALID_HANDLE;
    if (r.valid && r.hipc.meta.type == CmifCommandType_Request && r.command == HEN_PLUGIN_CONTROL_CREATE_SESSION) {
        rc = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
        for (int i = 0; i < MAX_SESSIONS; i++)
            if (g_sessions[i] == INVALID_HANDLE) {
                rc = svcCreateSession(&g_sessions[i], &client, false, 0);
                break;
            }
    }
    close_handles(&r, INVALID_HANDLE);
    if (R_SUCCEEDED(rc)) write_reply(msg, 0, NULL, 0, &client, 1);
    else write_reply(msg, rc, NULL, 0, NULL, 0);
    send_reply(g_control);
    if (client != INVALID_HANDLE) svcCloseHandle(client);   // HEN has its copy
}

static void close_session(int i) {
    if (g_sessions[i] != INVALID_HANDLE) svcCloseHandle(g_sessions[i]);
    g_sessions[i] = INVALID_HANDLE;
}

static void serve_session(int i) {
    void *msg = armGetTls();
    Request r = parse(msg);
    if (r.hipc.meta.type == CmifCommandType_Close) {
        close_handles(&r, INVALID_HANDLE);
        close_session(i);
        return;
    }
    if (r.valid && r.hipc.meta.type == CmifCommandType_Control && r.command == 3) {   // QueryPointerBufferSize
        close_handles(&r, INVALID_HANDLE);
        const u16 none = 0;
        write_reply(msg, 0, &none, sizeof(none), NULL, 0);
        if (send_reply(g_sessions[i]) == KERNELRESULT(ConnectionClosed)) close_session(i);
        return;
    }
    Result rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
    Handle keep = INVALID_HANDLE;
    SigCmdStatus st = {0};
    size_t out = 0;
    bool request = r.valid && (r.hipc.meta.type == CmifCommandType_Request ||
                               r.hipc.meta.type == CmifCommandType_RequestWithContext);
    mutexLock(&g_lock);
    if (request && r.command == SIGCMD_GET_STATUS) {
        st = status_now();
        out = sizeof(st);
        rc = 0;
    } else if (request && r.command == SIGCMD_SET && r.size >= sizeof(u32)) {
        u32 on;
        memcpy(&on, r.data, sizeof(on));
        g_want = on != 0;
        write_sd(SIGCMD_SETTING, g_want ? "on\n" : "off\n");
        rc = apply();
    } else if (request && r.command == SIGCMD_GIVE_FS_PROCESS && r.hipc.meta.num_copy_handles == 1) {
        bool kept = false;
        rc = take_fs(r.hipc.data.copy_handles[0], FS_FROM_LAUNCHER, &kept);
        if (kept) keep = r.hipc.data.copy_handles[0];
    }
    mutexUnlock(&g_lock);
    close_handles(&r, keep);
    write_reply(msg, rc, out ? &st : NULL, out, NULL, 0);
    if (send_reply(g_sessions[i]) == KERNELRESULT(ConnectionClosed)) close_session(i);
}

static void serve(void) {
    for (;;) {
        Handle hs[1 + MAX_SESSIONS];
        int who[1 + MAX_SESSIONS];
        int n = 0;
        if (g_control != INVALID_HANDLE) {
            hs[n] = g_control;
            who[n++] = -1;
        }
        for (int i = 0; i < MAX_SESSIONS; i++)
            if (g_sessions[i] != INVALID_HANDLE) {
                hs[n] = g_sessions[i];
                who[n++] = i;
            }
        if (!n) {   // nothing left to serve; the patches stay while the plugin runs
            svcSleepThread(INT64_MAX);
            continue;
        }
        s32 index = -1;
        Result rc = svcReplyAndReceive(&index, hs, n, INVALID_HANDLE, UINT64_MAX);
        if (index < 0 || index >= n) {
            if (R_FAILED(rc)) svcSleepThread(10000000);
            continue;
        }
        if (rc == KERNELRESULT(ConnectionClosed)) {
            if (who[index] < 0) g_control = INVALID_HANDLE;   // HEN's end is gone; the runtime owns this one
            else close_session(who[index]);
            continue;
        }
        if (R_FAILED(rc)) continue;
        if (who[index] < 0) serve_control();
        else serve_session(who[index]);
    }
}

int main(void) {
    for (int i = 0; i < MAX_SESSIONS; i++) g_sessions[i] = INVALID_HANDLE;
    Handle ready = INVALID_HANDLE;
    Result rc = pluginRuntimeInitializeWithService(&ready, &g_control);
    if (R_FAILED(rc)) return rc;
    if (R_SUCCEEDED(fsInitialize()) && R_SUCCEEDED(fsOpenSdCardFileSystem(&g_sd))) {
        g_sd_open = true;
        char dir[FS_MAX_PATH] = "/kaihen/config";
        fsFsCreateDirectory(&g_sd, dir);
        char t[16];
        g_want = read_sd(SIGCMD_SETTING, t, sizeof(t)) && !strncmp(t, "on", 2);
    }
    g_ro_result = ouncehenOpenCodePatchService(&g_ro);
    g_ro_open = R_SUCCEEDED(g_ro_result);
    write_status();
    svcSignalEvent(ready);
    // HEN starts after the plugins are ready; the thread asks it for FS's process while this one serves
    static Thread ask;
    rc = threadCreate(&ask, ask_thread, NULL, NULL, 0x4000, 0x2c, -2);
    if (R_SUCCEEDED(rc)) {
        rc = threadStart(&ask);
        if (R_FAILED(rc)) threadClose(&ask);
    }
    if (R_FAILED(rc)) {
        mutexLock(&g_lock);
        g_ask = ASK_NO_THREAD;
        g_ask_result = rc;
        write_status();
        mutexUnlock(&g_lock);
    }
    serve();
    return 0;
}
