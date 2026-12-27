/* The other half of what jsc.c needs from Windows: more processes, how much memory is left, and the table they share.
   A process cannot be copied here. So each copy starts the program again and opens the page itself, as on macOS (`kgl_splits` says no). */
static HANDLE copies[256]; static int n_copies;
/* One word of a command line, so that the program it goes to reads the same word. */
static wchar_t *add_word(wchar_t *to, const wchar_t *w) {
    *to++ = '"';
    for (int slashes = 0; ; w++) {
        if (*w == '\\') { slashes++; continue; }
        for (int i = 0; i < (*w == '"' ? slashes * 2 + 1 : *w ? slashes : slashes * 2); i++) *to++ = '\\';
        slashes = 0; if (!*w) break;
        *to++ = *w;
    }
    *to++ = '"'; *to++ = ' '; *to = 0; return to;
}
/* The same words again, with `--seat <number>` in place of `--crew <n>`. */
static HANDLE begin_anew(int seat) {
    static wchar_t line[65536], self[32768]; wchar_t number[16], *to = line; int n = 0; wchar_t **words = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!words || wcslen(GetCommandLineW()) > 32000 || !GetModuleFileNameW(NULL, self, 32768)) return NULL;
    swprintf(number, 16, L"%d", seat);
    for (int i = 0; i < n; i++) {
        if (!wcscmp(words[i], L"--crew")) { to = add_word(to, L"--seat"); to = add_word(to, number); i++; } else if (wcscmp(words[i], L"--first")) to = add_word(to, words[i]);
    }
    LocalFree(words);
    STARTUPINFOW s = { sizeof s }; PROCESS_INFORMATION p; s.dwFlags = STARTF_USESTDHANDLES;
    DWORD which[3] = { STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE }; HANDLE *into[3] = { &s.hStdInput, &s.hStdOutput, &s.hStdError };
    for (int i = 0; i < 3; i++) { *into[i] = GetStdHandle(which[i]); SetHandleInformation(*into[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT); }
    if (!CreateProcessW(self, line, NULL, NULL, TRUE, 0, NULL, NULL, &s, &p)) return NULL;
    CloseHandle(p.hThread); return p.hProcess;
}
void kjs_alone(void) {}
int32_t kjs_split(int32_t n, int32_t anew) {
    fflush(NULL); if (!anew) return -1;
    for (int i = 0; i < n && n_copies < 256; i++) { HANDLE p = begin_anew(i); if (!p) return i ? 0 : -1; copies[n_copies++] = p; }
    return n_copies ? 0 : -1;
}
/* The next copy that ends: how it ended, or -1 when there are none left. Without `wait` it is -2 while all of them go on. */
int32_t kjs_gather(int32_t wait) {
    for (; n_copies; Sleep(2)) {
        for (int i = 0; i < n_copies; i++) if (WaitForSingleObject(copies[i], 0) == WAIT_OBJECT_0) {
            DWORD how = 128; GetExitCodeProcess(copies[i], &how); CloseHandle(copies[i]); copies[i] = copies[--n_copies]; return how < 256 ? how : 128;
        }
        if (!wait) return -2;
    }
    return -1;
}
/* How many MiB are left until the system runs out of memory. Windows counts all that a process may write to, also what it has not touched, so the page file counts too. */
int64_t kjs_spare(void) {
    MEMORYSTATUSEX m = { sizeof m }; if (!GlobalMemoryStatusEx(&m)) return -1;
    int64_t least = (m.ullAvailPhys < m.ullAvailPageFile ? m.ullAvailPhys : m.ullAvailPageFile) >> 20;
    const char *less = getenv("BM_LESS"); if (less) { least -= atoll(less); if (least < 0) least = 0; }
    return least;
}
int64_t kjs_weight(void) { return 0; }
/* A table that all processes of a render see at once: a word for each unit of work, nothing at first. It is a file that everybody maps. Gives its number, or -1. */
int32_t kjs_table(const char *path, uint64_t len, uint64_t n) {
    char at[4200]; wchar_t wide[4200]; snprintf(at, sizeof at, "%.*s", (int)len, path);
    for (int i = 0; i < n_tables; i++) if (tables[i].n == n && !strcmp(tables[i].path, at)) return i;
    if (n_tables == 8 || !n || !MultiByteToWideChar(CP_UTF8, 0, at, -1, wide, 4200)) return -1;
    HANDLE f = CreateFileW(wide, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return -1;
    HANDLE m = CreateFileMappingW(f, NULL, PAGE_READWRITE, n * 8 >> 32, (DWORD)(n * 8), NULL); CloseHandle(f); if (!m) return -1;
    void *p = MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, n * 8); CloseHandle(m); if (!p) return -1;
    tables[n_tables].words = p; tables[n_tables].n = n; strcpy(tables[n_tables].path, at); return n_tables++;
}
/* The table lies in the folder of the render and goes with it. */
void kjs_table_gone(const char *path, uint64_t len) { (void)path; (void)len; }
