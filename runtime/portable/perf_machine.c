/* perf_machine.c: the machine line of game.log's [perf] lines (d3d9.c logs the frame rates). */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gthread.h"
#include "runtime.h"

/* The CPU's name and the machine's memory, once in game.log (the per-minute [perf] line): a
 * player's bug report then says what hardware its frame rates came from. */
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#if defined(_WIN32)
#include <windows.h>
#endif
void perf_log_machine(void)
{
    char cpu[64] = "?";
#if defined(__x86_64__) || defined(__i386__)
    unsigned r[12] = { 0 };
    if (__get_cpuid(0x80000000u, &r[0], &r[1], &r[2], &r[3]) && r[0] >= 0x80000004u)
    {
        for (unsigned i = 0; i < 3; i++)
            __get_cpuid(0x80000002u + i, &r[i * 4], &r[i * 4 + 1], &r[i * 4 + 2], &r[i * 4 + 3]);
        memcpy(cpu, r, 48);
        cpu[48] = 0;
    }
#elif defined(__APPLE__)
    size_t n = sizeof cpu - 1;
    if (sysctlbyname("machdep.cpu.brand_string", cpu, &n, NULL, 0) != 0)
        strcpy(cpu, "?");
#endif
    const char* c = cpu;
    while (*c == ' ')
        c++;
    unsigned long long mem_mb = 0;
    unsigned threads = 0;
#if defined(_WIN32)
    MEMORYSTATUSEX ms = { sizeof ms };
    if (GlobalMemoryStatusEx(&ms))
        mem_mb = ms.ullTotalPhys >> 20;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    threads = si.dwNumberOfProcessors;
#elif defined(__APPLE__)
    uint64_t mem = 0;
    size_t mn = sizeof mem;
    if (sysctlbyname("hw.memsize", &mem, &mn, NULL, 0) == 0)
        mem_mb = mem >> 20;
    int nc = 0;
    size_t cn = sizeof nc;
    if (sysctlbyname("hw.logicalcpu", &nc, &cn, NULL, 0) == 0)
        threads = (unsigned)nc;
#endif
    rt_log("[perf] machine: %s, %u threads, %llu MB memory; main loop %s, pipelined pacing %s\n", c, threads, mem_mb,
        gt_parallel() ? "beside the guest lock" : "under the guest lock", getenv("XIVLEGACY_PACEPIPE") && *getenv("XIVLEGACY_PACEPIPE") == '0' ? "off" : "on when the main loop is beside");
}
