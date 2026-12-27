/* The calls of media.blood on Windows. A command runs in the shell that lies beside the program (lib/busybox.exe), so all of them read the same as on Linux. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <wchar.h>
/* A running command: our end of the pipe, its process, and the file its words lie in when they are too many for a command line. */
static struct { volatile LONG taken; HANDLE end, process; wchar_t *file; } runs[1024];

static wchar_t *widen(const char *s) { int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0); wchar_t *w = malloc((n + 1) * sizeof *w); MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n); return w; }
static const wchar_t *shell(void) {
    static wchar_t at[32768]; if (*at) return at;
    if (GetEnvironmentVariableW(L"BM_SHELL", at, 32768)) return at;
    DWORD k = GetModuleFileNameW(NULL, at, 32700); while (k && at[k - 1] != '\\' && at[k - 1] != '/') k--;
    wcscpy(at + k, L"lib\\busybox.exe"); return at;
}
/* A script on disk, for what does not fit into a command line. */
static wchar_t *put_aside(const char *cmd) {
    wchar_t dir[MAX_PATH + 1], *at = malloc((MAX_PATH + 1) * sizeof *at); DWORD done; HANDLE f;
    if (!GetTempPathW(MAX_PATH + 1, dir) || !GetTempFileNameW(dir, L"bm", 0, at) || (f = CreateFileW(at, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL)) == INVALID_HANDLE_VALUE) { free(at); return NULL; }
    WriteFile(f, cmd, (DWORD)strlen(cmd), &done, NULL); CloseHandle(f); return at;
}
int64_t popen(const char *cmd, const char *mode) {
    int k = 0, out = *mode == 'w'; while (k < 1024 && InterlockedCompareExchange(&runs[k].taken, 1, 0)) k++;
    if (k == 1024) return 0;
    wchar_t *file = strlen(cmd) > 14000 ? put_aside(cmd) : NULL, *words = file ? _wcsdup(file) : widen(cmd), *line = malloc((wcslen(words) * 2 + wcslen(shell()) + 32) * sizeof *line), *to = line;
    to += swprintf(to, wcslen(shell()) + 16, L"\"%ls\" sh %ls\"", shell(), file ? L"" : L"-c ");
    int slashes = 0;
    for (wchar_t *w = words; ; w++) {
        if (*w == '\\') { slashes++; continue; }
        for (int i = 0; i < (*w == '"' ? slashes * 2 + 1 : *w ? slashes : slashes * 2); i++) *to++ = '\\';
        slashes = 0; if (!*w) break;
        *to++ = *w;
    }
    *to++ = '"'; *to = 0; free(words);
    /* Only the command's own end is handed on. Any other process that began at the same moment would keep the pipe open. */
    HANDLE ours, theirs, r, w; int fine = CreatePipe(&r, &w, NULL, 1 << 20); ours = out ? w : r; theirs = out ? r : w;
    STARTUPINFOEXW s = { { sizeof s } }; PROCESS_INFORMATION p; SIZE_T size = 0; HANDLE list[3]; int n = 0; DWORD flags = EXTENDED_STARTUPINFO_PRESENT;
    HANDLE in = out ? theirs : GetStdHandle(STD_INPUT_HANDLE), to_out = out ? GetStdHandle(STD_OUTPUT_HANDLE) : theirs, bad = GetStdHandle(STD_ERROR_HANDLE);
    s.StartupInfo.dwFlags = STARTF_USESTDHANDLES; s.StartupInfo.hStdInput = in; s.StartupInfo.hStdOutput = to_out; s.StartupInfo.hStdError = bad;
    HANDLE all[3] = { in, to_out, bad };
    for (int i = 0; fine && i < 3; i++) { DWORD kind; if (!all[i] || all[i] == INVALID_HANDLE_VALUE || !GetHandleInformation(all[i], &kind)) continue;
        SetHandleInformation(all[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT); int had = 0; for (int j = 0; j < n; j++) had |= list[j] == all[i]; if (!had) list[n++] = all[i]; }
    InitializeProcThreadAttributeList(NULL, 1, 0, &size); s.lpAttributeList = malloc(size);
    fine = fine && InitializeProcThreadAttributeList(s.lpAttributeList, 1, 0, &size) && UpdateProcThreadAttribute(s.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list, n * sizeof *list, NULL, NULL)
        && CreateProcessW(shell(), line, NULL, NULL, TRUE, flags, NULL, NULL, &s.StartupInfo, &p);
    free(s.lpAttributeList); free(line); CloseHandle(theirs);
    if (!fine) { fprintf(stderr, "The shell %ls did not start (%lu)\n", shell(), GetLastError()); CloseHandle(ours); if (file) { DeleteFileW(file); free(file); } runs[k].taken = 0; return 0; }
    CloseHandle(p.hThread); runs[k].end = ours; runs[k].process = p.hProcess; runs[k].file = file; return k + 1;
}
int32_t pclose(int64_t file) {
    int k = (int)file - 1; DWORD how = 0; CloseHandle(runs[k].end); WaitForSingleObject(runs[k].process, INFINITE); GetExitCodeProcess(runs[k].process, &how); CloseHandle(runs[k].process);
    if (runs[k].file) { DeleteFileW(runs[k].file); free(runs[k].file); }
    runs[k].taken = 0; return (int32_t)how << 8;
}
int32_t fileno(int64_t file) { return (int32_t)file - 1; }
int64_t read(int32_t k, void *buf, size_t n) { DWORD got = 0; return ReadFile(runs[k].end, buf, n > 1 << 30 ? 1 << 30 : (DWORD)n, &got, NULL) ? got : 0; }
int64_t write(int32_t k, const void *buf, size_t n) { DWORD put = 0; return WriteFile(runs[k].end, buf, n > 1 << 30 ? 1 << 30 : (DWORD)n, &put, NULL) ? put : -1; }
int32_t fcntl(int32_t k, int32_t what, ...) { (void)k; (void)what; return 0; }
int32_t usleep(uint32_t us) { Sleep(us < 1000 ? 1 : us / 1000); return 0; }
/* The processor time of this process in millionths of a second. */
int64_t clock(void) { FILETIME a, b, c, d; GetProcessTimes(GetCurrentProcess(), &a, &b, &c, &d); return (int64_t)(((((uint64_t)c.dwHighDateTime << 32 | c.dwLowDateTime) + ((uint64_t)d.dwHighDateTime << 32 | d.dwLowDateTime))) / 10); }
