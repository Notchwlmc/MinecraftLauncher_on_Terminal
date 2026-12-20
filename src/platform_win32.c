#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static void argv_to_cmdline(char *const argv[], char *out, size_t out_size) {
    out[0] = '\0';
    size_t pos = 0;
    for (int i = 0; argv[i]; i++) {
        int need_quote = strchr(argv[i], ' ') != NULL || argv[i][0] == '\0';
        int n = snprintf(out + pos, out_size - pos,
                         "%s%s%s%s",
                         i > 0 ? " " : "",
                         need_quote ? "\"" : "",
                         argv[i],
                         need_quote ? "\"" : "");
        if (n < 0 || pos + (size_t)n >= out_size) break;
        pos += n;
    }
}

int win32_spawn_ex(char *const argv[], const char *work_dir,
                   const char *log_path, int wait_exit, int priority,
                   unsigned long *out_pid, int *exit_code) {
    char cmdline[32768];
    argv_to_cmdline(argv, cmdline, sizeof(cmdline));

    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    HANDLE hLog = INVALID_HANDLE_VALUE;
    HANDLE hNul = INVALID_HANDLE_VALUE;
    DWORD flags = 0;

    if (log_path) {
        hLog = CreateFileA(log_path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hLog == INVALID_HANDLE_VALUE) return -1;

        hNul = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);

        si.dwFlags |= STARTF_USESTDHANDLES;
        si.hStdInput  = hNul;
        si.hStdOutput = hLog;
        si.hStdError  = hLog;
        flags |= CREATE_NO_WINDOW;
    }

    BOOL ok = CreateProcessA(NULL, cmdline, NULL, NULL,
                             log_path ? TRUE : FALSE,
                             flags, NULL, work_dir, &si, &pi);
    if (hLog != INVALID_HANDLE_VALUE) CloseHandle(hLog);
    if (hNul != INVALID_HANDLE_VALUE) CloseHandle(hNul);
    if (!ok) return -1;

    DWORD prio = NORMAL_PRIORITY_CLASS;
    switch (priority) {
    case 0: prio = IDLE_PRIORITY_CLASS; break;
    case 1: prio = BELOW_NORMAL_PRIORITY_CLASS; break;
    case 2: prio = NORMAL_PRIORITY_CLASS; break;
    case 3: prio = ABOVE_NORMAL_PRIORITY_CLASS; break;
    case 4: prio = HIGH_PRIORITY_CLASS; break;
    }
    SetPriorityClass(pi.hProcess, prio);

    if (out_pid) *out_pid = (unsigned long)pi.dwProcessId;

    if (wait_exit) {
        WaitForSingleObject(pi.hProcess, INFINITE);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        if (exit_code) *exit_code = (int)code;
    } else {
        if (exit_code) *exit_code = 0;
    }

    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 0;
}

int win32_spawn(char *const argv[], const char *work_dir, int *exit_code) {
    unsigned long pid = 0;
    return win32_spawn_ex(argv, work_dir, NULL, 1, 2, &pid, exit_code);
}

typedef struct {
    DWORD pid;
    HWND  hwnd;
} FindWinData;

static BOOL CALLBACK enum_find_window_proc(HWND hwnd, LPARAM lParam) {
    FindWinData *data = (FindWinData *)lParam;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != data->pid) return TRUE;
    if (!IsWindowVisible(hwnd)) return TRUE;

    char cls[128] = {0};
    GetClassNameA(hwnd, cls, sizeof(cls));
    if (strstr(cls, "SDL_app") || strstr(cls, "GLFW") || strstr(cls, "LWJGL")) {
        data->hwnd = hwnd;
        return FALSE;
    }

    char title[256] = {0};
    GetWindowTextA(hwnd, title, sizeof(title));
    if (strstr(title, "Minecraft")) {
        data->hwnd = hwnd;
        return FALSE;
    }
    return TRUE;
}

typedef struct {
    DWORD pid;
    char  title[160];
    int   set_title;
} WindowOpts;

static DWORD WINAPI window_fix_thread(LPVOID arg) {
    WindowOpts *opts = (WindowOpts *)arg;
    HWND hwnd = NULL;

    for (int i = 0; i < 300; i++) {
        FindWinData data;
        data.pid = opts->pid;
        data.hwnd = NULL;
        EnumWindows(enum_find_window_proc, (LPARAM)&data);
        if (data.hwnd) { hwnd = data.hwnd; break; }
        Sleep(100);
    }

    if (hwnd && opts->set_title) {
        Sleep(800);
        SetWindowTextA(hwnd, opts->title);
    }

    free(opts);
    return 0;
}

void win32_apply_window_opts(unsigned long pid,
                             const char *title, int set_title,
                             int width, int height,
                             int fullscreen, int set_size) {
    (void)width;
    (void)height;
    (void)fullscreen;
    (void)set_size;

    WindowOpts *opts = (WindowOpts *)calloc(1, sizeof(WindowOpts));
    if (!opts) return;
    opts->pid = (DWORD)pid;
    if (title) snprintf(opts->title, sizeof(opts->title), "%s", title);
    opts->set_title = set_title;
    HANDLE th = CreateThread(NULL, 0, window_fix_thread, opts, 0, NULL);
    if (th) CloseHandle(th);
}
#endif