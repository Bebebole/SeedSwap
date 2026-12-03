// SPDX-License-Identifier: GPL-2.0-only
// SeedSwap platform backend for kaiHEN (libounce). Display: linear RGBA8888
// framebuffer, double buffered. Files: the SD card and the Seedsow account
// save through fsp-srv (HEN's FS proxy root, as mxdump/mxwrite use it).
#include "platform.h"
#include "pkg.h"
#include "vfs_raw.h"
#include "sigcmd.h"
#include "titleinfo.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <switch.h>
#include <kaihen.h>
#include <errno.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <unistd.h>

static uint32_t vle_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static void vle_wr32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static Framebuffer g_fb;
static Canvas g_canvas;
static PadState g_pad;
static FsFileSystem g_sd, g_save;
static bool g_save_open, g_acc_ok;
static char g_err[160];
static uint64_t g_down, g_held, g_repeat_at;

struct PVfsFile { FsFile f; };

static void set_err(const char *what, Result rc) { snprintf(g_err, sizeof(g_err), "%s failed (0x%x)", what, rc); }
const char *pvfs_last_error(void) { return g_err; }

bool plat_init(void) {
    if (R_FAILED(framebufferCreate(&g_fb, nwindowGetDefault(), SCREEN_W, SCREEN_H, PIXEL_FORMAT_RGBA_8888, 2)))
        return false;
    framebufferMakeLinear(&g_fb);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&g_pad);
    Result rc = fsOpenSdCardFileSystem(&g_sd);
    if (R_FAILED(rc)) { set_err("open SD card", rc); return false; }
    g_acc_ok = R_SUCCEEDED(accountInitialize(AccountServiceType_Application));
    timeInitialize();
    return true;
}

static void net_down(void);

void plat_exit(void) {
    net_down();
    save_unmount();
    fsFsClose(&g_sd);
    if (g_acc_ok) accountExit();
    timeExit();
    framebufferClose(&g_fb);
}

static uint64_t map_buttons(uint64_t b) {
    uint64_t o = 0;
    if (b & HidNpadButton_A) o |= BTN_A;
    if (b & HidNpadButton_B) o |= BTN_B;
    if (b & HidNpadButton_X) o |= BTN_X;
    if (b & HidNpadButton_Y) o |= BTN_Y;
    if (b & HidNpadButton_L) o |= BTN_L;
    if (b & HidNpadButton_R) o |= BTN_R;
    if (b & HidNpadButton_ZL) o |= BTN_ZL;
    if (b & HidNpadButton_ZR) o |= BTN_ZR;
    if (b & HidNpadButton_Plus) o |= BTN_PLUS;
    if (b & HidNpadButton_Minus) o |= BTN_MINUS;
    if (b & HidNpadButton_AnyUp) o |= BTN_UP;
    if (b & HidNpadButton_AnyDown) o |= BTN_DOWN;
    if (b & HidNpadButton_AnyLeft) o |= BTN_LEFT;
    if (b & HidNpadButton_AnyRight) o |= BTN_RIGHT;
    return o;
}

static bool g_exit;   // the system asked the app to close (seen once by appletMainLoop)

bool plat_loop(void) {
    if (g_exit || !appletMainLoop()) return false;
    padUpdate(&g_pad);
    g_down = map_buttons(padGetButtonsDown(&g_pad));
    g_held = map_buttons(padGetButtons(&g_pad));
    const uint64_t dirs = BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT;
    uint64_t now = plat_ms();
    if (g_down & dirs) g_repeat_at = now + 380;
    else if ((g_held & dirs) && now >= g_repeat_at) { g_down |= g_held & dirs; g_repeat_at = now + 70; }
    return true;
}

uint64_t plat_buttons_down(void) { return g_down; }
uint64_t plat_buttons_held(void) { return g_held; }
uint64_t plat_ms(void) { return armTicksToNs(armGetSystemTick()) / 1000000ULL; }
void plat_sleep_ms(int ms) { svcSleepThread((s64)ms * 1000000LL); }

struct PlatThread {
    Thread t;
    void (*fn)(void *);
    void *arg;
};
struct PlatSem { Semaphore s; };

static void thread_entry(void *p) {
    PlatThread *t = p;
    t->fn(t->arg);
}

// The writer runs at the main thread's priority, on another core the process may use when there is one (it
// mostly waits on fsp-srv or ncm; the main thread decrypts, hashes and unpacks meanwhile).
PlatThread *plat_thread_start(void (*fn)(void *), void *arg) {
    PlatThread *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->fn = fn;
    t->arg = arg;
    s32 prio = 0x2c;
    if (R_FAILED(svcGetThreadPriority(&prio, CUR_THREAD_HANDLE))) prio = 0x2c;
    u64 mask = 0;
    int here = svcGetCurrentProcessorNumber(), core = -2;
    if (R_SUCCEEDED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)))
        for (int c = 0; c < 4 && core == -2; c++)
            if (c != here && (mask >> c & 1)) core = c;
    if (R_FAILED(threadCreate(&t->t, thread_entry, t, NULL, 0x20000, prio, core)) &&
        (core == -2 || R_FAILED(threadCreate(&t->t, thread_entry, t, NULL, 0x20000, prio, -2)))) {
        free(t);
        return NULL;
    }
    if (R_FAILED(threadStart(&t->t))) {
        threadClose(&t->t);
        free(t);
        return NULL;
    }
    return t;
}

void plat_thread_join(PlatThread *t) {
    if (!t) return;
    threadWaitForExit(&t->t);
    threadClose(&t->t);
    free(t);
}

PlatSem *plat_sem_new(int count) {
    PlatSem *s = malloc(sizeof(*s));
    if (s) semaphoreInit(&s->s, (u64)count);
    return s;
}
void plat_sem_wait(PlatSem *s) { semaphoreWait(&s->s); }
void plat_sem_post(PlatSem *s) { semaphoreSignal(&s->s); }
void plat_sem_free(PlatSem *s) { free(s); }
void plat_keep_awake(bool on) { (void)appletSetAutoSleepDisabled(on); }  // best effort: an error changes nothing

bool plat_poll_stop(void) {
    if (g_exit || !appletMainLoop()) {
        g_exit = true;
        return true;
    }
    padUpdate(&g_pad);
    return (padGetButtonsDown(&g_pad) & HidNpadButton_B) != 0;
}

bool plat_now(char *out, size_t n, bool compact) {
    time_t t = time(NULL);
    if (t < 1600000000) { snprintf(out, n, compact ? "boot%llu" : "time unknown", (unsigned long long)plat_ms()); return false; }
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, n, compact ? "%Y%m%dT%H%M%S" : "%Y-%m-%d %H:%M", &tm);
    return true;
}

Canvas *plat_frame_begin(void) {
    u32 stride = 0;
    g_canvas.px = framebufferBegin(&g_fb, &stride);
    g_canvas.w = SCREEN_W;
    g_canvas.h = SCREEN_H;
    g_canvas.stride = (int)(stride / 4);
    return &g_canvas;
}
void plat_frame_end(void) { framebufferEnd(&g_fb); }

// ---- files
static FsFileSystem *fsys(VfsRoot r) { return r == VFS_SAVE ? (g_save_open ? &g_save : NULL) : &g_sd; }

int pvfs_stat(VfsRoot r, const char *path, bool *is_dir, int64_t *size) {
    FsFileSystem *fs = fsys(r);
    if (!fs) return -1;
    FsDirEntryType type;
    if (R_FAILED(fsFsGetEntryType(fs, path, &type))) return -1;
    if (is_dir) *is_dir = type == FsDirEntryType_Dir;
    if (size) {
        *size = 0;
        if (type == FsDirEntryType_File) {
            FsFile f;
            if (R_SUCCEEDED(fsFsOpenFile(fs, path, FsOpenMode_Read, &f))) {
                s64 s = 0;
                fsFileGetSize(&f, &s);
                *size = s;
                fsFileClose(&f);
            }
        }
    }
    return 0;
}

int pvfs_list(VfsRoot r, const char *dir, VfsEntry **out, int *count) {
    *out = NULL;
    *count = 0;
    FsFileSystem *fs = fsys(r);
    if (!fs) return -1;
    FsDir d;
    Result rc = fsFsOpenDirectory(fs, dir, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &d);
    if (R_FAILED(rc)) { set_err("open directory", rc); return -1; }
    s64 n = 0;
    fsDirGetEntryCount(&d, &n);
    if (n <= 0) { fsDirClose(&d); return 0; }
    FsDirectoryEntry *raw = calloc((size_t)n, sizeof(*raw));
    VfsEntry *e = calloc((size_t)n, sizeof(*e));
    s64 got = 0;
    rc = raw && e ? fsDirRead(&d, &got, (size_t)n, raw) : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    fsDirClose(&d);
    if (R_FAILED(rc)) { free(raw); free(e); set_err("read directory", rc); return -1; }
    for (s64 i = 0; i < got; i++) {
        snprintf(e[i].name, sizeof(e[i].name), "%s", raw[i].name);
        e[i].is_dir = raw[i].type == FsDirEntryType_Dir;
        e[i].size = raw[i].file_size;
    }
    free(raw);
    *out = e;
    *count = (int)got;
    return 0;
}

int pvfs_create(VfsRoot r, const char *path, int64_t size) {
    FsFileSystem *fs = fsys(r);
    Result rc = fs ? fsFsCreateFile(fs, path, size, 0) : MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (R_FAILED(rc)) { set_err("create file", rc); return -1; }
    return 0;
}

PVfsFile *pvfs_open(VfsRoot r, const char *path, bool write) {
    FsFileSystem *fs = fsys(r);
    if (!fs) return NULL;
    PVfsFile *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    Result rc = fsFsOpenFile(fs, path, write ? (FsOpenMode_Read | FsOpenMode_Write | FsOpenMode_Append) : FsOpenMode_Read, &f->f);
    if (R_FAILED(rc)) { set_err("open file", rc); free(f); return NULL; }
    return f;
}

int pvfs_read(PVfsFile *f, int64_t off, void *buf, size_t n, size_t *got) {
    u64 g = 0;
    Result rc = fsFileRead(&f->f, off, buf, n, FsReadOption_None, &g);
    if (got) *got = g;
    if (R_FAILED(rc)) { set_err("read", rc); return -1; }
    return 0;
}

int pvfs_write(PVfsFile *f, int64_t off, const void *buf, size_t n) {
    Result rc = fsFileWrite(&f->f, off, buf, n, FsWriteOption_None);
    if (R_FAILED(rc)) { set_err("write", rc); return -1; }
    return 0;
}

int pvfs_flush(PVfsFile *f) { return R_SUCCEEDED(fsFileFlush(&f->f)) ? 0 : -1; }
int64_t pvfs_size(PVfsFile *f) { s64 s = -1; fsFileGetSize(&f->f, &s); return s; }
void pvfs_close(PVfsFile *f) { if (f) { fsFileClose(&f->f); free(f); } }

int vfs_mkdir(VfsRoot r, const char *path) {
    bool dir = false;
    if (pvfs_stat(r, path, &dir, NULL) == 0) return dir ? 0 : -1;
    FsFileSystem *fs = fsys(r);
    Result rc = fs ? fsFsCreateDirectory(fs, path) : MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (R_FAILED(rc)) { set_err("create directory", rc); return -1; }
    return 0;
}

int pvfs_delete(VfsRoot r, const char *path) {
    FsFileSystem *fs = fsys(r);
    Result rc = fs ? fsFsDeleteFile(fs, path) : MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (R_FAILED(rc)) { set_err("delete file", rc); return -1; }
    return 0;
}

int pvfs_rmtree(VfsRoot r, const char *path) {
    FsFileSystem *fs = fsys(r);
    Result rc = fs ? fsFsDeleteDirectoryRecursively(fs, path) : MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (R_FAILED(rc)) { set_err("delete directory", rc); return -1; }
    return 0;
}

int pvfs_rename(VfsRoot r, const char *from, const char *to) {
    FsFileSystem *fs = fsys(r);
    bool dir = false;
    if (!fs || pvfs_stat(r, from, &dir, NULL) != 0) { snprintf(g_err, sizeof(g_err), "rename: %s missing", from); return -1; }
    Result rc = dir ? fsFsRenameDirectory(fs, from, to) : fsFsRenameFile(fs, from, to);
    if (R_FAILED(rc)) { set_err("rename", rc); return -1; }
    return 0;
}

int64_t vfs_free_space(VfsRoot r) {
    FsFileSystem *fs = fsys(r);
    s64 s = -1;
    if (fs) fsFsGetFreeSpace(fs, "/", &s);
    return s;
}

// ---- account saves of the host title (Seedsow unless save_set_title chose another)
static uint64_t g_title = SEEDSOW_TITLE;

void save_set_title(uint64_t title) {
    if (title != g_title) save_unmount();
    g_title = title ? title : SEEDSOW_TITLE;
}

uint64_t save_title(void) { return g_title; }

int save_list_users(Uid *out, int max) { return save_list_users_of(g_title, out, max); }

int save_list_users_of(uint64_t title, Uid *out, int max) {
    FsSaveDataInfoReader reader;
    if (R_FAILED(fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User))) return -1;
    int n = 0;
    FsSaveDataInfo infos[16];
    s64 total = 0;
    while (R_SUCCEEDED(fsSaveDataInfoReaderRead(&reader, infos, 16, &total)) && total > 0) {
        for (s64 i = 0; i < total && n < max; i++) {
            if (infos[i].application_id != title || infos[i].save_data_type != FsSaveDataType_Account) continue;
            memcpy(out[n++].b, &infos[i].uid, 16);
        }
    }
    fsSaveDataInfoReaderClose(&reader);
    return n;
}

// Second line of defence (model.c and users.c refuse these too): only the play user's save is ever
// mounted; save_find_files only looks whether files exist in another one, read-only. (Which user has the
// exploit save is not asked of the account service: under kaiHEN its preselected and last opened users
// are whoever last started a game.)
static Uid g_allowed;
static bool g_allowed_set;

void save_allow_only(const Uid *uid) {
    g_allowed_set = uid != NULL;
    if (uid) g_allowed = *uid;
}

static bool never_open(const Uid *uid) {
    return !g_allowed_set || memcmp(g_allowed.b, uid->b, 16) != 0;
}

int save_find_files(uint64_t title, const Uid *uid, const char *const *names, int n, char *found, size_t fn) {
    FsSaveDataAttribute attr = {0};
    attr.application_id = title;
    memcpy(&attr.uid, uid->b, 16);
    attr.save_data_type = FsSaveDataType_Account;
    FsFileSystem fs;
    Result rc = fsOpenReadOnlySaveDataFileSystem(&fs, FsSaveDataSpaceId_User, &attr);
    if (R_FAILED(rc)) { set_err("open save (read-only check)", rc); return -1; }
    int hit = 0;
    for (int i = 0; i < n && !hit; i++) {
        char path[96];
        FsDirEntryType type;
        snprintf(path, sizeof(path), "/%s", names[i]);
        if (R_SUCCEEDED(fsFsGetEntryType(&fs, path, &type)) && type == FsDirEntryType_File) {
            hit = 1;
            if (found) snprintf(found, fn, "%s", names[i]);
        }
    }
    fsFsClose(&fs);
    return hit;
}

typedef struct {
    FsFileSystem *fs;
    size_t max;
    SaveFileCheck check;
    void *ctx;
    char *found;
    size_t fn;
    int files;
} SaveWalk;

static int walk_save(SaveWalk *w, const char *dir, int depth) {
    FsDir d;
    if (R_FAILED(fsFsOpenDirectory(w->fs, dir, FsDirOpenMode_ReadDirs | FsDirOpenMode_ReadFiles, &d))) return 0;
    FsDirectoryEntry e[8];
    s64 n = 0;
    int hit = 0;
    while (!hit && w->files < 256 && R_SUCCEEDED(fsDirRead(&d, &n, 8, e)) && n > 0) {
        for (s64 i = 0; i < n && !hit && w->files < 256; i++) {
            char path[FS_MAX_PATH];
            snprintf(path, sizeof(path), "%s%s%s", dir, dir[0] && dir[strlen(dir) - 1] == '/' ? "" : "/", e[i].name);
            if (e[i].type == FsDirEntryType_Dir) {
                if (depth > 0) hit = walk_save(w, path, depth - 1);
                continue;
            }
            w->files++;
            if (e[i].file_size <= 0 || (size_t)e[i].file_size > w->max) continue;
            FsFile f;
            if (R_FAILED(fsFsOpenFile(w->fs, path, FsOpenMode_Read, &f))) continue;
            uint8_t *buf = malloc((size_t)e[i].file_size);
            u64 got = 0;
            if (buf && R_SUCCEEDED(fsFileRead(&f, 0, buf, (u64)e[i].file_size, FsReadOption_None, &got)) &&
                got == (u64)e[i].file_size && w->check(path, buf, (size_t)got, w->ctx)) {
                hit = 1;
                if (w->found) snprintf(w->found, w->fn, "%s", path);
            }
            free(buf);
            fsFileClose(&f);
        }
    }
    fsDirClose(&d);
    return hit;
}

int save_check_files(uint64_t title, const Uid *uid, const char *dir, int depth, size_t max_bytes, SaveFileCheck check,
                     void *ctx, char *found, size_t fn) {
    FsSaveDataAttribute attr = {0};
    attr.application_id = title;
    memcpy(&attr.uid, uid->b, 16);
    attr.save_data_type = FsSaveDataType_Account;
    FsFileSystem fs;
    Result rc = fsOpenReadOnlySaveDataFileSystem(&fs, FsSaveDataSpaceId_User, &attr);
    if (R_FAILED(rc)) { set_err("open save (read-only check)", rc); return -1; }
    SaveWalk w = {&fs, max_bytes, check, ctx, found, fn, 0};
    int hit = walk_save(&w, dir, depth);
    fsFsClose(&fs);
    return hit;
}

int save_mount(const Uid *uid, bool write) {
    save_unmount();
    if (never_open(uid)) { snprintf(g_err, sizeof(g_err), "refused: not the play user's save"); return -1; }
    FsSaveDataAttribute attr = {0};
    attr.application_id = g_title;
    memcpy(&attr.uid, uid->b, 16);
    attr.save_data_type = FsSaveDataType_Account;
    Result rc = write ? fsOpenSaveDataFileSystem(&g_save, FsSaveDataSpaceId_User, &attr)
                      : fsOpenReadOnlySaveDataFileSystem(&g_save, FsSaveDataSpaceId_User, &attr);
    if (R_FAILED(rc)) { set_err(write ? "open save (write)" : "open save", rc); return -1; }
    g_save_open = true;
    return 0;
}

int save_commit(void) {
    if (!g_save_open) return -1;
    Result rc = fsFsCommit(&g_save);
    if (R_FAILED(rc)) { set_err("commit save", rc); return -1; }
    return 0;
}

void save_unmount(void) {
    if (g_save_open) fsFsClose(&g_save);
    g_save_open = false;
}

// the save data ID of the allowed user's account save for the title (0: none)
static u64 save_id_of(const Uid *uid) {
    FsSaveDataInfoReader reader;
    if (R_FAILED(fsOpenSaveDataInfoReader(&reader, FsSaveDataSpaceId_User))) return 0;
    u64 id = 0;
    FsSaveDataInfo infos[16];
    s64 total = 0;
    while (!id && R_SUCCEEDED(fsSaveDataInfoReaderRead(&reader, infos, 16, &total)) && total > 0) {
        for (s64 i = 0; i < total; i++)
            if (infos[i].application_id == g_title && infos[i].save_data_type == FsSaveDataType_Account &&
                !memcmp(&infos[i].uid, uid->b, 16)) {
                id = infos[i].save_data_id;
                break;
            }
    }
    fsSaveDataInfoReaderClose(&reader);
    return id;
}

int save_get_size(const Uid *uid, int64_t *data, int64_t *journal) {
    if (never_open(uid)) { snprintf(g_err, sizeof(g_err), "refused: not the play user's save"); return -1; }
    u64 id = save_id_of(uid);
    if (!id) { snprintf(g_err, sizeof(g_err), "the play user has no save for this host"); return -1; }
    FsSaveDataExtraData extra;
    memset(&extra, 0, sizeof(extra));
    Result rc = fsReadSaveDataFileSystemExtraDataBySaveDataSpaceId(&extra, sizeof(extra), FsSaveDataSpaceId_User, id);
    if (R_FAILED(rc)) { set_err("read the save's size", rc); return -1; }
    *data = extra.data_size;
    *journal = extra.journal_size;
    return 0;
}

int save_extend(const Uid *uid, int64_t data, int64_t journal) {
    if (never_open(uid)) { snprintf(g_err, sizeof(g_err), "refused: not the play user's save"); return -1; }
    if (g_save_open) { snprintf(g_err, sizeof(g_err), "the save is open"); return -1; }
    int64_t now_d = 0, now_j = 0;
    if (save_get_size(uid, &now_d, &now_j) != 0) return -1;
    if (data < now_d || journal < now_j || (data | journal) & 0xFFFFF) {
        snprintf(g_err, sizeof(g_err), "refused: %lld + %lld is not a growth of %lld + %lld", (long long)data,
                 (long long)journal, (long long)now_d, (long long)now_j);
        return -1;
    }
    u64 id = save_id_of(uid);
    Result rc = fsExtendSaveDataFileSystem(FsSaveDataSpaceId_User, id, data, journal);
    if (R_FAILED(rc)) { set_err("ExtendSaveData", rc); return -1; }
    return 0;
}

int user_list_all(Uid *out, int max) {
    if (!g_acc_ok || max <= 0) return -1;
    AccountUid *au = calloc((size_t)max, sizeof(*au));
    s32 total = 0;
    if (!au || R_FAILED(accountListAllUsers(au, max, &total))) { free(au); return -1; }
    for (s32 i = 0; i < total && i < max; i++) memcpy(out[i].b, &au[i], 16);
    free(au);
    return total < max ? total : max;
}

bool user_name(const Uid *uid, char *out, size_t n) {
    if (!g_acc_ok) return false;
    AccountUid au;
    memcpy(&au, uid->b, 16);
    AccountProfile prof;
    if (R_FAILED(accountGetProfile(&prof, au))) return false;
    AccountProfileBase base;
    bool ok = R_SUCCEEDED(accountProfileGet(&prof, NULL, &base));
    accountProfileClose(&prof);
    if (ok) snprintf(out, n, "%s", base.nickname);
    return ok && out[0];
}

// Names for the games whose control data gave none, from ns's title list (20.0+), as KaiDump does. The buffer is
// ns's transfer memory: if ns does not answer in time it is left alone, not freed. Not asked again once it failed.
static void apps_titles(AppEntry *out, int n) {
    static bool broken;
    int idx[256], k = 0;
    u64 ids[256];
    for (int i = 0; i < n && k < 256; i++)
        if (!out[i].name[0]) {
            idx[k] = i;
            ids[k++] = out[i].id;
        }
    if (!k || broken || hosversionBefore(20, 0, 0)) return;
    size_t entries = (size_t)k * sizeof(NacpLanguageEntry);
    size_t size = (entries + (size_t)k * sizeof(u64) + sizeof(NsApplicationControlData) + 0xfff) & ~(size_t)0xfff;
    void *buf = aligned_alloc(0x1000, size);
    if (!buf) return;
    memset(buf, 0, size);
    AsyncValue v;
    memset(&v, 0, sizeof(v));
    Result rc = nsListApplicationTitle2(&v, NsApplicationControlSource_Storage, ids, k, buf, size);
    if (R_FAILED(rc)) {
        app_log("apps: no title list (0x%x)", (unsigned)rc);
        broken = true;
        free(buf);
        return;
    }
    rc = asyncValueWait(&v, 10000000000ull);
    if (R_FAILED(rc)) {
        app_log("apps: the title list did not come (0x%x)", (unsigned)rc);
        broken = true;
        asyncValueClose(&v);
        return;
    }
    u64 got = 0;
    s32 at = -1;
    if (R_SUCCEEDED(asyncValueGetSize(&v, &got)) && got >= entries && R_SUCCEEDED(asyncValueGet(&v, &at, sizeof(at))) &&
        at >= 0 && (size_t)at <= size && entries <= size - (size_t)at) {
        const NacpLanguageEntry *e = (const NacpLanguageEntry *)((const u8 *)buf + at);
        int named = 0;
        for (int i = 0; i < k; i++) {
            AppEntry *a = &out[idx[i]];
            snprintf(a->name, sizeof(a->name), "%.*s", (int)sizeof(e[i].name), e[i].name);
            for (char *c = a->name; *c; c++)
                if ((unsigned char)*c < 0x20) *c = ' ';
            named += a->name[0] != 0;
        }
        app_log("apps: %d of %d names from the title list", named, k);
    }
    if (serviceIsActive(&v.s)) asyncValueClose(&v);
    free(buf);
}

// Control data is the NACP (0x4000) and the icon. A Switch 2 game's icon can be larger than the 0x20000 that
// NsApplicationControlData has room for, and a buffer too small for it fails the whole request (no name either),
// so the buffer has room for a much larger one.
#define APPS_CONTROL_SIZE (sizeof(NacpStruct) + 0x100000)
#define HEN_GET_SERVICE_MANAGER 19

static Result hen_open(Service *hen);

// ns:am2 through HEN's FS-identity service manager, for a program whose own ns session refuses control data.
static Result apps_ns_via_hen(void) {
    Service hen;
    Result rc = hen_open(&hen);
    if (R_FAILED(rc)) return rc;
    Handle sm_handle = INVALID_HANDLE;
    rc = serviceDispatch(&hen, HEN_GET_SERVICE_MANAGER, .out_handle_attrs = {SfOutHandleAttr_HipcCopy},
                         .out_handles = &sm_handle);
    serviceClose(&hen);
    if (R_FAILED(rc)) return rc;
    // a borrowed session: no Initialize or Close is sent on it, only GetServiceHandle (1)
    Service sm;
    serviceCreate(&sm, sm_handle);
    SmServiceName sn = smEncodeName("ns:am2");
    u64 name;
    memcpy(&name, sn.name, sizeof(name));
    Handle ns = INVALID_HANDLE;
    rc = serviceDispatchIn(&sm, 1, name, .out_handle_attrs = {SfOutHandleAttr_HipcMove}, .out_handles = &ns);
    svcCloseHandle(sm_handle);
    if (R_FAILED(rc)) return rc;
    smAddOverrideHandle(smEncodeName("ns:am2"), ns);
    return nsInitialize();
}

// One game's control data: GetApplicationControlData2 (newer systems), then the older command, from the
// storage, the cache and the storage only.
static Result apps_control(u64 id, void *buf, u64 *size) {
    static const NsApplicationControlSource sources[] = {NsApplicationControlSource_Storage,
                                                         NsApplicationControlSource_CacheOnly,
                                                         NsApplicationControlSource_StorageOnly};
    Result first = 0;
    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
        u32 unk = 0;
        *size = 0;
        Result rc = nsGetApplicationControlData2(sources[i], id, buf, APPS_CONTROL_SIZE, 0, 0, size, &unk);
        if (R_SUCCEEDED(rc) && *size >= sizeof(NacpStruct)) return 0;
        if (!first) first = R_FAILED(rc) ? rc : 1;
        rc = nsGetApplicationControlData(sources[i], id, buf, APPS_CONTROL_SIZE, size);
        if (R_SUCCEEDED(rc) && *size >= sizeof(NacpStruct)) return 0;
    }
    return first;
}

int apps_list(AppEntry *out, int max) {
    static bool via_hen;
    if (R_FAILED(nsInitialize())) {
        if (R_FAILED(apps_ns_via_hen())) return -1;
        via_hen = true;
        app_log("apps: ns through HEN's service manager");
    }
    NsApplicationControlData *cd = malloc(APPS_CONTROL_SIZE);
    NsApplicationRecord recs[32];
    int n = 0, named = 0;
    Result last_rc = 0;
    for (s32 offset = 0; cd && n < max;) {
        s32 got = 0;
        if (R_FAILED(nsListApplicationRecord(recs, 32, offset, &got)) || got <= 0) break;
        for (s32 i = 0; i < got && n < max; i++) {
            AppEntry *e = &out[n++];
            e->id = recs[i].application_id;
            e->name[0] = 0;
            e->platform = -1;
            NsApplicationDeliveryInfo di;   // its platform: Switch 1 (0) or Switch 2
            s32 total = 0;
            memset(&di, 0, sizeof(di));
            if (R_SUCCEEDED(nsGetApplicationDeliveryInfo(&di, 1, e->id, 0, &total)) && total >= 1)
                e->platform = di.data.platform;
            u64 size = 0;
            Result rc = apps_control(e->id, cd, &size);
            if (R_FAILED(rc) && !via_hen) {
                // this program's own ns session may refuse control data: HEN's, once, for the rest of the list
                nsExit();
                Result hr = apps_ns_via_hen();
                if (R_FAILED(hr)) nsInitialize();
                via_hen = true;
                app_log("apps: control data refused (0x%x); ns through HEN's service manager: 0x%x", (unsigned)rc,
                        (unsigned)hr);
                if (R_SUCCEEDED(hr)) rc = apps_control(e->id, cd, &size);
            }
            if (R_SUCCEEDED(rc))
                pkg_nacp_names((const uint8_t *)&cd->nacp, size < sizeof(cd->nacp) ? (size_t)size : sizeof(cd->nacp),
                               e->name, sizeof(e->name), NULL, 0);
            else
                last_rc = rc;
            named += e->name[0] != 0;
        }
        offset += got;
        if (got < 32) break;
    }
    free(cd);
    app_log("apps: %d of %d names from control data", named, n);
    if (named < n && last_rc) app_log("apps: control data failed for %d game(s), last 0x%x", n - named, (unsigned)last_rc);
    apps_titles(out, n);
    nsExit();
    return n;
}

// ---- Nintendo's compatibility patcher, from the console's own system
// kaiHEN gives every libounce program a clone of Loader's fsp-ldr root: as the program's "fsp-ldr"
// override, and through HEN's command 23 (GetLoaderRoot). Its command 0, OpenCodeFileSystem, opens a
// program's code the way Loader does when it starts that program; kaiHEN reads game policies the
// same way (common/policy_package.cpp). Nothing is written.
#define CMPTLDR_PROGRAM 0x0400000000000052ULL
#define HEN_GET_LOADER_ROOT 23
#define PATCHER_MAX (16u << 20)

static Result open_loader_root(Service *out, bool *owned) {
    *owned = false;
    Handle h = smGetServiceOverride(smEncodeName("fsp-ldr"));
    if (h != INVALID_HANDLE) {
        serviceCreate(out, h);
        out->own_handle = 0;   // the override belongs to hbloader's setup: never close it
        return 0;
    }
    Service ro, hen;
    Result rc = kaihenGetRoSession(&ro);
    if (R_SUCCEEDED(rc)) rc = kaihenOpenHomebrewSession(&ro, &hen);
    if (R_FAILED(rc)) return rc;
    h = INVALID_HANDLE;
    rc = serviceDispatch(&hen, HEN_GET_LOADER_ROOT,
        .out_handle_attrs = {SfOutHandleAttr_HipcCopy},
        .out_handles = &h);
    serviceClose(&hen);
    if (R_FAILED(rc)) return rc;
    serviceCreate(out, h);
    *owned = true;
    return 0;
}

// HEN's homebrew commands (libkaihen's protocol.h): 0 GetStatus (its protocol version), 24 GetLayeredFsStatus
// (phase 10 is Ready), 22 OpenPlugin, and 27 SetSignaturePatches / 28 GetSignaturePatches, which only the HEN
// of ouncebrew/kaihen#34 has (in kaiHEN 20261201.1, protocol 14, 27 is GetFilesystemProcess, which SeedSwap
// hands its plugin; SeedSwap sends 27 as SetSignaturePatches only where 28 answers). From 20261201 an unknown command answers sf's
// UnknownCommandId (0x1ba0a), before it libnx's BadInput; 20261201 has romfs.bin in parts, romfs.replace and
// exefs/main.npdm (level 3) but no signature patches. 20261128's HEN (213444 bytes) is the one build with
// LayeredFS that leaves Switch 1 games out.
#define HEN_GET_STATUS 0
#define HEN_OPEN_PLUGIN 22
#define HEN_GET_LAYEREDFS_STATUS 24
#define HEN_SET_SIGNATURE_PATCHES 27
#define HEN_GET_FILESYSTEM_PROCESS 27
#define HEN_GET_SIGNATURE_PATCHES 28
#define HEN_UNKNOWN_COMMAND 0x1ba0a

static Result hen_open(Service *hen) {
    Service ro;
    Result rc = kaihenGetRoSession(&ro);
    if (R_SUCCEEDED(rc)) rc = kaihenOpenHomebrewSession(&ro, hen);
    return rc;
}

// asked once a run: what HEN answers doesn't change while it runs
static int g_level = -2;
static bool g_hen_patches;

int plat_layeredfs(void) {
    if (g_level != -2) return g_level;
    Service hen;
    struct { u32 phase; Result result; u64 detail; } st = {0};
    u32 on = 0;
    if (R_FAILED(hen_open(&hen))) return -1;
    Result rc = serviceDispatchOut(&hen, HEN_GET_LAYEREDFS_STATUS, st);
    Result sig = serviceDispatchOut(&hen, HEN_GET_SIGNATURE_PATCHES, on);
    serviceClose(&hen);
    if (R_FAILED(rc)) return g_level = -1;
    g_hen_patches = R_SUCCEEDED(sig);
    if (st.phase != 10) return g_level = 0;
    if (g_hen_patches || sig == HEN_UNKNOWN_COMMAND) return g_level = 3;
    bool dir = false;
    int64_t size = -1;
    return g_level = vfs_stat(VFS_SD, "/kaihen/bin/hen/main", &dir, &size) == 0 && size == 213444 ? 1 : 2;
}

// SeedSwap's plugin (sigcmd.h), through HEN; false when HEN doesn't list it
static bool plugin_open(Service *out) {
    Service hen;
    if (R_FAILED(hen_open(&hen))) return false;
    struct { char name[64]; } in = {{0}};
    snprintf(in.name, sizeof(in.name), "%s", SIGCMD_PLUGIN_NAME);
    Handle h = INVALID_HANDLE;
    Result rc = serviceDispatchIn(&hen, HEN_OPEN_PLUGIN, in,
        .out_handle_attrs = {SfOutHandleAttr_HipcCopy},
        .out_handles = &h);
    serviceClose(&hen);
    if (R_FAILED(rc)) return false;
    serviceCreate(out, h);
    return true;
}

static bool plugin_status(SigCmdStatus *st) {
    Service p;
    if (!plugin_open(&p)) return false;
    Result rc = serviceDispatchOut(&p, SIGCMD_GET_STATUS, *st);
    serviceClose(&p);
    return R_SUCCEEDED(rc) && st->version >= 1;
}

// FS's process from HEN, handed to the plugin: it can't ask HEN itself (sigcmd.h). Once a run.
static void plugin_give_fs(void) {
    static bool tried;
    if (tried || plat_hen_protocol() < 14) return;
    tried = true;
    Service hen, p;
    Handle fs = INVALID_HANDLE;
    Result rc = hen_open(&hen);
    if (R_SUCCEEDED(rc)) {
        rc = serviceDispatch(&hen, HEN_GET_FILESYSTEM_PROCESS,
            .out_handle_attrs = {SfOutHandleAttr_HipcCopy},
            .out_handles = &fs);
        serviceClose(&hen);
    }
    if (R_SUCCEEDED(rc) && !plugin_open(&p)) rc = MAKERESULT(Module_Libnx, LibnxError_NotFound);
    if (R_SUCCEEDED(rc)) {
        rc = serviceDispatch(&p, SIGCMD_GIVE_FS_PROCESS, .in_num_handles = 1, .in_handles = {fs});
        serviceClose(&p);
    }
    if (fs != INVALID_HANDLE) svcCloseHandle(fs);
    if (R_FAILED(rc)) app_log("ERROR signature plugin: FS's process not handed over: 0x%x", rc);
    else app_log("signature plugin: FS's process handed over");
}

SigSource plat_signature_source(void) {
    plat_layeredfs();
    if (g_hen_patches) return SIGSRC_HEN;
    SigCmdStatus st = {0};
    if (!plugin_status(&st)) return SIGSRC_NONE;
    if (st.version < SIGCMD_VERSION) return SIGSRC_PLUGIN_OUTDATED;
    if (!(st.flags & SIGCMD_HAS_FS)) {
        plugin_give_fs();
        if (!plugin_status(&st)) return SIGSRC_NONE;
    }
    if (st.flags & SIGCMD_HAS_FS) return SIGSRC_PLUGIN;
    return plat_hen_protocol() < 14 ? SIGSRC_PLUGIN_OLD_HEN : SIGSRC_PLUGIN_NO_FS;
}

int plat_hen_protocol(void) {
    static int protocol = -2;
    if (protocol != -2) return protocol;
    Service hen;
    struct { u64 process_id; u32 protocol_version; Result initialization_result; } st = {0};
    if (R_FAILED(hen_open(&hen))) return protocol = -1;
    Result rc = serviceDispatchOut(&hen, HEN_GET_STATUS, st);
    serviceClose(&hen);
    return protocol = R_FAILED(rc) ? -1 : (int)st.protocol_version;
}

int plat_signature_patches(void) {
    plat_layeredfs();
    if (g_hen_patches) {
        Service hen;
        u32 on = 0;
        if (R_FAILED(hen_open(&hen))) return -1;
        Result rc = serviceDispatchOut(&hen, HEN_GET_SIGNATURE_PATCHES, on);
        serviceClose(&hen);
        return R_FAILED(rc) ? -1 : on != 0;
    }
    SigCmdStatus st = {0};
    if (!plugin_status(&st) || !(st.flags & SIGCMD_HAS_FS)) return -1;
    return (st.on & SIGCMD_NEEDED) == SIGCMD_NEEDED;
}

int plat_signature_patches_set(bool on) {
    plat_layeredfs();
    const u32 value = on ? 1 : 0;
    Service s;
    Result rc;
    if (g_hen_patches) {
        rc = hen_open(&s);
        if (R_FAILED(rc)) return (int)rc;
        rc = serviceDispatchIn(&s, HEN_SET_SIGNATURE_PATCHES, value);
    } else {
        if (!plugin_open(&s)) return 0xf601;
        rc = serviceDispatchIn(&s, SIGCMD_SET, value);
    }
    serviceClose(&s);
    return (int)rc;
}

// the plugin, built into the NRO (sigplugin.S)
extern const uint8_t seedswap_sig_nso[];
extern const uint8_t seedswap_sig_nso_end[];

int plat_signature_plugin_install(void) {
    size_t n = (size_t)(seedswap_sig_nso_end - seedswap_sig_nso);
    VfsFile *f = vfs_open(VFS_SD, SIGCMD_PLUGIN_FILE, false);
    if (f) {   // the same build already: nothing to do
        bool same = vfs_size(f) == (int64_t)n;
        uint8_t *have = same ? malloc(n) : NULL;
        size_t got = 0;
        same = have && vfs_read(f, 0, have, n, &got) == 0 && got == n && !memcmp(have, seedswap_sig_nso, n);
        free(have);
        vfs_close(f);
        if (same) return 0;
    }
    mkdirs(VFS_SD, "/kaihen/plugins");
    if (vfs_stat(VFS_SD, SIGCMD_PLUGIN_FILE, NULL, NULL) == 0) vfs_delete(VFS_SD, SIGCMD_PLUGIN_FILE);
    f = vfs_create(VFS_SD, SIGCMD_PLUGIN_FILE, (int64_t)n) == 0 ? vfs_open(VFS_SD, SIGCMD_PLUGIN_FILE, true) : NULL;
    bool ok = f && vfs_write(f, 0, seedswap_sig_nso, n) == 0 && vfs_flush(f) == 0;
    if (f) vfs_close(f);
    return ok ? 1 : -1;
}

// FS's OpenCodeFileSystem as Loader calls it: the program's code verification data comes back with its code
// files. The game can be on the SD card, in the console's memory or on a game card, and a 04 program is
// Switch 2 content (attributes 1) unless it was installed from a Switch 1 format dump.
int plat_read_program_policy(uint64_t program, uint8_t **npdm, size_t *n, uint8_t info[0x1a4]) {
    static const u8 STORAGES[] = {NcmStorageId_SdCard, NcmStorageId_BuiltInUser, NcmStorageId_GameCard};
    *npdm = NULL;
    *n = 0;
    Service ldr;
    bool owned = false;
    if (R_FAILED(open_loader_root(&ldr, &owned))) return -1;
    int found = -1;
    for (int a = program >> 56 == 0x04 ? 1 : 0; a >= 0 && found; a--)
        for (size_t s = 0; s < sizeof(STORAGES) && found; s++) {
            const struct {
                u8 attributes;
                u8 storage_id;
                u64 program_id;
            } in = {(u8)a, STORAGES[s], program};
            static u8 code_info[0x1a4];
            FsFileSystem code;
            FsFile f;
            s64 size = 0;
            u64 got = 0;
            memset(&code, 0, sizeof(code));
            memset(code_info, 0, sizeof(code_info));
            if (R_FAILED(serviceDispatchIn(&ldr, 0, in,
                    .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
                    .buffers = {{code_info, sizeof(code_info)}},
                    .out_num_objects = 1,
                    .out_objects = &code.s)))
                continue;
            if (R_SUCCEEDED(fsFsOpenFile(&code, "/main.npdm", FsOpenMode_Read, &f))) {
                uint8_t *d = NULL;
                if (R_SUCCEEDED(fsFileGetSize(&f, &size)) && size > 0 && size <= 0x10000 && (d = malloc((size_t)size)) &&
                    R_SUCCEEDED(fsFileRead(&f, 0, d, (u64)size, 0, &got)) && got == (u64)size) {
                    *npdm = d;
                    *n = (size_t)size;
                    memcpy(info, code_info, sizeof(code_info));
                    found = 0;
                } else {
                    free(d);
                }
                fsFileClose(&f);
            }
            fsFsClose(&code);
        }
    if (owned) serviceClose(&ldr);
    return found;
}

int plat_read_system_patcher(uint8_t **out, size_t *size, char *err, size_t errn) {
    *out = NULL;
    *size = 0;
    Service ldr;
    bool owned = false;
    Result rc = open_loader_root(&ldr, &owned);
    if (R_FAILED(rc)) {
        snprintf(err, errn, "kaiHEN didn't give SeedSwap access to the system files (0x%x).", rc);
        return -1;
    }
    const struct {
        u8 attributes;
        u8 storage_id;
        u64 program_id;
    } in = {1, NcmStorageId_BuiltInSystem, CMPTLDR_PROGRAM};
    static u8 code_info[0x1a4];
    FsFileSystem code;
    memset(&code, 0, sizeof(code));
    rc = serviceDispatchIn(&ldr, 0, in,
        .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
        .buffers = {{code_info, sizeof(code_info)}},
        .out_num_objects = 1,
        .out_objects = &code.s);
    if (owned) serviceClose(&ldr);
    if (R_FAILED(rc)) {
        snprintf(err, errn, "The system's patcher couldn't be opened (0x%x).", rc);
        return -1;
    }
    FsFile f;
    rc = fsFsOpenFile(&code, "/main", FsOpenMode_Read, &f);
    if (R_FAILED(rc)) {
        fsFsClose(&code);
        snprintf(err, errn, "The system's patcher has no readable main (0x%x).", rc);
        return -1;
    }
    s64 fsize = 0;
    rc = fsFileGetSize(&f, &fsize);
    uint8_t *buf = NULL;
    if (R_SUCCEEDED(rc) && fsize > 0x100 && fsize <= (s64)PATCHER_MAX) buf = malloc((size_t)fsize);
    size_t done = 0;
    while (buf && R_SUCCEEDED(rc) && done < (size_t)fsize) {
        u64 got = 0;
        rc = fsFileRead(&f, done, buf + done, (size_t)fsize - done, FsReadOption_None, &got);
        if (R_SUCCEEDED(rc) && got == 0) rc = MAKERESULT(Module_Libnx, LibnxError_IoError);
        done += got;
    }
    fsFileClose(&f);
    fsFsClose(&code);
    if (!buf || R_FAILED(rc) || done != (size_t)fsize) {
        free(buf);
        snprintf(err, errn, "The system's patcher couldn't be read (0x%x, %lld bytes).", rc, (long long)fsize);
        return -1;
    }
    *out = buf;
    *size = done;
    return 0;
}

// ---- HOME installs: ncm on the SD card (storage 5) and ns's application records. ns command IDs on 23.0.1
// (IApplicationManagerInterface): 16 PushApplicationRecord {u8 event, 7 pad, u64 id} + in-buffer of
// {NcmContentMetaKey, u8 storage, 7 pad}; 27 DeleteApplicationRecord {u64}; 404 InvalidateApplicationControlCache
// {u64}. Game Vault pushes the same way.
static NcmContentStorage g_home_cs;
static NcmContentMetaDatabase g_home_db;
static Service g_home_am;
static bool g_home_open;
static char g_home_err[160];
static int home_fail(const char *what, Result rc) {
    snprintf(g_home_err, sizeof(g_home_err), "%s failed (0x%x)", what, rc);
    return rc ? (int)rc : -1;
}
const char *home_last_error(void) { return g_home_err; }

int home_sd_open(void) {
    if (g_home_open) return 0;
    Result rc = ncmInitialize();
    if (R_FAILED(rc)) return home_fail("ncm", rc);
    rc = ncmOpenContentStorage(&g_home_cs, NcmStorageId_SdCard);
    if (R_FAILED(rc)) { ncmExit(); return home_fail("open the SD card's content storage", rc); }
    rc = ncmOpenContentMetaDatabase(&g_home_db, NcmStorageId_SdCard);
    if (R_FAILED(rc)) { ncmContentStorageClose(&g_home_cs); ncmExit(); return home_fail("open the SD card's content database", rc); }
    rc = nsInitialize();
    if (R_SUCCEEDED(rc)) rc = nsGetApplicationManagerInterface(&g_home_am);
    if (R_FAILED(rc)) {
        ncmContentMetaDatabaseClose(&g_home_db); ncmContentStorageClose(&g_home_cs); ncmExit();
        return home_fail("ns", rc);
    }
    g_home_open = true;
    return 0;
}

void home_sd_close(void) {
    if (!g_home_open) return;
    serviceClose(&g_home_am);
    nsExit();
    ncmContentMetaDatabaseClose(&g_home_db);
    ncmContentStorageClose(&g_home_cs);
    ncmExit();
    g_home_open = false;
}

int home_record_exists(uint64_t app) {
    if (!g_home_open) { home_fail("content storage not open", 0); return -1; }
    NsApplicationRecord recs[32];
    for (s32 offset = 0;;) {
        s32 got = 0;
        Result rc = nsListApplicationRecord(recs, 32, offset, &got);
        if (R_FAILED(rc)) { home_fail("list the installed games", rc); return -1; }
        for (s32 i = 0; i < got; i++) if (recs[i].application_id == app) return 1;
        if (got < 32) return 0;
        offset += got;
    }
}

int home_placeholder_create(const uint8_t content[16], uint8_t placeholder_out[16], int64_t size) {
    NcmPlaceHolderId ph;
    Result rc = ncmContentStorageGeneratePlaceHolderId(&g_home_cs, &ph);
    if (R_FAILED(rc)) return home_fail("make a placeholder ID", rc);
    NcmContentId id;
    memcpy(&id, content, 16);
    rc = ncmContentStorageCreatePlaceHolder(&g_home_cs, &id, &ph, size);
    if (R_FAILED(rc)) return home_fail("create a placeholder", rc);
    memcpy(placeholder_out, &ph, 16);
    return 0;
}

int home_placeholder_write(const uint8_t placeholder[16], int64_t off, const void *buf, size_t n) {
    NcmPlaceHolderId ph;
    memcpy(&ph, placeholder, 16);
    Result rc = ncmContentStorageWritePlaceHolder(&g_home_cs, &ph, (u64)off, buf, n);
    return R_FAILED(rc) ? home_fail("write to the SD card's content storage", rc) : 0;
}

int home_placeholder_delete(const uint8_t placeholder[16]) {
    NcmPlaceHolderId ph;
    memcpy(&ph, placeholder, 16);
    Result rc = ncmContentStorageDeletePlaceHolder(&g_home_cs, &ph);
    return R_FAILED(rc) ? home_fail("delete a placeholder", rc) : 0;
}

int home_content_register(const uint8_t content[16], const uint8_t placeholder[16]) {
    NcmContentId id;
    NcmPlaceHolderId ph;
    memcpy(&id, content, 16);
    memcpy(&ph, placeholder, 16);
    bool has = false;
    if (R_SUCCEEDED(ncmContentStorageHas(&g_home_cs, &has, &id)) && has) ncmContentStorageDelete(&g_home_cs, &id);
    Result rc = ncmContentStorageRegister(&g_home_cs, &id, &ph);
    return R_FAILED(rc) ? home_fail("register the content", rc) : 0;
}

bool home_content_has(const uint8_t content[16]) {
    NcmContentId id;
    memcpy(&id, content, 16);
    bool has = false;
    return R_SUCCEEDED(ncmContentStorageHas(&g_home_cs, &has, &id)) && has;
}

int home_content_delete(const uint8_t content[16]) {
    if (!home_content_has(content)) return 0;
    NcmContentId id;
    memcpy(&id, content, 16);
    Result rc = ncmContentStorageDelete(&g_home_cs, &id);
    return R_FAILED(rc) ? home_fail("delete the content", rc) : 0;
}

int home_meta_set(const uint8_t key[16], const void *meta, size_t n) {
    NcmContentMetaKey k;
    memcpy(&k, key, 16);
    Result rc = ncmContentMetaDatabaseSet(&g_home_db, &k, meta, n);
    if (R_SUCCEEDED(rc)) rc = ncmContentMetaDatabaseCommit(&g_home_db);
    return R_FAILED(rc) ? home_fail("write the content list", rc) : 0;
}

int home_meta_remove(const uint8_t key[16]) {
    NcmContentMetaKey k;
    memcpy(&k, key, 16);
    bool has = false;
    if (R_FAILED(ncmContentMetaDatabaseHas(&g_home_db, &has, &k)) || !has) return 0;
    Result rc = ncmContentMetaDatabaseRemove(&g_home_db, &k);
    if (R_SUCCEEDED(rc)) rc = ncmContentMetaDatabaseCommit(&g_home_db);
    return R_FAILED(rc) ? home_fail("remove the content list", rc) : 0;
}

int home_record_push(uint64_t app, const uint8_t (*keys)[16], int n) {
    if (n <= 0 || n > 16) return home_fail("push the HOME record (bad count)", 0);
    struct { uint8_t key[16]; uint8_t storage; uint8_t pad[7]; } recs[16];
    memset(recs, 0, sizeof(recs));
    for (int i = 0; i < n; i++) { memcpy(recs[i].key, keys[i], 16); recs[i].storage = NcmStorageId_SdCard; }
    const struct { u8 event; u8 pad[7]; u64 app; } in = {3, {0}, app};
    Result rc = serviceDispatchIn(&g_home_am, 16, in,
        .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In},
        .buffers = {{recs, sizeof(recs[0]) * (size_t)n}});
    return R_FAILED(rc) ? home_fail("push the HOME record", rc) : 0;
}

int home_record_delete(uint64_t app) {
    Result rc = serviceDispatchIn(&g_home_am, 27, app);
    return R_FAILED(rc) ? home_fail("delete the HOME record", rc) : 0;
}

int home_launch_version(uint64_t app, uint32_t version) {
    Result rc = avmInitialize();
    if (R_SUCCEEDED(rc)) {
        rc = avmPushLaunchVersion(app, version);
        avmExit();
    }
    return R_FAILED(rc) ? home_fail("set the launch version", rc) : 0;
}

int home_control_invalidate(uint64_t app) {
    Result rc = serviceDispatchIn(&g_home_am, 404, app);
    return R_FAILED(rc) ? home_fail("clear the cached name and icon", rc) : 0;
}

// ---- the console's update list (avm), as version-list-editor.nro edits it

#define VLE_DIR "/config/version-list-editor"
#define VLE_ORIGINAL VLE_DIR "/backup-original.bin"
#define VLE_LATEST VLE_DIR "/backup-latest.bin"
#define VLE_MAGIC 0x31454c56u   // "VLE1", the same header the editor uses
#define VLE_MAX 0x10000u

static int vle_fail(char *err, size_t errn, const char *what, Result rc) {
    snprintf(err, errn, "%s failed (0x%x).", what, rc);
    return -1;
}

static bool vle_write(const char *path, const AvmVersionListEntry *e, u32 count) {
    mkdirs(VFS_SD, VLE_DIR);
    if (vfs_stat(VFS_SD, path, NULL, NULL) == 0) vfs_delete(VFS_SD, path);
    size_t n = 8 + (size_t)count * sizeof(*e);
    if (vfs_create(VFS_SD, path, (int64_t)n) != 0) return false;
    VfsFile *f = vfs_open(VFS_SD, path, true);
    if (!f) return false;
    uint8_t h[8];
    vle_wr32(h, VLE_MAGIC);
    vle_wr32(h + 4, count);
    bool ok = vfs_write(f, 0, h, sizeof(h)) == 0 && (!count || vfs_write(f, 8, e, (size_t)count * sizeof(*e)) == 0) &&
              vfs_flush(f) == 0;
    vfs_close(f);
    return ok;
}

static bool vle_read(const char *path, AvmVersionListEntry **out, u32 *count) {
    *out = NULL;
    *count = 0;
    void *buf = NULL;
    size_t n = 0;
    if (!read_blob(VFS_SD, path, 8 + (size_t)VLE_MAX * sizeof(AvmVersionListEntry), &buf, &n) || n < 8) {
        free(buf);
        return false;
    }
    uint32_t magic = vle_rd32(buf), c = vle_rd32((uint8_t *)buf + 4);
    if (magic != VLE_MAGIC || c > VLE_MAX || n != 8 + (size_t)c * sizeof(AvmVersionListEntry)) {
        free(buf);
        return false;
    }
    if (c) {
        AvmVersionListEntry *e = malloc((size_t)c * sizeof(*e));
        if (!e) {
            free(buf);
            return false;
        }
        memcpy(e, (uint8_t *)buf + 8, (size_t)c * sizeof(*e));
        *out = e;
    }
    *count = c;
    free(buf);
    return true;
}

bool version_list_backup_exists(void) { return vfs_stat(VFS_SD, VLE_ORIGINAL, NULL, NULL) == 0; }

static int vle_import(const AvmVersionListEntry *e, u32 count, char *err, size_t errn) {
    AvmVersionListImporter imp;
    Result rc = avmGetVersionListImporter(&imp);
    if (R_FAILED(rc)) return vle_fail(err, errn, "Opening the version list importer", rc);
    rc = avmVersionListImporterSetTimestamp(&imp, (u64)time(NULL));
    if (R_SUCCEEDED(rc)) rc = avmVersionListImporterSetData(&imp, e, count);
    if (R_SUCCEEDED(rc)) rc = avmVersionListImporterFlush(&imp);
    avmVersionListImporterClose(&imp);
    if (R_FAILED(rc)) return vle_fail(err, errn, "Writing the version list", rc);
    return 0;
}

int version_list_hide_update(uint64_t app, uint32_t installed_version, char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    Result rc = avmInitialize();
    if (R_FAILED(rc)) return vle_fail(err, errn, "Opening avm", rc);
    int ret = -1;
    AvmVersionListEntry *list = malloc((size_t)VLE_MAX * sizeof(*list));
    if (!list) {
        snprintf(err, errn, "Not enough memory.");
        avmExit();
        return -1;
    }
    u32 count = 0;
    rc = avmListVersionList(list, VLE_MAX, &count);
    if (R_FAILED(rc) || count > VLE_MAX) {
        vle_fail(err, errn, "Reading the version list", rc);
        goto done;
    }
    uint64_t patch = (app & ~0xfffull) | 0x800;
    AvmVersionListEntry *hit = NULL;
    for (u32 i = 0; i < count && !hit; i++)
        if (list[i].application_id == patch || list[i].application_id == app) hit = &list[i];
    if (!hit) {
        snprintf(err, errn, "This title has no version list entry. Nothing to change.");
        goto done;
    }
    if (hit->version <= installed_version) {
        ret = 0;   // already what the console thinks is latest
        goto done;
    }
    // Keep the first list seen as the original; every change also keeps the list it replaces.
    if (!version_list_backup_exists() && !vle_write(VLE_ORIGINAL, list, count)) {
        snprintf(err, errn, "Backup to SD:%s failed. Nothing changed.", VLE_DIR);
        goto done;
    }
    if (!vle_write(VLE_LATEST, list, count)) {
        snprintf(err, errn, "Backup to SD:%s failed. Nothing changed.", VLE_DIR);
        goto done;
    }
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char stamp[96];
    snprintf(stamp, sizeof(stamp), VLE_DIR "/backup-%04d%02d%02d-%02d%02d%02d.bin", tmv.tm_year + 1900,
             tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    if (!vle_write(stamp, list, count)) {
        snprintf(err, errn, "Backup to SD:%s failed. Nothing changed.", VLE_DIR);
        goto done;
    }
    hit->version = installed_version;
    if (hit->required > installed_version) hit->required = installed_version;
    if (vle_import(list, count, err, errn) != 0) goto done;
    app_log("version list: %016llx now reports %u as latest (was %u)", (unsigned long long)patch,
            installed_version, hit->version);
    ret = 0;
done:
    free(list);
    avmExit();
    return ret;
}

int version_list_restore(char *err, size_t errn) {
    if (err && errn) err[0] = 0;
    AvmVersionListEntry *e = NULL;
    u32 count = 0;
    if (!vle_read(VLE_ORIGINAL, &e, &count)) {
        snprintf(err, errn, "No valid backup at SD:%s.", VLE_ORIGINAL);
        return -1;
    }
    Result rc = avmInitialize();
    if (R_FAILED(rc)) {
        free(e);
        return vle_fail(err, errn, "Opening avm", rc);
    }
    int ret = vle_import(e, count, err, errn);
    if (ret == 0) app_log("version list: restored %u entries from SD:%s", count, VLE_ORIGINAL);
    avmExit();
    free(e);
    return ret;
}

// ---- HTTPS for the HOME name and icon downloads: the console's sockets, and its ssl service for TLS (its own list
// of trusted CAs, which has the roots switchbrew.org and Nintendo's sites use). One request per connection
// ("Connection: close"), the whole answer read, then its headers and body taken apart.

static bool g_net_up;

static void net_down(void) {
    if (!g_net_up) return;
    sslExit();
    socketExit();
    g_net_up = false;
}

static bool net_up(char *err, size_t errn) {
    if (g_net_up) return true;
    Result rc = socketInitializeDefault();
    if (R_FAILED(rc)) {
        snprintf(err, errn, "The network could not be started (0x%x).", (unsigned)rc);
        return false;
    }
    rc = sslInitialize(3);
    if (R_FAILED(rc)) {
        socketExit();
        snprintf(err, errn, "TLS could not be started (0x%x).", (unsigned)rc);
        return false;
    }
    g_net_up = true;
    return true;
}

typedef struct {
    uint8_t *p;
    size_t n, cap;
} NetBuf;

static bool netbuf_put(NetBuf *b, const void *d, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 256 * 1024;
        while (nc < b->n + n + 1) nc *= 2;
        uint8_t *np = realloc(b->p, nc);
        if (!np) return false;
        b->p = np;
        b->cap = nc;
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
    b->p[b->n] = 0;
    return true;
}

static bool split_url(const char *url, char *host, size_t hn, char *path, size_t pn) {
    if (strncmp(url, "https://", 8)) return false;
    const char *h = url + 8, *slash = strchr(h, '/');
    size_t len = slash ? (size_t)(slash - h) : strlen(h);
    if (!len || len >= hn) return false;
    memcpy(host, h, len);
    host[len] = 0;
    snprintf(path, pn, "%s", slash ? slash : "/");
    return true;
}

// One GET: the whole answer (headers and body) in raw.
// The IPv4 address of host from a public DNS server (Cloudflare's, then Google's), asked directly over UDP: for
// the store page and its image only (titleinfo_host_policy), which the console's DNS (90DNS) does not resolve.
static bool dns_public(const char *host, struct in_addr *out, char *err, size_t errn) {
    uint8_t q[300], a[1500];
    size_t qn = 12;
    memset(q, 0, 12);
    q[0] = 0x5e;
    q[1] = 0x17;              // ID
    q[2] = 0x01;              // recursion desired
    q[5] = 1;                 // one question
    for (const char *label = host; *label;) {
        const char *dot = strchr(label, '.');
        size_t len = dot ? (size_t)(dot - label) : strlen(label);
        if (!len || len > 63 || qn + len + 6 > sizeof(q)) return false;
        q[qn++] = (uint8_t)len;
        memcpy(q + qn, label, len);
        qn += len;
        label = dot ? dot + 1 : label + len;
    }
    q[qn++] = 0;
    q[qn++] = 0;
    q[qn++] = 1;              // type A
    q[qn++] = 0;
    q[qn++] = 1;              // class IN
    static const char *const servers[] = {"1.1.1.1", "8.8.8.8"};
    for (size_t s = 0; s < sizeof(servers) / sizeof(servers[0]); s++) {
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) continue;
        struct timeval tv = {3, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(53);
        inet_pton(AF_INET, servers[s], &sa.sin_addr);
        ssize_t got = -1;
        if (sendto(fd, q, qn, 0, (struct sockaddr *)&sa, sizeof(sa)) == (ssize_t)qn)
            got = recv(fd, a, sizeof(a), 0);
        close(fd);
        if (got < 12 || a[0] != q[0] || a[1] != q[1] || (a[3] & 0x0f)) continue;
        size_t at = qn, an = (size_t)(a[6] << 8 | a[7]);
        if ((size_t)got < qn) continue;
        for (size_t i = 0; i < an && at < (size_t)got; i++) {
            // the record's name: labels or a pointer
            while (at < (size_t)got && a[at] && (a[at] & 0xc0) != 0xc0) at += (size_t)a[at] + 1;
            at += at < (size_t)got && a[at] ? 2 : 1;
            if (at + 10 > (size_t)got) break;
            unsigned type = (unsigned)(a[at] << 8 | a[at + 1]), cls = (unsigned)(a[at + 2] << 8 | a[at + 3]);
            size_t len = (size_t)(a[at + 8] << 8 | a[at + 9]);
            at += 10;
            if (at + len > (size_t)got) break;
            if (type == 1 && cls == 1 && len == 4) {
                memcpy(&out->s_addr, a + at, 4);
                return true;
            }
            at += len;   // a CNAME or other record: the A record follows
        }
    }
    snprintf(err, errn, "%s could not be looked up (public DNS). Is the console online?", host);
    return false;
}

static void https_report(const NetBuf *b, size_t max, HttpsProgressFn progress, void *user) {
    if (!progress) return;
    size_t total = 0;
    const char *hend = strstr((const char *)b->p, "\r\n\r\n");
    if (hend) {
        size_t hlen = (size_t)(hend - (const char *)b->p) + 4;
        const char *cl = strstr((const char *)b->p, "\r\nContent-Length:");
        if (cl && cl < hend) {
            unsigned long long len = strtoull(cl + 17, NULL, 10);
            if (len && len <= max) total = hlen + (size_t)len;
        }
    }
    progress(b->n, total, user);
}

static bool https_once(const char *host, const char *path, bool public_dns, const char *extra, NetBuf *raw,
                       size_t max, HttpsProgressFn progress, void *user, char *err, size_t errn) {
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(443);
    if (public_dns) {
        if (!dns_public(host, &sa.sin_addr, err, errn)) return false;
    } else {
        struct addrinfo hints, *res = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host, "443", &hints, &res) || !res) {
            snprintf(err, errn, "%s could not be found. Is the console online?", host);
            return false;
        }
        sa.sin_addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        if (fd >= 0) close(fd);
        snprintf(err, errn, "%s could not be reached.", host);
        return false;
    }
    SslContext ctx;
    SslConnection c;
    bool ok = false, have_ctx = false, have_conn = false;
    int sslfd = -1;
    Result rc = sslCreateContext(&ctx, SslVersion_Auto);
    if (R_SUCCEEDED(rc)) {
        have_ctx = true;
        rc = sslContextCreateConnection(&ctx, &c);
    }
    if (R_SUCCEEDED(rc)) {
        have_conn = true;
        sslfd = socketSslConnectionSetSocketDescriptor(&c, fd);
        if (sslfd < 0 && errno != ENOENT) rc = MAKERESULT(Module_Libnx, LibnxError_IoError);
        else fd = -1;   // the ssl service has the socket now
    }
    if (R_SUCCEEDED(rc)) rc = sslConnectionSetHostName(&c, host, (u32)strlen(host));
    if (R_SUCCEEDED(rc)) rc = sslConnectionDoHandshake(&c, NULL, NULL, NULL, 0);
    if (R_FAILED(rc)) {
        snprintf(err, errn, "A secure connection to %s failed (0x%x).", host, (unsigned)rc);
    } else {
        char req[2048];
        int rl = snprintf(req, sizeof(req),
                          "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: " TITLEINFO_USER_AGENT "\r\nAccept: "
                          TITLEINFO_ACCEPT "\r\nAccept-Language: " TITLEINFO_ACCEPT_LANGUAGE
                          "\r\nConnection: close\r\n%s\r\n", path, host, extra ? extra : "");
        if (rl < 0 || rl >= (int)sizeof(req)) rc = MAKERESULT(Module_Libnx, LibnxError_BadInput);
        u32 done = 0;
        for (int at = 0; R_SUCCEEDED(rc) && at < rl; at += (int)done) {
            rc = sslConnectionWrite(&c, req + at, (u32)(rl - at), &done);
            if (R_SUCCEEDED(rc) && !done) rc = MAKERESULT(Module_Libnx, LibnxError_IoError);
        }
        static uint8_t chunk[64 * 1024];
        while (R_SUCCEEDED(rc)) {
            u32 got = 0;
            rc = sslConnectionRead(&c, chunk, sizeof(chunk), &got);
            if (R_FAILED(rc) || !got) break;   // the server closed the connection: the end
            if (raw->n + got > max + 65536) {
                snprintf(err, errn, "The answer from %s is too large.", host);
                raw->n = 0;
                break;
            }
            if (!netbuf_put(raw, chunk, got)) {
                snprintf(err, errn, "Not enough memory for the answer from %s.", host);
                raw->n = 0;
                break;
            }
            https_report(raw, max, progress, user);
        }
        ok = raw->n > 0;
        if (!ok && !err[0]) snprintf(err, errn, "%s sent nothing back.", host);
    }
    if (have_conn) {
        if (sslfd >= 0) close(sslfd);
        sslConnectionClose(&c);
    }
    if (have_ctx) sslContextClose(&ctx);
    if (fd >= 0) close(fd);
    return ok;
}

static const char *header_value(const char *headers, const char *name, char *out, size_t outn) {
    size_t nl = strlen(name);
    for (const char *line = headers; line && *line;) {
        const char *end = strstr(line, "\r\n");
        if (end == line) break;
        if (!strncasecmp(line, name, nl) && line[nl] == ':') {
            const char *v = line + nl + 1;
            while (*v == ' ' || *v == '\t') v++;
            size_t len = end ? (size_t)(end - v) : strlen(v);
            if (len >= outn) len = outn - 1;
            memcpy(out, v, len);
            out[len] = 0;
            return out;
        }
        line = end ? end + 2 : NULL;
    }
    return NULL;
}

bool plat_https_get(const char *url, const char *headers, uint8_t **out, size_t *n, size_t max,
                    HttpsProgressFn progress, void *user, char *err, size_t errn) {
    *out = NULL;
    *n = 0;
    if (errn) err[0] = 0;
    if (!net_up(err, errn)) return false;
    char cur[1100], host[256], path[1100];
    snprintf(cur, sizeof(cur), "%s", url);
    for (int hop = 0; hop < 8; hop++) {
        if (!split_url(cur, host, sizeof(host), path, sizeof(path))) {
            snprintf(err, errn, "Not an https:// address: %.80s", cur);
            return false;
        }
        int policy = titleinfo_host_policy(host, path);
        if (policy == TITLEINFO_HOST_REFUSED) {
            snprintf(err, errn, "Refused: %s%.60s is not the store page or its image.", host, path);
            return false;
        }
        NetBuf raw = {0};
        if (!https_once(host, path, policy == TITLEINFO_HOST_STORE, headers, &raw, max, progress, user, err, errn)) {
            free(raw.p);
            return false;
        }
        char *hend = strstr((char *)raw.p, "\r\n\r\n");
        int status = 0;
        if (!hend || sscanf((char *)raw.p, "HTTP/%*d.%*d %d", &status) != 1) {
            free(raw.p);
            snprintf(err, errn, "%s gave an answer that is not HTTP.", host);
            return false;
        }
        hend[2] = 0;   // the headers end with their last line's CRLF
        const char *headers = strstr((char *)raw.p, "\r\n") + 2;
        uint8_t *body = (uint8_t *)hend + 4;
        size_t blen = raw.n - (size_t)(body - raw.p);
        char val[1100];
        if (status >= 300 && status < 400 && header_value(headers, "Location", val, sizeof(val))) {
            if (val[0] == '/') snprintf(cur, sizeof(cur), "https://%s%s", host, val);
            else snprintf(cur, sizeof(cur), "%s", val);
            free(raw.p);
            continue;
        }
        if (status != 200) {
            free(raw.p);
            snprintf(err, errn, "%s answered %d.", host, status);
            return false;
        }
        NetBuf res = {0};
        bool ok = true;
        if (header_value(headers, "Transfer-Encoding", val, sizeof(val)) && strstr(val, "chunked")) {
            // chunks: a hex size line, the data, CRLF; a 0 size ends them
            size_t at = 0;
            while (ok) {
                char *line_end = (char *)memchr(body + at, '\n', blen - at);
                if (!line_end) {
                    ok = false;
                    break;
                }
                unsigned long size = strtoul((char *)body + at, NULL, 16);
                at = (size_t)((uint8_t *)line_end - body) + 1;
                if (!size) break;
                if (size > blen - at || res.n + size > max) {
                    ok = false;
                    break;
                }
                ok = netbuf_put(&res, body + at, size);
                at += size + 2;
                if (at > blen) ok = false;
            }
        } else {
            unsigned long long len = header_value(headers, "Content-Length", val, sizeof(val)) ? strtoull(val, NULL, 10)
                                                                                                : blen;
            if (len > blen || len > max) ok = false;
            else ok = netbuf_put(&res, body, (size_t)len);
        }
        free(raw.p);
        if (!ok || !res.n) {
            free(res.p);
            snprintf(err, errn, "The answer from %s is cut short or too large.", host);
            return false;
        }
        *out = res.p;
        *n = res.n;
        return true;
    }
    snprintf(err, errn, "Too many redirects from %s.", url);
    return false;
}

bool plat_keyboard(const char *guide, const char *initial, char *out, size_t outn) {
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0))) return false;
    swkbdConfigMakePresetDefault(&kbd);
    if (guide) swkbdConfigSetGuideText(&kbd, guide);
    if (initial) swkbdConfigSetInitialText(&kbd, initial);
    swkbdConfigSetStringLenMax(&kbd, outn > 128 ? 127 : (u32)outn - 1);
    Result rc = swkbdShow(&kbd, out, outn);
    swkbdClose(&kbd);
    return R_SUCCEEDED(rc) && out[0];
}
