/*------------------------------------------------------------------------------
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileType: SOURCE
 * SPDX-FileCopyrightText: (c) 2026, ThinkElastic <Think@Elastic.com>
 *------------------------------------------------------------------------------*/
/* Training build only (make PGO_TRAIN=1, see pgo/README.txt). The end of a timedemo is a call of exit(). The linker
 * wraps it (LDFLAGS), so no source file of the game changes: it first prints every unit's counters to the console as
 * hex lines "PGO <hex>". -fprofile-info-section=gcov_info makes the linker provide the list of units, libgcov's
 * __gcov_info_to_gcda writes the stream that gcov-tool merge-stream reads. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
struct gcov_info;
extern const struct gcov_info *const __start_gcov_info[], *const __stop_gcov_info[];
void __gcov_info_to_gcda(const struct gcov_info *, void (*)(const char *, void *), void (*)(const void *, unsigned, void *), void *(*)(unsigned, void *), void *);
void __gcov_filename_to_gcfn(const char *, void (*)(const void *, unsigned, void *), void *);
#define NI __attribute__((no_profile_instrument_function, noinline))
static unsigned char line[256]; static unsigned fill; static unsigned long total;
static NI void flush_line(void)
{
    static const char d[] = "0123456789abcdef"; static char t[4 + 512 + 2]; unsigned n = 4;
    if (!fill) return;
    t[0] = 'P'; t[1] = 'G'; t[2] = 'O'; t[3] = ' ';
    for (unsigned i = 0; i < fill; i++) { t[n++] = d[line[i] >> 4]; t[n++] = d[line[i] & 15]; }
    t[n++] = '\n'; fill = 0;
    for (unsigned o = 0; o < n; ) { int r = write(1, t + o, n - o); if (r <= 0) break; o += (unsigned)r; }
}
static NI void put(const void *p, unsigned n, void *a) { const unsigned char *c = p; (void)a; total += n; while (n--) { line[fill++] = *c++; if (fill == sizeof line) flush_line(); } }
static NI void name(const char *f, void *a) { __gcov_filename_to_gcfn(f, put, a); }
static NI void *get(unsigned n, void *a) { (void)a; return malloc(n); }
_Noreturn void __real_exit(int);
_Noreturn NI void __wrap_exit(int code)
{
    static int once; unsigned units = 0; char t[64];
    if (!once++) {
        fflush(stdout); fflush(stderr);
        for (const struct gcov_info *const *p = __start_gcov_info; p != __stop_gcov_info; p++) { __gcov_info_to_gcda(*p, name, put, get, 0); units++; }
        flush_line(); int n = snprintf(t, sizeof t, "PGO_END units=%u bytes=%lu\n", units, total); write(1, t, (unsigned)n);
    }
    __real_exit(code);
}
