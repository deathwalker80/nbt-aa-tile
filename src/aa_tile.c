/*
 * nbt-aa-tile - Android Auto tile in the NBT EVO main menu, as a program separate from nbt-aad.
 *
 * Mechanism found by RRudkinp (Sq00ky/Supra-iDrive6-Android-Auto issue #55, his nbt-aad tile build):
 * the program acts as the MOST "CarLife" device (key 0x2471 = FBlock 0x24, instance 0x71):
 *   - registers the device with request 0x0 (registerDevices: client, 1, 0x2471);
 *   - when the iDrive subscribes (Set fkt 0x001: 01 <address> <fkt>) it answers 0xCF1 (AppState) with a Status
 *     (op 0xC, 1 byte: 0 = tile shown, 1 = hidden) and every other function with an Error (op 0xF, 20 10 <fkt>);
 *   - when the driver presses the tile or the Media/Radio entry (Set fkt 0xCE8, 1 byte) it sends "show" to
 *     nbt-aad's control port (UDP 127.0.0.1:52790), the same message the iDrive Android Auto menu entry sends;
 *   - on exit it hides the tile and unregisters the device (request 0x4).
 * Since 5.1: when the phone's name is known (the line "ServiceRequest from the phone: '<name>' <address>" in
 * nbt-aad's log), a subscription to 0xCC8 (DeviceInfo2) is answered with a Status carrying one CarLife device
 * record with that name instead of the Error; the iDrive shows it in the Media/Radio preview. The record's status
 * byte is 0, so the iDrive's "CarLife available / active" flags stay exactly as they were with the Error.
 * As in that patch, messages are only sent from the DSI callback thread.
 *
 * It never sends setCommunicationCtrl (0xC) or any other request that changes the MOST setup.
 *
 * Usage:  aa-tile [always|follow] [seconds]
 *   always  = tile always shown (testing)
 *   follow  = tile shown only while Android Auto is connected (/dev/shmem/nbt-aad-state = "connected")
 *   seconds = exit by itself after N seconds (0 = until Ctrl+C / kill)
 *
 * The DSI/MOST client is derived from nbt-aad (dsi_client.cpp, most/msg.hpp, most/ids.hpp):
 *   Required Notice: Copyright (c) 2026 nanaisu - NBT-AAD (https://github.com/Sq00ky/Supra-iDrive6-Android-Auto)
 *   PolyForm Noncommercial 1.0.0. Noncommercial use only.
 * Rewritten in C (no libstdc++) and built with clang/lld for QNX 6.5 ARM.
 */
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
typedef unsigned long long u64;

int printf(const char*, ...); int fflush(void*); void* dlopen(const char*, int); void* dlsym(void*, const char*);
char* dlerror(void); void* calloc(unsigned, unsigned); void* memset(void*, int, unsigned);
void* memcpy(void*, const void*, unsigned); unsigned strlen(const char*); int strcmp(const char*, const char*);
int strncmp(const char*, const char*, unsigned); int usleep(unsigned); void exit(int);
unsigned long strtoul(const char*, char**, int);
int open(const char*, int, ...); int read(int, void*, unsigned); int close(int);
int write(int, const void*, unsigned); void _exit(int);
long lseek(int, long, int);
/* QNX struct dirent (lib/c/public/dirent.h): 8 bytes d_ino, 8 bytes d_offset, 2 d_reclen, 2 d_namelen, d_name */
typedef struct { u8 ino_off[16]; short d_reclen; short d_namelen; char d_name[1]; } QnxDirent;
void* opendir(const char*); QnxDirent* readdir(void*); int closedir(void*);
int socket(int, int, int); int sendto(int, const void*, unsigned, int, const void*, unsigned);
typedef void (*sighandler_t)(int); sighandler_t signal(int, sighandler_t);
typedef struct { int dummy[16]; } pthread_attr_t; typedef int pthread_t;
int pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);

#define AA_TILE_VERSION "5.1-b2"

#define RTLD_NOW 0x0002
#define RTLD_GLOBAL 0x0100   /* QNX: RTLD_GLOBAL 0x0100 */
#define SIGINT 2
#define SIGTERM 15

#define TILE_KEY   0x2471
#define TILE_FB    0x24
#define TILE_INST  0x71
#define FKT_NOTIF  0x001
#define FKT_STATE  0xCF1   /* AppState: 0 shown, 1 hidden */
#define FKT_PRESS  0xCE8   /* Set from the iDrive: 0 = main-menu tile, other = Media/Radio entry */
#define FKT_DEVINFO 0xCC8  /* DeviceInfo2: list of device records, see devInfoPayload() */
#define OP_SET     0x0
#define OP_STATUS  0xC
#define OP_ERROR   0xF

#define REQ_REGISTER_DEVICES   0x0
#define REQ_PROCESS_MESSAGE    0x2
#define REQ_UNREGISTER_DEVICES 0x4
#define REQ_REGISTER_CLIENT    0xF

typedef void (*FnConnCtor)(void*);
typedef int  (*FnConnAdd)(void*, void*);
typedef void (*FnConnStart)(void*);
typedef void (*FnCliCtor)(void*, const char*, const char*, int, int);
typedef void (*FnSetNotif)(void*, unsigned);
typedef void (*FnStreamCtor)(void*, void*, void*, int, unsigned, unsigned, unsigned, const void*, const void*, int);
typedef void (*FnStreamWrite)(void*, const void*, unsigned);
typedef int  (*FnStreamSend)(void*, int);
typedef void (*FnStreamDtor)(void*);

static FnConnCtor connCtor; static FnConnAdd connAdd; static FnConnStart connStart; static FnCliCtor cliCtor;
static FnSetNotif setNotif; static FnStreamCtor streamCtor; static FnStreamWrite streamWrite;
static FnStreamSend streamSend; static FnStreamDtor streamDtor; static void* vtable;

static void* g_conn; static char* g_cli;
static volatile int g_attached, g_regDone, g_devDone, g_stop, g_done, g_errors;
static volatile int g_callbacks, g_presses, g_subscribed;
static u32 g_client = 0xffffffffu; static u16 g_dev;
static u16 g_ctrl;                       /* MOST address of the iDrive, learned from its first subscription */
static int g_always;                     /* 1 = always shown */
static int g_shown = -1;                 /* last AppState sent: -1 none, 0 hidden, 1 shown */

static void* need(void* lib, const char* name) {
    void* p = dlsym(lib, name);
    printf("[dsi] dlsym %-60.60s %s\n", name, p ? "ok" : "MISSING");
    return p;
}

/* DSI stream encoding: scalars aligned to their size from the start of the payload */
typedef struct { u8 b[256]; unsigned n; } Buf;
static void pad(Buf* v, unsigned a) { while (v->n % a) v->b[v->n++] = 0; }
static void p32(Buf* v, u32 x) { pad(v, 4); v->b[v->n++] = x; v->b[v->n++] = x >> 8; v->b[v->n++] = x >> 16; v->b[v->n++] = x >> 24; }
static void p16(Buf* v, u16 x) { pad(v, 2); v->b[v->n++] = x; v->b[v->n++] = x >> 8; }
static void p8(Buf* v, u8 x) { v->b[v->n++] = x; }
static void pstr(Buf* v, const char* s) { u32 n = strlen(s) + 1; p32(v, n); memcpy(v->b + v->n, s, n); v->n += n; pad(v, 4); }
static u32 r32(const u8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32)p[3] << 24); }
static u16 r16(const u8* p) { return p[0] | (p[1] << 8); }

static void hex(const char* tag, const u8* p, u32 n) {
    u32 i; printf("%s len=%u:", tag, n);
    for (i = 0; i < n && i < 64; ++i) printf(" %02x", p[i]);
    printf("\n"); fflush(0);
}

static int sendRequest(u32 id, const Buf* v) {
    u64 st[(0xBC + 64) / 8 + 1];
    char* s = (char*)st;
    int fd, rc;
    if (!g_attached) return -1;
    memset(st, 0, sizeof(st));
    fd = *(int*)(g_cli + 0x140);
    streamCtor(s, g_cli + 0x130, g_cli + 0x138, fd, 0x100u, 7u, id, g_cli + 0x110, g_cli + 0x118, 0);
    if (v && v->n) streamWrite(s, v->b, v->n);
    rc = streamSend(s, -1);
    streamDtor(s);
    printf("[tx] request 0x%x -> rc=%d\n", id, rc); fflush(0);
    return rc;
}

/* registerDevices / unregisterDevices: u32 client, u32 count, u16 keys */
static void sendDevice(u32 req) {
    Buf v; v.n = 0;
    p32(&v, g_client); p32(&v, 1); p16(&v, TILE_KEY); pad(&v, 4);
    hex("[tx] device", v.b, v.n);
    sendRequest(req, &v);
}

/* processMessage(client, MessageType) from device 0x2471 to the iDrive */
static void sendMsg(u16 fkt, u8 op, const u8* data, u32 n) {
    Buf v; u32 i; v.n = 0;
    p32(&v, g_client);
    p32(&v, 0); p32(&v, 1); p32(&v, 0);                 /* txType 0, TXControl variant, 0 */
    p16(&v, g_ctrl); p16(&v, g_dev); p8(&v, TILE_FB); p8(&v, TILE_INST); p16(&v, fkt); p8(&v, op);
    p32(&v, g_client);                                   /* tag */
    p32(&v, n);
    for (i = 0; i < n; ++i) p8(&v, data[i]);
    printf("[tx] FB 24.71 fkt 0x%03x op 0x%X -> 0x%04x\n", fkt, op, g_ctrl);
    hex("[tx] msg", v.b, v.n);
    sendRequest(REQ_PROCESS_MESSAGE, &v);
}

/* 1 while nbt-aad's state file says "connected <pid> <overlay>" */
static int aaConnected(void) {
    char b[48]; int fd, n;
    fd = open("/dev/shmem/nbt-aad-state", 0);
    if (fd < 0) return 0;
    n = read(fd, b, sizeof(b) - 1);
    close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    return !strncmp(b, "connected", 9);
}

/* Wanted AppState: always, or from nbt-aad's state file */
static int wanted(void) {
    if (g_stop) return 0;
    if (g_always) return 1;
    return aaConnected();
}

/* ---- phone name for DeviceInfo2 (5.1) --------------------------------------------------------------------------
 * Wire format of DeviceInfo2 Status, read from the iDrive's own parser (HmiMain3D NBTevo_Y21432J, CAuxIn_DeviceInfo2):
 *   u8 position x (0 = the whole list follows), u8 position y (must be 0), then up to 10 records:
 *   u8 device number, u8 status, u8 class, u8 type, name string (max 30 characters), serial string (max 50).
 *   A string is one encoding byte (2 = UTF-8), the text and a zero byte.
 * The iDrive's CarLife code only looks at records of type 0x12; status 1, 2 or 5 would mean "CarLife available"
 * and 2 "CarLife active". aa-tile sends status 0: both stay false, as they are when the function answers Error.
 * Where the name is shown: the main-menu tile is the HMI's "projected modes" pad (CHmiProjectedModesPadController);
 * when it switches to CarLife it reads the name of the first type 0x12 record (CDevCarGadgetCarLife,
 * getDeviceInfo2Status) into its Phone_Text field, once. So the name has to be there before the tile is shown:
 * publish() waits for it (see holdShow). */
#define NAME_MAX_CHARS 30
static char g_name[96];                       /* callback thread: the name being sent (clean UTF-8, at most 90 bytes) */
static char g_pend[96];                       /* main thread -> callback thread, valid while g_pendSet is 1 */
static volatile int g_pendSet, g_subDev, g_names;
static volatile int g_tick, g_nameSent;       /* main-thread tick (250 ms); 1 once a DeviceInfo2 Status has gone out */

/* Copies s[0..n) to dst as clean UTF-8: printable ASCII and well-formed 2- and 3-byte sequences only (no control
 * characters, no 4-byte sequences, which need two UTF-16 units), at most NAME_MAX_CHARS characters. Returns bytes. */
static unsigned cleanName(char* dst, const u8* s, unsigned n) {
    unsigned i = 0, o = 0, chars = 0;
    while (i < n && chars < NAME_MAX_CHARS) {
        u8 c = s[i];
        if (c >= 0x20 && c < 0x7f) {
            dst[o++] = (char)c; i += 1; chars++;
        } else if (c >= 0xc2 && c <= 0xdf && i + 1 < n && (s[i + 1] & 0xc0) == 0x80) {
            dst[o++] = (char)c; dst[o++] = (char)s[i + 1]; i += 2; chars++;
        } else if (c >= 0xe0 && c <= 0xef && i + 2 < n && (s[i + 1] & 0xc0) == 0x80 && (s[i + 2] & 0xc0) == 0x80 &&
                   !(c == 0xe0 && s[i + 1] < 0xa0) && !(c == 0xed && s[i + 1] >= 0xa0)) {
            dst[o++] = (char)c; dst[o++] = (char)s[i + 1]; dst[o++] = (char)s[i + 2]; i += 3; chars++;
        } else {
            i += 1;
        }
    }
    dst[o] = 0;
    return o;
}

static int isHexDigit(u8 c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'); }

/* 17 bytes "AA:BB:CC:DD:EE:FF" */
static int isAddress(const u8* p) {
    unsigned i;
    for (i = 0; i < 17; ++i) {
        if (i % 3 == 2) { if (p[i] != ':') return 0; }
        else if (!isHexDigit(p[i])) return 0;
    }
    return 1;
}

/* One log line "... ServiceRequest from the phone: '<name>' AA:BB:CC:DD:EE:FF service ..." -> out (96 bytes).
 * The name may itself contain quotes: it ends at the last quote that is followed by a space and an address. */
static int nameFromLine(const u8* l, unsigned n, char* out) {
    static const char pat[] = "ServiceRequest from the phone: '";
    const unsigned pl = sizeof(pat) - 1;
    unsigned i, k, s, e, end = 0;
    for (i = 0; i + pl <= n; ++i) {
        for (k = 0; k < pl && l[i + k] == (u8)pat[k]; ++k) {}
        if (k == pl) break;
    }
    if (i + pl > n) return 0;
    s = i + pl;
    for (e = s; e + 19 <= n; ++e)
        if (l[e] == '\'' && l[e + 1] == ' ' && isAddress(l + e + 2)) end = e;
    if (end <= s) return 0;
    return cleanName(out, l + s, end - s) > 0;
}

/* Last phone name in a log file. tail > 0: only the last <tail> bytes are read. Main thread only (static buffers). */
static int scanLog(const char* path, long tail, char* out) {
    static u8 buf[4096]; static u8 line[400];
    char t[96]; unsigned ln = 0; int fd, n, i, skip = 0, found = 0;
    fd = open(path, 0);
    if (fd < 0) return 0;
    if (tail > 0) {
        long size = lseek(fd, 0, 2);
        if (size > tail) { lseek(fd, size - tail, 0); skip = 1; }   /* the first, partial line is dropped */
        else lseek(fd, 0, 0);
    }
    while (!g_stop && (n = read(fd, buf, sizeof(buf))) > 0) {
        for (i = 0; i < n; ++i) {
            u8 c = buf[i];
            if (c == '\n') {
                if (!skip && ln && nameFromLine(line, ln, t)) { memcpy(out, t, sizeof(t)); found = 1; }
                ln = 0; skip = 0;
            } else if (ln < sizeof(line)) {
                line[ln++] = c;
            } else {
                skip = 1;                                           /* a line longer than the buffer is dropped */
            }
        }
    }
    close(fd);
    return found;
}

/* Where nbt-aad logs: with "Save logs to USB" on (/var/opt/aa/usblog or /opt/aa/usblog) to <stick>/nbt-aad.log
 * (last 2 MB read here), otherwise to the RAM log /dev/shmem/nbt-aad.log (5 MB cap, read whole). */
static int findName(char* out) {
    char p[96]; void* d; QnxDirent* e; unsigned k, j; int fd, ok = 0;
    static const char tailName[] = "/nbt-aad.log";
    fd = open("/var/opt/aa/usblog", 0);
    if (fd < 0) fd = open("/opt/aa/usblog", 0);
    if (fd >= 0) {
        close(fd);
        d = opendir("/mnt");
        if (d) {
            while (!ok && (e = readdir(d)) != 0) {
                if (strncmp(e->d_name, "umass", 5)) continue;
                memcpy(p, "/mnt/", 5); k = 5;
                for (j = 0; e->d_name[j] && k < 64; ++j) p[k++] = e->d_name[j];
                if (e->d_name[j]) continue;                         /* name too long: not a stick mount */
                memcpy(p + k, tailName, sizeof(tailName));
                ok = scanLog(p, 2L * 1024L * 1024L, out);
            }
            closedir(d);
        }
        if (ok) return 1;
    }
    return scanLog("/dev/shmem/nbt-aad.log", 0, out);
}

/* Main thread, every 250 ms tick: when Android Auto connects, look for the phone name (now, then twice more 10 s
 * apart if not found). A new name is handed to the callback thread through g_pend. The last name is kept. */
static void watchName(int tick) {
    static int was, tries, nextAt; static char last[96];
    char t[96]; int c = aaConnected();
    if (c && !was) { tries = 3; nextAt = tick; }
    was = c;
    if (!c || !tries || tick < nextAt || g_pendSet) return;
    if (findName(t)) {
        tries = 0;
        if (strcmp(t, last)) { memcpy(last, t, sizeof(t)); memcpy(g_pend, t, sizeof(t)); g_pendSet = 1; }
    } else {
        tries--; nextAt = tick + 40;
    }
}

/* DeviceInfo2 Status with one CarLife record carrying g_name. Callback thread only. */
static void sendDevInfo(void) {
    u8 d[112]; unsigned n = 0, l = strlen(g_name);
    if (!l || l > 90) return;
    d[n++] = 0; d[n++] = 0;                    /* position x = 0 (whole list), y = 0 */
    d[n++] = 1;                                /* device number */
    d[n++] = 0;                                /* status 0: "CarLife available / active" stay false */
    d[n++] = 0;                                /* class */
    d[n++] = 0x12;                             /* type: CarLife */
    d[n++] = 2; memcpy(d + n, g_name, l); n += l; d[n++] = 0;   /* name, UTF-8 */
    d[n++] = 2; d[n++] = 0;                    /* serial: empty */
    sendMsg(FKT_DEVINFO, OP_STATUS, d, n);
    g_nameSent = 1;
    printf("[name] DeviceInfo2 sent with '%s'\n", g_name); fflush(0);
}

/* 1 while showing the tile should wait for the phone name: Android Auto is connected, no DeviceInfo2 has gone out
 * yet in this run, and less than HOLD_TICKS have passed since the tile was first wanted. Callback thread only. */
#define HOLD_TICKS 20                          /* 5 s */
static int holdShow(void) {
    static int since = -1;
    if (g_nameSent || !aaConnected()) { since = -1; return 0; }
    if (since < 0) { since = g_tick; printf("[name] tile waits for the phone name (max %d s)\n", HOLD_TICKS / 4); fflush(0); }
    if (g_tick - since >= HOLD_TICKS) { printf("[name] no phone name in time: tile shown without it\n"); fflush(0); g_nameSent = 1; return 0; }
    return 1;
}

static void publish(int force) {
    int w; u8 d;
    if (!g_ctrl || !g_devDone) return;
    w = wanted();
    if (w && g_shown != 1 && holdShow()) w = 0;   /* not yet: the name goes first */
    if (!force && w == g_shown) return;
    d = w ? 0 : 1;
    sendMsg(FKT_STATE, OP_STATUS, &d, 1);
    g_shown = w;
    printf("[tile] %s\n", w ? "SHOWN" : "hidden"); fflush(0);
}

/* "show" to nbt-aad's control port, like the iDrive Android Auto menu entry */
static void sendShow(void) {
    u8 sa[16]; int s, rc;
    memset(sa, 0, sizeof(sa));
    sa[0] = 16; sa[1] = 2;                       /* sin_len, AF_INET (QNX BSD sockaddr) */
    sa[2] = 52790 >> 8; sa[3] = 52790 & 0xff;    /* port */
    sa[4] = 127; sa[5] = 0; sa[6] = 0; sa[7] = 1;
    s = socket(2, 2, 0);                         /* AF_INET, SOCK_DGRAM */
    if (s < 0) { printf("[show] socket failed\n"); fflush(0); return; }
    rc = sendto(s, "show", 4, 0, sa, 16);
    close(s);
    printf("[show] 'show' to nbt-aad (127.0.0.1:52790) -> %d\n", rc); fflush(0);
}

/* periodic work, always from the callback thread */
static void poll(void) {
    if (g_done || !g_regDone) return;
    if (!g_devDone) {
        sendDevice(REQ_REGISTER_DEVICES);
        g_devDone = 1;
        printf("[tile] registered device 0x%04X (client %u, device 0x%04X), mode %s\n",
               TILE_KEY, g_client, g_dev, g_always ? "always" : "follow"); fflush(0);
        return;
    }
    if (g_stop) {
        if (g_ctrl) { u8 d = 1; sendMsg(FKT_STATE, OP_STATUS, &d, 1); }
        sendDevice(REQ_UNREGISTER_DEVICES);
        g_done = 1;
        printf("[tile] tile hidden and device unregistered\n"); fflush(0);
        return;
    }
    if (g_pendSet) {
        memcpy(g_name, g_pend, sizeof(g_name));
        g_pendSet = 0; g_names++;
        printf("[name] phone name '%s'\n", g_name); fflush(0);
        if (g_subDev && g_ctrl) sendDevInfo();
    }
    publish(0);
}

static void onAttached(void* self) {
    static const u32 attrs[] = { 0xC0000002u, 0xC0000003u, 0xC0000001u, 0x80000001u, 0x80000002u,
                                 0x80000003u, 0x80000004u, 0x80000005u, 0x80000006u, 0x80000007u };
    Buf v; unsigned i;
    g_attached = 1;
    printf("[dsi] attached: registering MOST client 'AA_TILE'\n"); fflush(0);
    v.n = 0; pstr(&v, "AA_TILE");
    sendRequest(REQ_REGISTER_CLIENT, &v);
    for (i = 0; i < sizeof(attrs) / sizeof(attrs[0]); ++i) setNotif(g_cli, attrs[i]);
}

static void onDetached(void* self) { g_attached = 0; printf("[dsi] detached\n"); fflush(0); }

static void onMessage(const u8* pl, u32 len) {
    u16 dst, fkt; u8 fb, inst, op; u32 n; const u8* d;
    if (!pl || len < 32) return;      /* pointer and length always checked */
    dst = r16(pl + 12); fb = pl[16]; inst = pl[17]; fkt = r16(pl + 18); op = pl[20];
    n = r32(pl + 28); d = pl + 32;
    if (n > len - 32) return;          /* never read past the buffer */
    if (n > 64) n = 64;                /* defensive cap on the data we log/use */
    if (fb != TILE_FB || inst != TILE_INST || dst != g_dev || op != OP_SET) return;
    printf("[rx] FB 24.71 fkt 0x%03x Set from 0x%04x\n", fkt, r16(pl + 14));
    hex("[rx] data", d, n);
    if (fkt == FKT_NOTIF && n == 5 && d[0] == 1) {
        u16 f = (d[3] << 8) | d[4];
        g_ctrl = (d[1] << 8) | d[2];
        g_subscribed++;
        printf("[rx] iDrive (0x%04x) subscribed to function 0x%03x\n", g_ctrl, f); fflush(0);
        if (f == FKT_STATE) publish(1);
        else if (f == FKT_DEVINFO && g_name[0]) { g_subDev = 1; sendDevInfo(); }
        else {
            if (f == FKT_DEVINFO) g_subDev = 1;      /* no name yet: Error now, Status as soon as it is known */ u8 e[4]; e[0] = 0x20; e[1] = 0x10; e[2] = d[3]; e[3] = d[4]; sendMsg(FKT_NOTIF, OP_ERROR, e, 4); }
        return;
    }
    if (fkt == FKT_PRESS && n == 1) {
        g_presses++;
        printf("[tile] pressed: %s\n", d[0] == 0 ? "main-menu tile" : "Media/Radio entry");
        fflush(0);
        sendShow();
        return;
    }
}

static void onData(void* self, void* is) {
    const char* s = (const char*)is;
    u32 id, len; const u8* pl;
    g_callbacks++;
    if (!g_attached) return;          /* nothing is processed while detached */
    if (s) {
        id = *(const u32*)(s + 0x48);
        pl = *(const u8* const*)(s + 0x10); len = *(const u32*)(s + 0x08);
        if (pl) {
            if (id == 0x80000000u && len >= 6) {
                g_client = r32(pl); g_dev = r16(pl + 4);
                printf("[rx] registered: client=%u device=0x%04X%s\n", g_client, g_dev,
                       g_client == 0xffffffffu ? " (REFUSED)" : "");
                fflush(0);
                if (g_client != 0xffffffffu) { setNotif(g_cli, 0xC0000000u); g_regDone = 1; }
                else g_errors++;
            } else if (id == 0x80000001u) {
                onMessage(pl, len);
            }
        }
    }
    poll();
}

static void* thr(void* a) { connStart(g_conn); printf("[dsi] start() returned\n"); fflush(0); return 0; }

static void onSignal(int sig) { g_stop = 1; }

/* Fatal signal (crash) -> writes the marker /var/opt/aa-tile/CRASHED and exits AT ONCE, without a core dump.
 * At the next boot the launcher sees CRASHED and never starts it again. Async-signal-safe calls only.
 * QNX signal numbers: 4 ILL, 6 ABRT, 7 EMT (Linux style would be BUS), 8 FPE, 10 BUS, 11 SEGV.
 * QNX flags: O_WRONLY 1, O_CREAT 0x100, O_TRUNC 0x200. If the folder does not exist (manual run) nothing is written. */
static void onFatal(int sig) {
    char m[48]; int i = 0, fd; const char* p = "aa-tile crash, signal ";
    while (*p) m[i++] = *p++;
    m[i++] = (char)('0' + (sig / 10) % 10); m[i++] = (char)('0' + sig % 10); m[i++] = '\n';
    fd = open("/var/opt/aa-tile/CRASHED", 1 | 0x100 | 0x200, 0644);
    if (fd >= 0) { write(fd, m, (unsigned)i); close(fd); }
    _exit(9);
}

int main(int argc, char** argv) {
    void* lib = 0; void** vt; pthread_t t; int i, secs = 0, ticks;
    static const char* names[] = { "/opt/sys/lib/libsys_dsi_colibry.cpp-ne.so.8",
        "/fs/sda0/opt/sys/lib/libsys_dsi_colibry.cpp-ne.so.8", "libsys_dsi_colibry.cpp-ne.so.8", 0 };
    if (argc > 1 && !strcmp(argv[1], "always")) g_always = 1;
    if (argc > 2) secs = (int)strtoul(argv[2], 0, 10);
    printf("nbt-aa-tile " AA_TILE_VERSION " (mode %s, %s) - works with any nbt-aad that has the control port and state file\n",
           g_always ? "always" : "follow", secs ? "timed" : "until Ctrl+C"); fflush(0);
    signal(SIGINT, onSignal); signal(SIGTERM, onSignal);
    signal(4, onFatal); signal(6, onFatal); signal(7, onFatal);
    signal(8, onFatal); signal(10, onFatal); signal(11, onFatal);
    for (i = 0; names[i] && !lib; ++i) { lib = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL); printf("[dsi] dlopen %s -> %s\n", names[i], lib ? "OK" : dlerror()); }
    if (!lib) return 1;
    connCtor = (FnConnCtor)need(lib, "_ZN14CDSIConnectionC1Ev");
    connAdd = (FnConnAdd)need(lib, "_ZN14CDSIConnection3addER10CDSIClient");
    connStart = (FnConnStart)need(lib, "_ZN14CDSIConnection5startEv");
    cliCtor = (FnCliCtor)need(lib, "_ZN10CDSIClientC1EPKcS1_ii");
    setNotif = (FnSetNotif)need(lib, "_ZN10CDSIClient15setNotificationEj");
    streamCtor = (FnStreamCtor)need(lib, "_ZN11CDSIOStreamC1ER11CDSIChannelP13CDSITCPSocketiN3DSI11RequestTypeENS4_7CommandEjRK8SPartyIDS9_i");
    streamWrite = (FnStreamWrite)need(lib, "_ZN11CDSIOStream5writeEPKvj");
    streamSend = (FnStreamSend)need(lib, "_ZN11CDSIOStream4sendEi");
    streamDtor = (FnStreamDtor)need(lib, "_ZN11CDSIOStreamD1Ev");
    vtable = need(lib, "_ZTV10CDSIClient");
    if (!connCtor || !connAdd || !connStart || !cliCtor || !setNotif || !streamCtor || !streamWrite || !streamSend || !streamDtor || !vtable) return 1;
    g_conn = calloc(1, 0x8c + 64); g_cli = (char*)calloc(1, 0x14c + 64);
    if (!g_conn || !g_cli) return 1;
    connCtor(g_conn);
    cliCtor(g_cli, "DSYSMOSTServer", "MOSTSubSystem", 4, 5);
    vt = (void**)calloc(32, sizeof(void*));
    memcpy(vt, (char*)vtable + 8, 32 * sizeof(void*));
    vt[3] = (void*)onAttached; vt[4] = (void*)onDetached; vt[7] = (void*)onData;
    *(void***)g_cli = vt;
    printf("[dsi] add -> %d\n", connAdd(g_conn, g_cli)); fflush(0);
    if (pthread_create(&t, 0, thr, 0) != 0) { printf("[dsi] thread FAILED\n"); return 1; }
    for (ticks = 0; !g_stop; ++ticks) {          /* one round every 250 ms */
        usleep(250000);
        g_tick = ticks;
        if (secs && ticks >= secs * 4) g_stop = 1;
        watchName(ticks);
        if (ticks % 40 == 0)
            printf("[state] callbacks=%d subscriptions=%d presses=%d shown=%d iDrive=0x%04x names=%d\n",
                   g_callbacks, g_subscribed, g_presses, g_shown, g_ctrl, g_names), fflush(0);
    }
    printf("[tile] stopping: waiting for a callback to hide the tile (max 3 s)\n"); fflush(0);
    for (i = 0; i < 30 && !g_done && g_attached; ++i) usleep(100000);
    printf("RESULT: attached=%d registered=%d device=%d subscriptions=%d presses=%d callbacks=%d clean=%d errors=%d\n",
           g_attached, g_regDone, g_devDone, g_subscribed, g_presses, g_callbacks, g_done, g_errors);
    fflush(0);
    if (!g_regDone) exit(4);
    exit(g_subscribed ? 0 : 2);
    return 0;
}
