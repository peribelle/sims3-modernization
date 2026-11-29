// docs/874: host test of routequeue.cpp ([RouteAsync] PriorityLanes) and routequeue-core.h without Windows, Wine or a libc
// (routequeue-test.h is included as is). Build and run on Linux (32-bit):
//   clang++ -m32 -O1 -ffreestanding -nostdlib -fno-exceptions -fno-rtti -fno-stack-protector -static -Wno-everything \
//     -o /tmp/rq-host-pr4 native/ts3native/routequeue-host-test.cpp && /tmp/rq-host-pr4; echo $?
//   0 = pass; else 1 and "assert line N" (of routequeue-test.h) on stderr.
#define ROUTEQUEUE_HOST_TEST
#define __declspec(x)
#define NULL 0
typedef unsigned long DWORD;
typedef long LONG;
typedef long long LONGLONG;
typedef unsigned char u8;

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
static void Log(const char*, ...) {}

static LONG Clamp(LONG v, LONG lo, LONG hi) { return v < lo ? lo : v > hi ? hi : v; }
static unsigned GetPrivateProfileIntW(const wchar_t*, const wchar_t*, int def, const wchar_t*) { return (unsigned)def; }

#include "routequeue.cpp"
#include "routequeue-test.h"

extern "C" [[noreturn]] __attribute__((force_align_arg_pointer)) void _start() {
    TestRouteQueue();
    Exit(0);
}
