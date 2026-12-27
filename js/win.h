/* What jsc.c needs from Windows before anything else: names, the clock, where the program lies. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define strdup _strdup
/* The sampling profiler and the thread that gives memory back are not reached by name here. */
#define dlsym(where, name) NULL
static int counts_all(void) { return 0; }
static void setenv(const char *k, const char *v, int over) { if (over || !getenv(k)) _putenv_s(k, v); }
static double clock_now(void) { static LARGE_INTEGER per; LARGE_INTEGER t; if (!per.QuadPart) QueryPerformanceFrequency(&per); QueryPerformanceCounter(&t); return (double)t.QuadPart / per.QuadPart; }
static void *room_for(size_t n) { return VirtualAlloc(NULL, n, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); }
/* Where this program lies, with `/` between the folders as everywhere in the engine. Gives the length, or 0. */
uint64_t kjs_program(char *out, size_t n) {
    static wchar_t at[32768]; DWORD k = GetModuleFileNameW(NULL, at, 32768); if (!k || k == 32768) return 0;
    for (DWORD i = 0; i < k; i++) if (at[i] == '\\') at[i] = '/';
    int m = WideCharToMultiByte(CP_UTF8, 0, at, k, out, n, NULL, NULL); return m > 0 ? m : 0;
}
