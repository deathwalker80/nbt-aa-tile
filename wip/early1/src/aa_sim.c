/*
 * aa-sim - test tool for nbt-aa-tile 5-early1. It plays nbt-aad's part WITHOUT a phone: it writes
 * /dev/shmem/nbt-aad-state and /dev/shmem/nbt-aad-media the way nbt-aad writes them (one record written over the
 * old bytes, no O_TRUNC) and reads aa-tile's log to see when the tile was shown or hidden.
 * It never talks to the iDrive, to MOST or to nbt-aad. Do not run it while the real nbt-aad is running: both
 * would write the same two files.
 *
 * Usage:  aa-sim <aa-tile log> <early|old|selfoff> [stress loops] [hammer writes]
 *   early   = aa-tile was started normally: the tile must come at the media rewrite, before "connected"
 *   old     = aa-tile was started with "noearly": the tile must come at "connected" only (build 5 behaviour)
 *   selfoff = aa-tile was started normally: only the test that the early show switches itself off (run it on a
 *             freshly started aa-tile, it leaves the early show off)
 * aa-sim only reads aa-tile's log; its own lines go to its standard output.
 * Exit: 0 all checks passed, 1 at least one FAIL, 3 the tile never published (iDrive did not subscribe), 2 usage.
 */
#ifdef AA_HOST_TEST
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#define SHM_DIR    "/tmp/aa-early-shm/"
#define O_WR_CREAT (O_WRONLY | O_CREAT)
#else
int printf(const char*, ...); int sprintf(char*, const char*, ...); int fflush(void*);
void* memset(void*, int, unsigned); void* memcpy(void*, const void*, unsigned);
unsigned strlen(const char*); int strcmp(const char*, const char*); int strncmp(const char*, const char*, unsigned);
unsigned long strtoul(const char*, char**, int); int usleep(unsigned); void exit(int);
int open(const char*, int, ...); int read(int, void*, unsigned); int write(int, const void*, unsigned);
int close(int); long lseek(int, long, int); int unlink(const char*);
#define SHM_DIR    "/dev/shmem/"
#define O_WR_CREAT (1 | 0x100)           /* QNX: O_WRONLY 1, O_CREAT 0x100 */
#define O_TRUNC    0x200                 /* QNX: O_TRUNC 01000 */
#endif
#define STATE_FILE SHM_DIR "nbt-aad-state"
#define MEDIA_FILE SHM_DIR "nbt-aad-media"

static const char* g_log;                /* aa-tile's log */
static long g_off;                       /* bytes of it already read */
static int g_early;                      /* 1 = early show expected */
static int g_pass, g_fail;
static int g_stateGone, g_mediaGone;      /* set after unlink(): the next write starts a new file */
static int g_shown = -1;                 /* tile as the log says: -1 unknown, 0 hidden, 1 shown */
static int g_nShown, g_nHidden, g_nEarly, g_nOff, g_nUnknownRec, g_nTakenBack;   /* lines seen since resetCounts() */
static int g_latShowMin = 1 << 30, g_latShowMax, g_latShowSum, g_latShowN;
static int g_latHideMin = 1 << 30, g_latHideMax, g_latHideSum, g_latHideN;

/* sum / n without the compiler's division helper (not in the head unit's libc under that name) */
static int avg(int sum, int n) { int q = 0; if (n <= 0 || sum < 0) return 0; while (sum >= n) { sum -= n; q++; } return q; }

static void ms(int n) { while (n > 0) { int k = n > 500 ? 500 : n; usleep((unsigned)k * 1000u); n -= k; } }

static void mark(const char* text) { printf("[sim] %.180s\n", text); fflush(0); }

static void check(int ok, const char* what) {
    char b[200];
    if (ok) g_pass++; else g_fail++;
    sprintf(b, "%s: %.170s", ok ? "PASS" : "FAIL", what);
    mark(b);
}

/* A record of the same length as the one before is written over the old bytes with no O_TRUNC, which is what
 * nbt-aad does (its records keep their length between sessions). Another length: the file is cut first. */
static int writeRec(const char* path, const char* data, unsigned n) {
    static unsigned lastState = 0xffffffffu, lastMedia = 0xffffffffu;
    unsigned* last = !strcmp(path, STATE_FILE) ? &lastState : &lastMedia;
    if (g_stateGone) { lastState = 0xffffffffu; g_stateGone = 0; }      /* the file was removed: start again */
    if (g_mediaGone) { lastMedia = 0xffffffffu; g_mediaGone = 0; }
    int fd = open(path, *last == n ? O_WR_CREAT : (O_WR_CREAT | O_TRUNC), 0666), w;
    if (fd < 0) { *last = 0xffffffffu; return 0; }
    w = n ? write(fd, data, n) : 0;
    close(fd);
    *last = n;
    return w == (int)n;
}


static void setState(const char* word) {
    char rec[40]; int n = sprintf(rec, "%-11.11s %10d %d\n", word, 4242, 0);
    writeRec(STATE_FILE, rec, (unsigned)n);
}

static void mediaRewrite(void) {
    static const char rec[] = "state=unknown\nsource=\nsong=\nartist=\nalbum=\nplaylist=\npos=0\ndur=0\n"
                              "shuffle=0\nrepeat=0\nrepeatone=0\nart=0\nhave=0\n";
    writeRec(MEDIA_FILE, rec, sizeof(rec) - 1);
}

static int has(const char* line, const char* key) {
    unsigned k = strlen(key), i, n = strlen(line);
    for (i = 0; i + k <= n; ++i) if (!strncmp(line + i, key, k)) return 1;
    return 0;
}

/* Reads the new complete lines of aa-tile's log and counts what matters. */
static void scan(void) {
    static char buf[8192]; static char line[512]; static unsigned ll;
    int fd, n, i;
    fd = open(g_log, 0);
    if (fd < 0) return;
    if (lseek(fd, g_off, 0) < 0) { close(fd); return; }
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        g_off += n;
        for (i = 0; i < n; ++i) {
            char c = buf[i];
            if (c != '\n') { if (ll < sizeof(line) - 1) line[ll++] = c; continue; }
            line[ll] = 0; ll = 0;
            if (has(line, "[tile] SHOWN")) { g_nShown++; g_shown = 1; if (has(line, "(early")) g_nEarly++; }
            else if (has(line, "[tile] hidden")) { g_nHidden++; g_shown = 0; }
            else if (has(line, "[tile] tile hidden and device unregistered")) { g_shown = 0; }
            else if (has(line, "[early] OFF")) g_nOff++;
            else if (has(line, "not a record this build knows")) g_nUnknownRec++;
            else if (has(line, "tile taken back")) g_nTakenBack++;
        }
    }
    close(fd);
}

static void resetCounts(void) { scan(); g_nShown = g_nHidden = g_nEarly = g_nUnknownRec = g_nTakenBack = 0; }

/* Waits until the log says shown (want 1) or hidden (want 0). Returns the ms it took, -1 if it did not happen. */
static int waitTile(int want, int maxMs) {
    int t = 0;
    for (;;) {
        scan();
        if (g_shown == want) return t;
        if (t >= maxMs) return -1;
        ms(50); t += 50;
    }
}

static void noteShow(int t) { if (t < 0) return; if (t < g_latShowMin) g_latShowMin = t; if (t > g_latShowMax) g_latShowMax = t; g_latShowSum += t; g_latShowN++; }
static void noteHide(int t) { if (t < 0) return; if (t < g_latHideMin) g_latHideMin = t; if (t > g_latHideMax) g_latHideMax = t; g_latHideSum += t; g_latHideN++; }

/* For 'forMs' nothing may be published: no SHOWN line and no hidden line. */
static void expectQuiet(int forMs, const char* what) {
    int s0, h0; char b[160];
    scan(); s0 = g_nShown; h0 = g_nHidden;
    ms(forMs); scan();
    sprintf(b, "%.90s: nothing published for %d ms (new SHOWN %d, new hidden %d)", what, forMs, g_nShown - s0, g_nHidden - h0);
    check(g_nShown == s0 && g_nHidden == h0, b);
}

static void toIdle(const char* tag) {
    int t; char b[160];
    setState("idle");
    t = waitTile(0, 3000); noteHide(t);
    sprintf(b, "%.60s: hidden %d ms after idle", tag, t);
    check(t >= 0, b);
}

/* One normal connection. mediaDelayMs = time between "connecting" and the phone's connection. */
static void normal(const char* tag, int mediaDelayMs, int expectEarly) {
    char b[200]; int t;
    sprintf(b, "---- %.40s: idle -> connecting -> (%d ms) media rewrite -> connected -> idle", tag, mediaDelayMs); mark(b);
    setState("idle"); waitTile(0, 3000); resetCounts();
    setState("connecting");
    sprintf(b, "%.40s: connecting, phone not in yet", tag);
    expectQuiet(mediaDelayMs, b);
    mediaRewrite();
    if (expectEarly) {
        t = waitTile(1, 3000); noteShow(t);
        sprintf(b, "%.40s: SHOWN %d ms after the media rewrite (early lines %d)", tag, t, g_nEarly);
        check(t >= 0 && g_nEarly >= 1, b);
        ms(2500);
        setState("connected");
        sprintf(b, "%.40s: connected after an early show", tag);
        expectQuiet(1500, b);
    } else {
        sprintf(b, "%.40s: media rewritten, tile must wait for connected", tag);
        expectQuiet(2500, b);
        setState("connected");
        t = waitTile(1, 3000); noteShow(t);
        sprintf(b, "%.40s: SHOWN %d ms after connected (early lines %d)", tag, t, g_nEarly);
        check(t >= 0 && g_nEarly == 0, b);
        ms(1000);
    }
    toIdle(tag);
}

int main(int argc, char** argv) {
    char b[200]; int i, t, loops = 300, hammer = 3000, s0, h0, off0;
    int selfoff;
    if (argc < 3 || (strcmp(argv[2], "early") && strcmp(argv[2], "old") && strcmp(argv[2], "selfoff"))) {
        printf("usage: aa-sim <aa-tile log> <early|old|selfoff> [stress loops] [hammer writes]\n"); return 2;
    }
    g_log = argv[1]; g_early = strcmp(argv[2], "old") != 0; selfoff = !strcmp(argv[2], "selfoff");
    if (argc > 3) loops = (int)strtoul(argv[3], 0, 10);
    if (argc > 4) hammer = (int)strtoul(argv[4], 0, 10);
    sprintf(b, "aa-sim 1 for nbt-aa-tile 5-early1, mode %s, expecting %s, stress %d loops, hammer %d writes", argv[2],
            g_early ? "EARLY show" : "OLD behaviour (connected only)", loops, hammer); mark(b);

    /* start: files as nbt-aad leaves them between sessions, then wait for the tile's first publish */
    setState("idle"); mediaRewrite();
    t = waitTile(0, 60000);
    if (t < 0) { mark("ABORT: aa-tile published nothing in 60 s (the iDrive did not subscribe): nothing can be tested"); return 3; }
    ms(3000); scan();                              /* lets the 1.5 s self test finish */
    sprintf(b, "aa-tile says: early show %s", g_nOff ? "OFF" : "on (no OFF line)"); mark(b);
    check(g_early ? g_nOff == 0 : g_nOff >= 1, g_early ? "start: early show is on" : "start: early show is off");
    ms(1200);                                      /* a later rewrite then always lands in another second */

    if (selfoff) { normal("A0 normal 3 s", 3000, 1); goto self_off; }

    /* A - normal connections with the delays seen in the car logs */
    normal("A1 normal 3 s", 3000, g_early);
    normal("A2 normal 8 s", 8000, g_early);
    normal("A3 normal 14 s", 14000, g_early);

    /* B - attempt that fails: connecting for 10 s, the phone never comes in */
    mark("---- B: connecting 10 s without media rewrite, then idle (failed attempt)");
    resetCounts(); setState("connecting"); expectQuiet(10000, "B failed attempt"); setState("idle");
    expectQuiet(1500, "B back to idle");

    /* C - the sub-second flickers of the car logs */
    mark("---- C: 20 flickers connecting -> idle, 20 ms apart");
    resetCounts();
    for (i = 0; i < 20; ++i) { setState("connecting"); ms(20); setState("idle"); ms(100); }
    expectQuiet(1500, "C flickers");

    /* D - first session after boot: nbt-aad-media does not exist until the phone connects */
    mark("---- D: nbt-aad-media missing, created when the phone connects");
    unlink(MEDIA_FILE); g_mediaGone = 1; ms(1200); resetCounts();
    setState("connecting"); expectQuiet(2000, "D connecting, no media file");
    mediaRewrite();
    if (g_early) { t = waitTile(1, 3000); noteShow(t); sprintf(b, "D: SHOWN %d ms after the file appeared", t); check(t >= 0, b); ms(2000); setState("connected"); ms(1000); }
    else { expectQuiet(2000, "D media created, old behaviour"); setState("connected"); t = waitTile(1, 3000); sprintf(b, "D: SHOWN %d ms after connected", t); check(t >= 0, b); ms(1000); }
    toIdle("D");

    /* E - a record this build does not know (a later nbt-aad with another format) */
    mark("---- E: media rewritten with an unknown record: wait for connected");
    ms(1200); resetCounts();
    setState("connecting"); ms(1000);
    writeRec(MEDIA_FILE, "hello=1\nversion=99\n", 19);
    expectQuiet(3000, "E unknown media record");
    if (g_early) { scan(); check(g_nUnknownRec >= 1, "E: aa-tile logged the unknown record"); }
    setState("connected"); t = waitTile(1, 3000); sprintf(b, "E: SHOWN %d ms after connected", t); check(t >= 0, b); ms(1000);
    toIdle("E"); mediaRewrite(); ms(1200);

    /* F - state file contents this build does not know, and no state file */
    mark("---- F: unknown / broken state file contents");
    resetCounts();
    setState("starting"); ms(500); setState("connectedX"); ms(500); setState("connectingabc"); ms(500);
    writeRec(STATE_FILE, "", 0); ms(500);
    { static char junk[4096]; memset(junk, 'c', sizeof(junk)); writeRec(STATE_FILE, junk, sizeof(junk)); ms(500); }
    writeRec(STATE_FILE, "\n\n\n", 3); ms(500);
    writeRec(STATE_FILE, "CONNECTED 1 0\n", 14); ms(500);
    unlink(STATE_FILE); g_stateGone = 1; ms(500); mediaRewrite(); ms(500);
    expectQuiet(1500, "F unknown state words, empty file, 4 KB of junk, capitals, no file");
    setState("idle"); ms(1200);

    /* G - phone connects in the same instant "connecting" appears: early or not, the tile must be there at connected */
    mark("---- G: connecting and media rewrite at the same instant");
    resetCounts(); setState("connecting"); mediaRewrite(); ms(3000); scan();
    sprintf(b, "G: 3 s later the tile is %s (both are accepted)", g_shown == 1 ? "shown" : "hidden"); mark(b);
    setState("connected"); t = waitTile(1, 3000); sprintf(b, "G: shown at connected at the latest (%d ms)", t); check(t >= 0, b); ms(1000);
    toIdle("G"); ms(1200);

    /* H - phone connects, the session never becomes active: the early show is taken back after 15 s */
    mark("---- H: early show, then connecting for 20 s without connected");
    resetCounts(); setState("connecting"); ms(1000); mediaRewrite();
    if (g_early) {
        t = waitTile(1, 3000); sprintf(b, "H: SHOWN %d ms after the media rewrite", t); check(t >= 0, b);
        t = waitTile(0, 20000); sprintf(b, "H: taken back %d ms later (15 s expected)", t); check(t >= 12000 && t <= 18000, b);
        expectQuiet(3000, "H after the tile was taken back");
    } else expectQuiet(20000, "H old behaviour, connecting 20 s");
    setState("connected"); t = waitTile(1, 3000); sprintf(b, "H: SHOWN %d ms after connected", t); check(t >= 0, b); ms(1000);
    toIdle("H"); ms(1200);
    normal("H2 normal after a take-back", 3000, g_early);

    /* S - stress: fast connections one after the other. One SHOWN and one hidden per loop, never more. */
    sprintf(b, "---- S: stress, %d fast connections (1.7 s each)", loops); mark(b);
    resetCounts();
    for (i = 0; i < loops; ++i) {
        setState("connecting"); ms(300); mediaRewrite(); ms(600); setState("connected"); ms(400); setState("idle"); ms(400);
        if (i % 50 == 49) { scan(); sprintf(b, "S: loop %d, SHOWN %d hidden %d early %d OFF %d", i + 1, g_nShown, g_nHidden, g_nEarly, g_nOff); mark(b); }
    }
    ms(2000); scan();
    sprintf(b, "S: %d loops -> SHOWN %d, hidden %d (early %d)", loops, g_nShown, g_nHidden, g_nEarly);
    check(g_nShown == loops && g_nHidden == loops, b);
    check(g_early ? g_nOff == 0 : 1, "S: early show still on after the stress");

    /* X - hammer: state and media rewritten every 5 ms in an order nbt-aad never produces */
    sprintf(b, "---- X: hammer, %d writes 5 ms apart", hammer); mark(b);
    resetCounts(); off0 = g_nOff;
    for (i = 0; i < hammer; ++i) {
        switch (i % 7) {
            case 0: setState("connecting"); break;
            case 1: mediaRewrite(); break;
            case 2: setState("idle"); break;
            case 3: setState("connected"); break;
            case 4: writeRec(STATE_FILE, "", 0); break;
            case 5: writeRec(MEDIA_FILE, "x", 1); break;
            default: setState("connecting"); mediaRewrite(); break;
        }
        usleep(5000);
    }
    setState("idle"); mediaRewrite();
    t = waitTile(0, 5000); scan();
    sprintf(b, "X: after the hammer the tile is hidden (%d ms), SHOWN %d hidden %d, OFF lines %d", t, g_nShown, g_nHidden, g_nOff - off0);
    check(t >= 0, b);
    ms(1500);
    normal("X2 normal after the hammer", 3000, g_early && g_nOff == 0);

    goto done;

    /* I - a later nbt-aad that rewrites the media file all the time while connecting: 3 early shows that lead
     *     nowhere must switch the early show off, and from then on the tile behaves as build 5. Mode selfoff only. */
self_off:
    {
        mark("---- I: media rewritten every 300 ms while connecting, 3 times: early show must switch itself off");
        for (i = 0; i < 3; ++i) {
            int k;
            ms(1200); resetCounts(); s0 = g_nShown; h0 = g_nHidden;
            setState("connecting");
            for (k = 0; k < 60; ++k) { ms(300); mediaRewrite(); }          /* 18 s */
            scan();
            sprintf(b, "I%d: 18 s of rewrites -> SHOWN %d, hidden %d, taken back %d, OFF %d", i + 1, g_nShown - s0, g_nHidden - h0, g_nTakenBack, g_nOff);
            check(g_nShown - s0 == 1 && g_nHidden - h0 == 1, b);
            setState("idle"); ms(800);
        }
        scan(); check(g_nOff >= 1, "I: aa-tile switched the early show off after 3 in a row");
        ms(1200);
        normal("I2 normal after the switch-off (old behaviour)", 3000, 0);
    }

done:
    setState("idle"); mediaRewrite();
    sprintf(b, "latency SHOWN: n=%d min=%d avg=%d max=%d ms; hidden: n=%d min=%d avg=%d max=%d ms (50 ms steps)",
            g_latShowN, g_latShowN ? g_latShowMin : 0, avg(g_latShowSum, g_latShowN), g_latShowMax,
            g_latHideN, g_latHideN ? g_latHideMin : 0, avg(g_latHideSum, g_latHideN), g_latHideMax); mark(b);
    sprintf(b, "RESULT: %d PASS, %d FAIL", g_pass, g_fail); mark(b);
    return g_fail ? 1 : 0;
}
