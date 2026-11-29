// docs/872: freestanding 32-bit Linux host test of replandedupe-core.h and replandedupe.cpp without Windows, Wine or a libc
// (replandedupe-test.h is included as is). Build and run on Linux (32-bit):
//   clang++ -m32 -O1 -ffreestanding -nostdlib -fno-exceptions -fno-rtti -fno-stack-protector -static -Wno-everything \
//     -o /tmp/rd-host-pr2 native/ts3native/replandedupe-host-test.cpp && /tmp/rd-host-pr2; echo $?
//   0 = pass; else 1 and "assert line N" on stderr.
#define REPLANDEDUPE_HOST_TEST
#define __declspec(x) __attribute__((aligned(16)))
#define __fastcall
#define __cdecl
#define __try
#define __except(x) if (0)
#define EXCEPTION_EXECUTE_HANDLER 0
#define NULL 0
#define TS3A(x) (x)

#include <stdint.h>

typedef unsigned long DWORD;
typedef long LONG;
typedef long long LONGLONG;
typedef unsigned long long ULONGLONG;
typedef unsigned char u8;
typedef uint64_t u64;
union LARGE_INTEGER { LONGLONG QuadPart; };
struct SRWLOCK { int dummy; };
#define SRWLOCK_INIT {0}

extern "C" void* memset(void* d, int c, unsigned int n) {
    volatile unsigned char* p = (unsigned char*)d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
extern "C" void* memcpy(void* d, const void* s, unsigned int n) {
    volatile unsigned char* p = (unsigned char*)d;
    const unsigned char* q = (const unsigned char*)s;
    while (n--) *p++ = *q++;
    return d;
}
extern "C" int memcmp(const void* a, const void* b, unsigned int n) {
    const unsigned char* p = (const unsigned char*)a;
    const unsigned char* q = (const unsigned char*)b;
    while (n--) {
        if (*p != *q) return (int)*p - (int)*q;
        p++, q++;
    }
    return 0;
}
static long Sys(long nr, long a, long b, long c) {
    long r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(nr), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}
[[noreturn]] static void Exit(long code) {
    Sys(1, code, 0, 0);
    __builtin_unreachable();
}
[[noreturn]] static void Fail(int line) {
    char b[32] = "assert line ";
    int at = 12;
    char d[12];
    int n = 0;
    do { d[n++] = (char)('0' + line % 10); line /= 10; } while (line);
    while (n) b[at++] = d[--n];
    b[at++] = '\n';
    Sys(4, 2, (long)b, at);
    Exit(1);
}
#define assert(x) do { if (!(x)) Fail(__LINE__); } while (0)
static int printf(const char*, ...) { return 0; }

static LONG InterlockedIncrement(volatile LONG* p) { return ++*p; }
static LONG InterlockedOr(volatile LONG* p, LONG v) { const LONG o = *p; *p = o | v; return o; }
static LONG InterlockedExchangeAdd(volatile LONG* p, LONG v) { const LONG o = *p; *p += v; return o; }
static void AcquireSRWLockShared(SRWLOCK*) {}
static void ReleaseSRWLockShared(SRWLOCK*) {}
static void AcquireSRWLockExclusive(SRWLOCK*) {}
static void ReleaseSRWLockExclusive(SRWLOCK*) {}

static ULONGLONG g_hostMs = 100000;
static ULONGLONG GetTickCount64() { return g_hostMs; }
static LARGE_INTEGER g_qpf = {1000000};
static void QueryPerformanceFrequency(LARGE_INTEGER* f) { f->QuadPart = 1000000; }
static void QueryPerformanceCounter(LARGE_INTEGER* c) { c->QuadPart = (LONGLONG)g_hostMs * 1000; }
static LONG UsSince(LARGE_INTEGER t0) { return (LONG)((LONGLONG)g_hostMs * 1000 - t0.QuadPart); }

// Minimal stand-ins for what replandedupe.cpp and replandedupe-test.h read from ts3native.cpp
enum { SL_W1 = 0, CAP_RD = 0 };
struct Ts3nCounters {
    LONG version;
    LONG snReady;
    LONG snIc[4];
    LONG snLeaf[2][2];
    LONG lhReady;
    LONG lhLotGen;
    LONG kdExMode;
    LONG kdScopeN;
    LONG kdRdHeld;
    LONG rdMode;
    LONG rdReady;
    LONG rdCalls[2];
    LONG rdUs[2];
    LONG rdNoKey;
    LONG rdFails[2];
    LONG rdRepN[3][3];
    LONG rdRepUs[3][3];
    LONG rdInval[4];
    LONG rdWould[2];
    LONG rdWouldSame[2];
    LONG rdWouldDiff[2];
    LONG rdServed;
    LONG rdServedUs;
    LONG fmMode;
    LONG fmCalls;
    LONG fmNoKey;
    LONG fmFails;
    LONG fmRep;
    LONG fmInval[4];
    LONG fmWould[2];
    LONG fmWouldSame[2];
    LONG fmWouldDiff[2];
    LONG fmServed;
    LONG fmServedUs;
};
static Ts3nCounters ts3native_counters = {};

static u64 Fnv(u64 h, DWORD v) { return (h ^ v) * 1099511628211ull; }
static u64 PrVec(u64 s, const u8* base, DWORD off, DWORD) {
    const DWORD a = *(const DWORD*)(base + off);
    const DWORD b = *(const DWORD*)(base + off + 4);
    return Fnv(Fnv(s, a), b);
}
static void PrVersions(DWORD* ver, DWORD* sver) {
    *sver = (DWORD)ts3native_counters.snIc[0];
    *ver = *sver + (DWORD)ts3native_counters.snLeaf[SL_W1][0];
}
typedef u8* (*OrRouteFn)(const void* rm, void* edx, DWORD handle);
static u8* const* g_orRmSlot = NULL;
static OrRouteFn g_orRoute = NULL;
static void* g_rgLock = NULL;
static LONG g_p4On = 0;
static bool RtQuietWorld(const void* lock) {
    if (!lock) return false;
    const u8* world = (const u8*)lock - 0x918;
    const u8* planner = *(const u8* const*)(world + 0x95C);
    const u8* wm = *(const u8* const*)(world + 0x964);
    if (!planner || !wm) return false;
    return planner[0x10E] == 0 && wm[0x1CC] == 0;
}
static bool SimLiveNow() { return true; }
static void CapFull(int) {}

static LONG t_hcJob = 0;
static LONG t_hcScope = 0;
static DWORD g_kdScopeH = 0;
static LONG g_kdScope = 0;
static void KdScopeSet(DWORD handle, LONG scope) { g_kdScopeH = handle, g_kdScope = scope, ts3native_counters.kdScopeN++; }
static void KdScopeClear(DWORD handle) { if (g_kdScopeH == handle) g_kdScopeH = 0; }
static LONG KdScopePeek(DWORD handle) { return handle && g_kdScopeH == handle ? g_kdScope : 0; }
static bool KdKnownUnseen(DWORD handle) {
    if (ts3native_counters.kdExMode != 1) return true;
    return t_hcScope ? t_hcScope == 2 : g_kdScopeH == handle && g_kdScope == 2;
}

#include "replandedupe.cpp"
#include "replandedupe-test.h"

static void TestHostCooldownExpiry() {
    // Deterministic clock-advance test of RdRun + ReplanFailBreaker cooldown expiry
    Ts3nCounters& k = ts3native_counters;
    Ts3nReplanDedupeExt& ext = ts3native_replandedupe_ext;
    static u8 world[0xA00], planner[0x200], wm[0x200];
    *(u8**)(world + 0x95C) = planner;
    *(u8**)(world + 0x964) = wm;
    static u8* rmPtr = g_rdtRm;
    g_orRmSlot = &rmPtr;
    g_orRoute = RdtRoute;
    g_rdFollowerPos = RdtFollowerPos;
    g_rdLotAt = RdtLotAt;
    g_rgLock = world + 0x918;
    k.snReady = 5;
    k.lhReady = 3;
    k.rdMode = 0;  // isolate circuit breaker from 500 ms dedupe
    g_rdtType = 16;
    g_rdtLotId = 0x1000000000003333ull;
    *(DWORD*)(g_rdtRoute + 0x40) = 77;
    *(u8**)(g_rdtRoute + 0xE0) = g_rdtRoute + 0xE0, *(u8**)(g_rdtRoute + 0xE4) = g_rdtRoute + 0xE0;
    *(u8**)(g_rdtRoute + 0x144) = g_rdtDs;
    *(u8**)(g_rdtDs + 0x18) = g_rdtDest + 4;
    *(u8**)(g_rdtDest + 4) = g_rdtDs + 0x18;
    memset(g_rdTab, 0, sizeof(g_rdTab));
    memset(&g_rdStamps, 0, sizeof(g_rdStamps));
    memset(&g_rdFb, 0, sizeof(g_rdFb));
    ext.perLotMode = 1;
    ext.fbMode = 2;
    ext.fbCooldownMs = 2500;
    ext.fbWindowMs = 5000;
    KdScopeSet(0x25000001, 2);  // unseen
    const float pt[3] = {1, 2, 3};
    u8 out[0x48];
    const DWORD p0 = g_rdtPlans;
    const LONG serv0 = ext.fbServed;
    g_hostMs = 200000;
    RdRun(3, out, 0x25000001, pt, RdtIc);  // strike 1
    g_hostMs = 200500;
    RdRun(3, out, 0x25000001, pt, RdtIc);  // strike 2 -> opens until 203000
    assert(g_rdtPlans == p0 + 2);
    g_hostMs = 202999;
    RdRun(3, out, 0x25000001, pt, RdtIc);  // 1 ms before expiry -> fast-failed!
    assert(g_rdtPlans == p0 + 2 && ext.fbServed == serv0 + 1);
    g_hostMs = 203000;
    RdRun(3, out, 0x25000001, pt, RdtIc);  // expired -> runs vanilla plan again!
    assert(g_rdtPlans == p0 + 3 && ext.fbServed == serv0 + 1);
    // Shadow mode (fbMode = 1) must NOT extend openUntilMs on repeated shadow hits
    memset(&g_rdFb, 0, sizeof(g_rdFb));
    ext.fbMode = 1;
    const LONG w0 = ext.fbWould, ag0 = ext.fbAgree;
    g_hostMs = 300000;
    RdRun(3, out, 0x25000001, pt, RdtIc);  // strike 1
    g_hostMs = 300500;
    RdRun(3, out, 0x25000001, pt, RdtIc);  // strike 2 -> opens until 303000
    g_hostMs = 302000;
    RdRun(3, out, 0x25000001, pt, RdtIc);  // shadow hit (fbWould++, fbAgree++); MUST NOT extend to 304500!
    assert(ext.fbWould == w0 + 1 && ext.fbAgree == ag0 + 1);
    g_hostMs = 303000;
    RdRun(3, out, 0x25000001, pt, RdtIc);  // original cooldown expired -> NOT a shadow hit
    assert(ext.fbWould == w0 + 1 && ext.fbAgree == ag0 + 1);
    KdScopeClear(0x25000001);
}

extern "C" [[noreturn]] __attribute__((force_align_arg_pointer)) void _start() {
    ts3native_counters.version = 912;
    TestReplanDedupe();
    TestHostCooldownExpiry();
    Exit(0);
}
