/* Orchestration: preflight gates, the NVCleanstall page state machine,
 * package build, install, and the post-install script. */
#include "common.h"
#include <shlobj.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <stdio.h>

/* Defined locally rather than taken from libuuid, so the link is identical
 * under MinGW and MSVC. */
static const GUID k_FOLDERID_ProgramData =
    {0x62ab5d82,0xfdc1,0x4dc3,{0xa9,0xdd,0x07,0x0d,0x1d,0x49,0x5d,0x97}};
static const GUID k_FOLDERID_Documents =
    {0xfdd39ad0,0x238f,0x46af,{0xad,0xb4,0x6c,0x85,0x48,0x03,0x69,0xc7}};
static const GUID k_FOLDERID_Desktop =
    {0xb4bfcc3a,0xdb2c,0x424c,{0xb0,0x29,0x7f,0xe9,0x9a,0x87,0xc6,0x41}};
static const GUID k_FOLDERID_Downloads =
    {0x374de290,0x123f,0x4565,{0x91,0x64,0x39,0xc4,0x92,0x5e,0x46,0x7b}};

#define T_WINDOW_MS    60000      /* NVCleanstall main window appears */
#define T_PAGE_MS      45000      /* normal page transition */
#define T_DOWNLOAD_MS  2700000    /* driver download + repack: 45 min */
#define T_BUILD_MS     1800000    /* package build: 30 min */
#define T_INSTALL_MS   3600000    /* driver install: 60 min */
#define T_CAPTURE_MS   600000     /* settings capture: 10 min, which allows for
                                     a first-use Profile Inspector download */
#define T_BEAT_MS      30000      /* how often a long wait says it is alive */

static BOOL cancelled(volatile LONG *flag)
{
    return flag && InterlockedCompareExchange(flag, 0, 0) != 0;
}

/* ====================================================================
 *  Process helpers
 * ==================================================================== */

typedef struct { DWORD pid; HWND hwnd; const wchar_t *cls; } WinSearch;

static BOOL CALLBACK enum_main_cb(HWND h, LPARAM lp)
{
    WinSearch *s = (WinSearch *)lp;
    DWORD pid = 0;
    wchar_t cls[64] = L"";

    GetWindowThreadProcessId(h, &pid);
    if (pid != s->pid || !IsWindowVisible(h)) return TRUE;
    if (GetWindow(h, GW_OWNER) != NULL && !s->cls) return TRUE;

    if (s->cls) {
        GetClassNameW(h, cls, 64);
        if (wcscmp(cls, s->cls) != 0) return TRUE;
    } else if (GetWindowTextLengthW(h) == 0) {
        return TRUE;
    }
    s->hwnd = h;
    return FALSE;
}

/* Run a console program with no window, feeding it stdin_utf8 (may be NULL)
 * and relaying every line it prints into the log - which is what puts it in
 * the application's own output pane.
 *
 * NvPostInstall.ps1 ends with Read-Host "Reboot now? (y/N)". With no console
 * that would hang forever, so "n" is written to stdin: the script declines,
 * exits cleanly, and this program's own reboot prompt is the only one. */
static void relay_line(const char *utf8)
{
    wchar_t w[2048];
    if (!utf8[0]) return;
    if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, w, 2048) == 0 &&
        MultiByteToWideChar(CP_ACP, 0, utf8, -1, w, 2048) == 0)
        return;
    log_write(LG_INFO, L"  | %s", w);
}

BOOL proc_run_logged(const wchar_t *exe, const wchar_t *args,
                     const char *stdin_utf8, DWORD timeout_ms,
                     DWORD *out_exit)
{
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE outR = NULL, outW = NULL, inR = NULL, inW = NULL;
    wchar_t cmdline[NVDK_MAX_PATH];
    char buf[4096], line[8192];
    size_t llen = 0;
    DWORD got = 0, wrote = 0;
    BOOL ok = FALSE;

    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    if (!CreatePipe(&outR, &outW, &sa, 0)) return FALSE;
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    if (!CreatePipe(&inR, &inW, &sa, 0)) {
        CloseHandle(outR); CloseHandle(outW);
        return FALSE;
    }
    SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);

    ZeroMemory(&si, sizeof(si));
    si.cb         = sizeof(si);
    si.dwFlags    = STARTF_USESTDHANDLES;
    si.hStdOutput = outW;
    si.hStdError  = outW;
    si.hStdInput  = inR;
    ZeroMemory(&pi, sizeof(pi));

    _snwprintf(cmdline, NVDK_MAX_PATH, L"\"%s\" %s", exe, args ? args : L"");
    cmdline[NVDK_MAX_PATH - 1] = L'\0';

    if (!CreateProcessW(exe, cmdline, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                        NULL, NULL, &si, &pi)) {
        log_write(LG_FAIL, L"CreateProcess failed (%lu): %s", GetLastError(), exe);
        CloseHandle(outR); CloseHandle(outW);
        CloseHandle(inR);  CloseHandle(inW);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    CloseHandle(outW);              /* parent must drop its write end */
    CloseHandle(inR);

    if (stdin_utf8 && *stdin_utf8)
        WriteFile(inW, stdin_utf8, (DWORD)strlen(stdin_utf8), &wrote, NULL);
    CloseHandle(inW);               /* EOF, so nothing can block on input */

    log_write(LG_INFO, L"Started pid %lu (silent): %s", pi.dwProcessId, exe);

    while (ReadFile(outR, buf, sizeof(buf), &got, NULL) && got > 0) {
        DWORD i;
        for (i = 0; i < got; i++) {
            char c = buf[i];
            if (c == '\r') continue;
            if (c == '\n' || llen >= sizeof(line) - 1) {
                line[llen] = '\0';
                relay_line(line);
                llen = 0;
            } else {
                line[llen++] = c;
            }
        }
    }
    if (llen) { line[llen] = '\0'; relay_line(line); }
    CloseHandle(outR);

    if (WaitForSingleObject(pi.hProcess, timeout_ms) == WAIT_TIMEOUT) {
        log_write(LG_FAIL, L"Timed out after %lu ms waiting for %s", timeout_ms, exe);
    } else {
        if (out_exit) GetExitCodeProcess(pi.hProcess, out_exit);
        ok = TRUE;
    }
    CloseHandle(pi.hProcess);
    return ok;
}

BOOL proc_main_window(DWORD pid, HWND *out)
{
    WinSearch s = { pid, NULL, NULL };
    EnumWindows(enum_main_cb, (LPARAM)&s);
    *out = s.hwnd;
    return s.hwnd != NULL;
}

static BOOL proc_dialog_window(DWORD pid, HWND *out)
{
    WinSearch s = { pid, NULL, L"#32770" };
    EnumWindows(enum_main_cb, (LPARAM)&s);
    *out = s.hwnd;
    return s.hwnd != NULL;
}

BOOL proc_run(const wchar_t *exe, const wchar_t *args, BOOL show_console,
              DWORD timeout_ms, DWORD *out_exit, HANDLE *out_proc)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    wchar_t cmdline[NVDK_MAX_PATH];
    DWORD flags = CREATE_UNICODE_ENVIRONMENT;

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));

    /* argv[0] still has to be present in the command line, but the image is
     * resolved only from lpApplicationName - never through PATH, never
     * through a shell, so an unquoted-path hijack has nothing to grab. */
    if (args && *args)
        _snwprintf(cmdline, NVDK_MAX_PATH, L"\"%s\" %s", exe, args);
    else
        _snwprintf(cmdline, NVDK_MAX_PATH, L"\"%s\"", exe);
    cmdline[NVDK_MAX_PATH - 1] = L'\0';

    flags |= show_console ? CREATE_NEW_CONSOLE : 0;

    if (!CreateProcessW(exe, cmdline, NULL, NULL, FALSE, flags, NULL, NULL, &si, &pi)) {
        log_write(LG_FAIL, L"CreateProcess failed (%lu): %s", GetLastError(), exe);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    log_write(LG_INFO, L"Started pid %lu: %s", pi.dwProcessId, exe);

    if (timeout_ms == 0) {
        if (out_proc) *out_proc = pi.hProcess;
        else CloseHandle(pi.hProcess);
        return TRUE;
    }

    if (WaitForSingleObject(pi.hProcess, timeout_ms) == WAIT_TIMEOUT) {
        log_write(LG_FAIL, L"Timed out after %lu ms waiting for %s", timeout_ms, exe);
        CloseHandle(pi.hProcess);
        return FALSE;
    }
    if (out_exit) GetExitCodeProcess(pi.hProcess, out_exit);
    if (out_proc) *out_proc = pi.hProcess;
    else CloseHandle(pi.hProcess);
    return TRUE;
}

/* ====================================================================
 *  Driver installer
 * ==================================================================== */

/* The repacked installer asks a question before it does anything.
 *
 * NVCleanstall's SFX puts up a plain Yes/No box titled after the driver,
 * reading "Do you want to install the NVIDIA 621.47 graphics drivers?", and
 * then waits. Nothing in this program ever answered it. Every install this
 * tool has completed was finished by a person who happened to be watching
 * and pressed the button themselves, which is not automation, it is luck.
 *
 * On 8 Dec 2026 nobody was watching. The installer sat for a full hour with
 * 0.046 seconds of CPU time to its name and the run was recorded as a
 * timeout, against a process that had never been asked to begin. A real
 * install burns tens of seconds of CPU in its first minute, so the two are
 * not hard to tell apart once you think to look.
 */

#define T_PROMPT_MS    300000     /* how long to wait for the confirm box */
#define T_INSTALL_BEAT 60000      /* how often a running install says so */

static BOOL name_has(const wchar_t *hay, const wchar_t *needle);

typedef struct { wchar_t *buf; int cch; int len; } DlgText;

static BOOL CALLBACK dlg_text_cb(HWND child, LPARAM lp)
{
    DlgText *t = (DlgText *)lp;
    wchar_t  cls[32] = L"", txt[256] = L"";
    int      n;

    GetClassNameW(child, cls, 32);
    if (_wcsicmp(cls, L"Static") != 0) return TRUE;
    if (GetWindowTextW(child, txt, 256) <= 0) return TRUE;
    if (t->len >= t->cch - 2) return FALSE;

    n = _snwprintf(t->buf + t->len, t->cch - t->len - 1, L"%s%s",
                   t->len ? L" " : L"", txt);
    if (n > 0) t->len += n;
    t->buf[t->cch - 1] = L'\0';
    return TRUE;
}

/* Everything the dialog is actually saying, joined into one line. The box
 * has no useful title of its own, so the static text is the only way to
 * know what is being agreed to. */
static void dlg_static_text(HWND dlg, wchar_t *out, int cch)
{
    DlgText t;

    out[0] = L'\0';
    t.buf = out; t.cch = cch; t.len = 0;
    EnumChildWindows(dlg, dlg_text_cb, (LPARAM)&t);
}

/* Answer the installer's "do you want to install" box, and only that one.
 *
 * The test is deliberately narrow. A Yes button is not by itself a reason to
 * press anything: "restart your computer now?" has one too, and this program
 * has no business rebooting a machine on its own initiative. So the box has
 * to belong to the installer, it has to carry an enabled Yes, and what it
 * says has to be about installing. Anything else is named in the log once
 * and left alone, which at least means a stalled run says what it is stalled
 * on instead of counting down an hour in silence.
 *
 * Returns 1 if it was answered, -1 if a dialog is up that will not be
 * answered, 0 if there is no dialog at all. */
static int install_answer_prompt(DWORD pid, wchar_t *seen, int seen_cch)
{
    HWND    dlg = NULL, yes;
    wchar_t title[256] = L"", text[512] = L"";

    if (!proc_dialog_window(pid, &dlg) || !dlg) return 0;

    GetWindowTextW(dlg, title, 256);
    dlg_static_text(dlg, text, 512);

    yes = GetDlgItem(dlg, IDYES);
    if (!yes || !IsWindowVisible(yes) || !IsWindowEnabled(yes) ||
        !name_has(text, L"install")) {
        if (_wcsicmp(seen, title) != 0) {
            _snwprintf(seen, seen_cch, L"%s", title);
            seen[seen_cch - 1] = L'\0';
            log_write(LG_WARN, L"The installer is waiting on a dialog this "
                               L"program will not answer by itself: \"%s\" - %s",
                      title, text[0] ? text : L"(no text)");
        }
        return -1;
    }

    log_write(LG_INFO, L"Installer asks: %s", text);

    /* A synthesised click lands on whatever is in front, so put the box
     * there first. BM_CLICK rather than WM_COMMAND to the dialog, because it
     * runs the button's own handler, which is what a real press does. */
    SetForegroundWindow(dlg);
    Sleep(200);
    SendMessageW(yes, BM_CLICK, 0, 0);

    log_write(LG_OK, L"Answered Yes. Unanswered, this box stops the installer "
                     L"before it touches anything and the run times out having "
                     L"installed nothing.");
    return 1;
}

/* Run a driver installer to completion, answering its confirmation box.
 *
 * Used for both the package this run built and the fallback package, since
 * they are made the same way and ask the same question. */
static BOOL install_run(const wchar_t *exe, DWORD timeout_ms, DWORD *out_exit)
{
    HANDLE  hproc = NULL;
    DWORD   pid, waited = 0, beat = 0;
    BOOL    answered = FALSE, no_prompt = FALSE;
    wchar_t seen[256] = L"";

    if (!proc_run(exe, NULL, FALSE, 0, NULL, &hproc)) return FALSE;

    pid = GetProcessId(hproc);

    for (;;) {
        if (WaitForSingleObject(hproc, 1000) == WAIT_OBJECT_0) {
            if (out_exit) GetExitCodeProcess(hproc, out_exit);
            CloseHandle(hproc);
            return TRUE;
        }
        waited += 1000;
        beat   += 1000;

        if (!answered) {
            if (install_answer_prompt(pid, seen, 256) == 1) {
                answered = TRUE;
            } else if (!no_prompt && waited >= T_PROMPT_MS) {
                log_write(LG_WARN, L"No confirmation box in %lu minutes. Carrying "
                                   L"on in case this package does not ask one.",
                          T_PROMPT_MS / 60000);
                no_prompt = TRUE;
            }
        }

        if (beat >= T_INSTALL_BEAT) {
            beat = 0;
            log_write(LG_INFO, L"Installing, %lu min elapsed", waited / 60000);
        }

        if (waited >= timeout_ms) {
            log_write(LG_FAIL, L"Timed out after %lu ms waiting for %s",
                      timeout_ms, exe);
            CloseHandle(hproc);
            return FALSE;
        }
    }
}

/* Programs that had NVIDIA driver files open during the failures of
 * 8 Dec 2026.
 *
 * setupapi.dev.log names whatever holds a driver DLL when the old driver is
 * torn down. Across those teardowns it listed SignalRGB, Discord and MSI
 * Afterburner, each leaving files marked "Delete pending", which means they
 * are not really gone until a reboot. That is the usual reason a driver
 * install removes what was there and then stops, and it is why every guide
 * tells you to close these first.
 *
 * This warns and does not block. Whether closing Discord is worth it to
 * install a driver is the user's call, and dwm.exe was on the same list and
 * cannot be closed at all. */
static const wchar_t *k_file_holders[] = {
    L"SignalRgb.exe",
    L"Discord.exe",
    L"MSIAfterburner.exe",
    L"RTSS.exe",
    L"RTSSHooksLoader64.exe",
    L"EVGAPrecisionX1.exe",
    L"obs64.exe",
    L"NVIDIA Share.exe",
};

static void warn_file_holders(void)
{
    HANDLE          snap;
    PROCESSENTRY32W pe;
    wchar_t         found[512] = L"";
    const size_t    n = sizeof(k_file_holders) / sizeof(k_file_holders[0]);

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            size_t i, len;

            for (i = 0; i < n; i++) {
                if (_wcsicmp(pe.szExeFile, k_file_holders[i]) != 0) continue;
                if (name_has(found, pe.szExeFile)) break;  /* one mention each */
                len = wcslen(found);
                if (len >= 460) break;
                _snwprintf(found + len, 512 - len, L"%s%s",
                           len ? L", " : L"", pe.szExeFile);
                found[511] = L'\0';
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    if (!found[0]) return;

    log_write(LG_WARN, L"Running now, and known to hold NVIDIA driver files "
                       L"open: %s", found);
    log_write(LG_WARN, L"Anything they hold cannot be deleted until a reboot. "
                       L"If this install removes the old driver and then stops, "
                       L"close them and try again.");
}

/* NVCleanstall is adopted into a job that dies with this process. Quitting
 * mid-run used to leave it running, still holding its own staged copy open,
 * which made the NEXT run fail to stage with a bare sharing violation.
 *
 * The driver installer is deliberately NOT adopted. Killing a half-finished
 * driver install because the user closed a window is far worse than leaving a
 * process running, so that one is left to finish on its own.
 *
 * The job handle is never closed: the kill is triggered by the last handle to
 * it going away, which is precisely what should happen when we exit. */
static HANDLE g_child_job = NULL;

static void job_adopt(HANDLE proc)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;

    if (!proc) return;

    if (!g_child_job) {
        g_child_job = CreateJobObjectW(NULL, NULL);
        if (!g_child_job) return;
        ZeroMemory(&li, sizeof(li));
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(g_child_job,
                                     JobObjectExtendedLimitInformation,
                                     &li, sizeof(li))) {
            CloseHandle(g_child_job);
            g_child_job = NULL;
            return;
        }
    }

    if (!AssignProcessToJobObject(g_child_job, proc))
        log_write(LG_WARN, L"Could not tie NVCleanstall to this process (%lu). "
                           L"Quitting mid-run may leave it running.",
                  GetLastError());
}

/* ====================================================================
 *  Configuration
 * ==================================================================== */

static void cfg_path(const RunConfig *cfg, wchar_t *out)
{
    _snwprintf(out, NVDK_MAX_PATH, L"%s\\config.ini", cfg->data_dir);
    out[NVDK_MAX_PATH - 1] = L'\0';
}

/* Builds "<directory of this exe>\<leaf>". NvPostInstall.ps1 ships beside the
 * exe, so that copy is the default rather than a path that only existed on the
 * machine this was written on. Leaves out empty if the module path cannot be
 * read, and the caller falls back to a bare filename. */
static void exe_sibling(const wchar_t *leaf, wchar_t *out)
{
    wchar_t *slash;
    DWORD    n;

    n = GetModuleFileNameW(NULL, out, NVDK_MAX_PATH);
    if (n == 0 || n >= NVDK_MAX_PATH) { out[0] = L'\0'; return; }
    out[NVDK_MAX_PATH - 1] = L'\0';

    slash = wcsrchr(out, L'\\');
    if (!slash) { out[0] = L'\0'; return; }
    slash[1] = L'\0';
    wcsncat(out, leaf, NVDK_MAX_PATH - wcslen(out) - 1);
}

/* Builds "<the directory holding this exe's directory>\<leaf>". The release zip
 * unpacks into its own versioned folder, so an installer downloaded next to the
 * zip ends up one level above the exe rather than beside it. Leaves out empty
 * if the module path cannot be read or has no parent to step into. */
static void exe_parent_sibling(const wchar_t *leaf, wchar_t *out)
{
    wchar_t *slash;
    DWORD    n;

    n = GetModuleFileNameW(NULL, out, NVDK_MAX_PATH);
    if (n == 0 || n >= NVDK_MAX_PATH) { out[0] = L'\0'; return; }
    out[NVDK_MAX_PATH - 1] = L'\0';

    slash = wcsrchr(out, L'\\');          /* drop the file name */
    if (!slash) { out[0] = L'\0'; return; }
    *slash = L'\0';
    slash = wcsrchr(out, L'\\');          /* drop the containing directory */
    if (!slash) { out[0] = L'\0'; return; }
    slash[1] = L'\0';
    wcsncat(out, leaf, NVDK_MAX_PATH - wcslen(out) - 1);
}

/* Builds "<known folder>\<leaf>", or leaves out empty if that folder has no
 * path on this machine. Used for the real Downloads location, which the user
 * may have redirected to any drive. */
static void known_sibling(const GUID *id, const wchar_t *leaf, wchar_t *out)
{
    wchar_t *dir = NULL;

    out[0] = L'\0';
    if (FAILED(SHGetKnownFolderPath(id, 0, NULL, &dir)) || !dir) return;
    _snwprintf(out, NVDK_MAX_PATH, L"%s\\%s", dir, leaf);
    out[NVDK_MAX_PATH - 1] = L'\0';
    CoTaskMemFree(dir);
}

static BOOL file_present(const wchar_t *path)
{
    DWORD a;

    if (!path || !path[0]) return FALSE;
    a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

#define NVCS_SEARCH_MAX 4

/* Appends path to the candidate list, skipping blanks and anything already
 * listed, so a machine where two of the locations coincide does not report the
 * same directory twice. */
static int nvcs_push(wchar_t cand[NVCS_SEARCH_MAX][NVDK_MAX_PATH], int n,
                     const wchar_t *path)
{
    int i;

    if (!path || !path[0] || n >= NVCS_SEARCH_MAX) return n;
    for (i = 0; i < n; i++)
        if (_wcsicmp(cand[i], path) == 0) return n;
    wcsncpy(cand[n], path, NVDK_MAX_PATH - 1);
    cand[n][NVDK_MAX_PATH - 1] = L'\0';
    return n + 1;
}

/* Every place NVCleanstall is looked for, in order. Built as a list rather than
 * resolved on the spot so preflight can print exactly what it checked, which is
 * the one thing a "not found" message needs to say. */
static int nvcs_candidates(wchar_t cand[NVCS_SEARCH_MAX][NVDK_MAX_PATH])
{
    wchar_t tmp[NVDK_MAX_PATH];
    int     n = 0;

    exe_sibling(NVCS_FILENAME, tmp);
    n = nvcs_push(cand, n, tmp);
    exe_parent_sibling(NVCS_FILENAME, tmp);
    n = nvcs_push(cand, n, tmp);
    known_sibling(&k_FOLDERID_Downloads, NVCS_FILENAME, tmp);
    n = nvcs_push(cand, n, tmp);
    n = nvcs_push(cand, n, NVCS_FILENAME);
    return n;
}

/* First candidate that is actually on disk. Falls back to the first candidate
 * so the config still gets a path that means something on this machine, rather
 * than one left over from whichever machine the default was typed on. */
static void nvcs_default(wchar_t *out)
{
    wchar_t cand[NVCS_SEARCH_MAX][NVDK_MAX_PATH];
    int     n, i;

    n = nvcs_candidates(cand);
    for (i = 0; i < n; i++) {
        if (file_present(cand[i])) {
            wcsncpy(out, cand[i], NVDK_MAX_PATH - 1);
            out[NVDK_MAX_PATH - 1] = L'\0';
            return;
        }
    }
    wcsncpy(out, cand[0], NVDK_MAX_PATH - 1);
    out[NVDK_MAX_PATH - 1] = L'\0';
}

BOOL cfg_load(RunConfig *cfg)
{
    wchar_t *pd = NULL;
    wchar_t ini[NVDK_MAX_PATH];
    wchar_t post_default[NVDK_MAX_PATH];
    wchar_t nvcs_fallback[NVDK_MAX_PATH];

    ZeroMemory(cfg, sizeof(*cfg));

    if (FAILED(SHGetKnownFolderPath(&k_FOLDERID_ProgramData, 0, NULL, &pd)) || !pd)
        return FALSE;
    _snwprintf(cfg->data_dir, NVDK_MAX_PATH, L"%s\\NvDriverKit", pd);
    CoTaskMemFree(pd);
    cfg->data_dir[NVDK_MAX_PATH - 1] = L'\0';

    CreateDirectoryW(cfg->data_dir, NULL);
    sec_harden_directory(cfg->data_dir);

    /* The finished package is saved to the Desktop. It is NOT executed from
     * there - the Desktop is writable by a standard user - so a hash-verified
     * copy is run out of exec_dir instead. */
    {
        wchar_t *dsk = NULL;
        if (SUCCEEDED(SHGetKnownFolderPath(&k_FOLDERID_Desktop, 0, NULL, &dsk)) && dsk) {
            wcsncpy(cfg->package_dir, dsk, NVDK_MAX_PATH - 1);
            cfg->package_dir[NVDK_MAX_PATH - 1] = L'\0';
            CoTaskMemFree(dsk);
        } else {
            _snwprintf(cfg->package_dir, NVDK_MAX_PATH, L"%s\\packages", cfg->data_dir);
            CreateDirectoryW(cfg->package_dir, NULL);
        }
    }

    _snwprintf(cfg->exec_dir, NVDK_MAX_PATH, L"%s\\run", cfg->data_dir);
    cfg->exec_dir[NVDK_MAX_PATH - 1] = L'\0';
    CreateDirectoryW(cfg->exec_dir, NULL);
    sec_harden_directory(cfg->exec_dir);

    cfg_path(cfg, ini);
    /* Published on the config so theme.c can persist the UI choice into the
     * same file without cfg_path having to leave this translation unit. */
    wcsncpy(cfg->config_ini, ini, NVDK_MAX_PATH - 1);
    cfg->config_ini[NVDK_MAX_PATH - 1] = L'\0';

    nvcs_default(nvcs_fallback);
    GetPrivateProfileStringW(L"paths", L"NVCleanstall",
        nvcs_fallback, cfg->nvcleanstall, NVDK_MAX_PATH, ini);

    /* A configured path that no longer resolves is stale, not fatal. Drive
     * letters move when a machine is rebuilt, and every release through 1.2.0
     * wrote an absolute path into this key on first run, so an upgrade would
     * otherwise go on reading a dead path forever. Nothing is logged from here:
     * cfg_load runs before the log sink is attached, so the swap is recorded on
     * the config and preflight is what reports it. */
    if (!file_present(cfg->nvcleanstall) && file_present(nvcs_fallback)) {
        wcsncpy(cfg->nvcs_prev, cfg->nvcleanstall, NVDK_MAX_PATH - 1);
        cfg->nvcs_prev[NVDK_MAX_PATH - 1] = L'\0';
        wcsncpy(cfg->nvcleanstall, nvcs_fallback, NVDK_MAX_PATH - 1);
        cfg->nvcleanstall[NVDK_MAX_PATH - 1] = L'\0';
        cfg->nvcs_relocated = TRUE;
    }
    exe_sibling(L"NvPostInstall.ps1", post_default);
    if (!post_default[0])
        wcsncpy(post_default, L"NvPostInstall.ps1", NVDK_MAX_PATH - 1);
    GetPrivateProfileStringW(L"paths", L"PostInstallScript",
        post_default, cfg->post_script, NVDK_MAX_PATH, ini);

    /* Write the defaults back so the file is self-documenting on first run. */
    WritePrivateProfileStringW(L"paths", L"NVCleanstall", cfg->nvcleanstall, ini);
    WritePrivateProfileStringW(L"paths", L"PostInstallScript", cfg->post_script, ini);
    return TRUE;
}

/* ====================================================================
 *  Preflight
 * ==================================================================== */

/* Verify a source file, pin its hash on first sight, copy it into the
 * hardened data directory, and hand back the path of the staged copy.
 *
 * Staging matters: both inputs normally live in Downloads, which standard
 * users can write. An elevated process must not execute from there. */
static BOOL stage_input(const RunConfig *cfg, const wchar_t *src,
                        const wchar_t *leaf, BOOL require_signature,
                        const wchar_t *pin_name, wchar_t *out_path)
{
    wchar_t bin[NVDK_MAX_PATH], ini[NVDK_MAX_PATH];
    wchar_t hash_src[80], hash_dst[80], pinned[80], tp[64], cn[128];

    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) {
        log_write(LG_FAIL, L"Not found: %s", src);
        return FALSE;
    }

    if (require_signature) {
        if (!sec_verify_authenticode(src))
            return FALSE;
        if (!sec_signer_thumbprint(src, tp, 64)) {
            log_write(LG_FAIL, L"Could not read signer thumbprint: %s", src);
            return FALSE;
        }
        if (_wcsicmp(tp, NVCS_SIGNER_THUMBPRINT) != 0) {
            log_write(LG_FAIL, L"Signer thumbprint %s does not match the pin %s",
                      tp, NVCS_SIGNER_THUMBPRINT);
            return FALSE;
        }
        if (sec_signer_cn(src, cn, 128))
            log_write(LG_OK, L"Signed by %s (thumbprint pinned)", cn);
    }

    if (!sec_sha256_file(src, hash_src, 80)) {
        log_write(LG_FAIL, L"Could not hash %s", src);
        return FALSE;
    }

    cfg_path(cfg, ini);
    GetPrivateProfileStringW(L"pins", pin_name, L"", pinned, 80, ini);

    if (pinned[0] == L'\0') {
        WritePrivateProfileStringW(L"pins", pin_name, hash_src, ini);
        log_write(LG_WARN, L"Pinned %s on first use: sha256 %s", pin_name, hash_src);
    } else if (_wcsicmp(pinned, hash_src) != 0) {
        log_write(LG_FAIL, L"%s changed since it was pinned.", pin_name);
        log_write(LG_FAIL, L"  pinned  %s", pinned);
        log_write(LG_FAIL, L"  on disk %s", hash_src);
        log_write(LG_INFO, L"If the change was intentional, clear the [pins] entry "
                           L"in config.ini and run again.");
        return FALSE;
    } else {
        log_write(LG_OK, L"%s matches its pinned hash", pin_name);
    }

    _snwprintf(bin, NVDK_MAX_PATH, L"%s\\bin", cfg->data_dir);
    bin[NVDK_MAX_PATH - 1] = L'\0';
    CreateDirectoryW(bin, NULL);
    sec_harden_directory(bin);

    _snwprintf(out_path, NVDK_MAX_PATH, L"%s\\%s", bin, leaf);
    out_path[NVDK_MAX_PATH - 1] = L'\0';

    if (!CopyFileW(src, out_path, FALSE)) {
        DWORD err = GetLastError();
        /* A bare "(32)" sends people hunting. The cause is almost always a copy
         * left running by an earlier run, holding its own image open. */
        if (err == ERROR_SHARING_VIOLATION)
            log_write(LG_FAIL, L"%s is still running from %s and cannot be "
                               L"replaced. Close it and run again.",
                      leaf, out_path);
        else
            log_write(LG_FAIL, L"Could not stage %s (%lu)", leaf, err);
        return FALSE;
    }
    if (!sec_sha256_file(out_path, hash_dst, 80) || _wcsicmp(hash_src, hash_dst) != 0) {
        log_write(LG_FAIL, L"Staged copy of %s does not match the source hash", leaf);
        return FALSE;
    }

    {
        BOOL writable = TRUE;
        if (!sec_path_is_nonadmin_writable(out_path, &writable) || writable) {
            log_write(LG_FAIL, L"Staged %s is writable by a non-administrator - refusing to run it", leaf);
            return FALSE;
        }
    }
    log_write(LG_OK, L"Staged %s (admin-only, sha256 %.16s...)", leaf, hash_dst);
    return TRUE;
}

/* NVCleanstall reuses %TEMP%\NVCleanstall. A leftover tree from an earlier
 * session can be picked up mid-build, so clear it first. */
static void clear_stale_workspace(void)
{
    wchar_t tmp[NVDK_MAX_PATH], target[NVDK_MAX_PATH + 2];
    SHFILEOPSTRUCTW op;
    size_t len;

    if (!GetTempPathW(NVDK_MAX_PATH, tmp)) return;
    _snwprintf(target, NVDK_MAX_PATH, L"%sNVCleanstall", tmp);
    target[NVDK_MAX_PATH - 1] = L'\0';

    if (GetFileAttributesW(target) == INVALID_FILE_ATTRIBUTES)
        return;

    /* Guard: only ever a directory named NVCleanstall directly under %TEMP%. */
    len = wcslen(target);
    if (len < 13 || _wcsicmp(target + len - 13, L"\\NVCleanstall") != 0) {
        log_write(LG_WARN, L"Refusing to clear unexpected path: %s", target);
        return;
    }

    target[len + 1] = L'\0';      /* SHFileOperation wants a double NUL */

    ZeroMemory(&op, sizeof(op));
    op.wFunc  = FO_DELETE;
    op.pFrom  = target;
    op.fFlags = FOF_NO_UI | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;

    if (SHFileOperationW(&op) == 0)
        log_write(LG_OK, L"Cleared stale workspace %s", target);
    else
        log_write(LG_WARN, L"Could not fully clear %s", target);
}

/* A clean install wipes driver settings. NvPostInstall.ps1 restores them from
 * MySettings.nip - which only exists if Fetch Settings has been run first.
 * Finding that out after the wipe is too late, so check now. */
static BOOL check_settings_capture(void)
{
    wchar_t *docs = NULL;
    wchar_t nip[NVDK_MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA fad;
    SYSTEMTIME st;

    if (FAILED(SHGetKnownFolderPath(&k_FOLDERID_Documents, 0, NULL, &docs)) || !docs)
        return FALSE;
    _snwprintf(nip, NVDK_MAX_PATH, L"%s\\NvPostInstall\\MySettings.nip", docs);
    CoTaskMemFree(docs);
    nip[NVDK_MAX_PATH - 1] = L'\0';

    if (!GetFileAttributesExW(nip, GetFileExInfoStandard, &fad)) {
        log_write(LG_FAIL, L"No saved driver settings at %s", nip);
        log_write(LG_INFO, L"A clean install erases your settings.");
        log_write(LG_INFO, L"Click Fetch Settings to save them, then run again.");
        return FALSE;
    }
    if (fad.nFileSizeLow < 64 && fad.nFileSizeHigh == 0) {
        log_write(LG_FAIL, L"MySettings.nip is empty (%lu bytes) - click Fetch Settings again",
                  fad.nFileSizeLow);
        return FALSE;
    }
    FileTimeToSystemTime(&fad.ftLastWriteTime, &st);
    log_write(LG_OK, L"Saved settings present (%lu bytes, %04u-%02u-%02u)",
              fad.nFileSizeLow, st.wYear, st.wMonth, st.wDay);
    return TRUE;
}

/* ====================================================================
 *  Wizard page helpers
 * ==================================================================== */

static const wchar_t *const k_pages[] = {
    PAGE_DRIVER, PAGE_COMPONENTS, PAGE_TWEAKS, PAGE_FINISHED
};

/* Name of a page we recognise that is in the tree right now, other than the
 * one being waited for. Used to say something useful during a long wait
 * instead of sitting silent. */
static const wchar_t *visible_page(UiaCtx *ctx, UiaEl *win,
                                   const wchar_t *except)
{
    size_t i;

    for (i = 0; i < sizeof(k_pages) / sizeof(k_pages[0]); i++) {
        UiaEl *el;
        if (wcscmp(k_pages[i], except) == 0) continue;
        el = uia_find_by_name(ctx, win, k_pages[i], CT_ANY);
        if (el) { uia_release(el); return k_pages[i]; }
    }
    return NULL;
}

/* Blocks physical keyboard and mouse input for the length of a scripted click
 * sequence. UI Automation drives controls through their providers rather than
 * by synthesising input, so blocking does not interfere with the automation
 * itself - only with a stray key landing on the wizard mid-sequence.
 *
 * Deliberately NOT held across the download, build or install waits. Those run
 * for up to 45 minutes and a hang while input is blocked would leave the
 * machine unusable. Every caller releases the block before acting on the
 * result, so no failure path can exit with the keyboard dead. Windows never
 * blocks Ctrl+Alt+Del, which remains the escape hatch.
 *
 * A failure to block is logged once and otherwise ignored: losing the guard is
 * not a reason to abort a driver install. */
static void input_guard(BOOL on)
{
    static BOOL warned = FALSE;

    if (!BlockInput(on) && on && !warned) {
        warned = TRUE;
        log_write(LG_WARN, L"Could not block input (error %lu). Avoid touching "
                           L"the keyboard while the wizard is being driven.",
                  GetLastError());
    }
}

/* The wizard window being driven, recorded once it is found so that the page
 * waits can tell a slow page from one that is blocked behind a dialog. */
static DWORD g_nvcs_pid  = 0;
static HWND  g_nvcs_hwnd = NULL;

typedef struct { DWORD pid; HWND skip; HWND found; } PopupSearch;

static BOOL CALLBACK enum_popup_cb(HWND h, LPARAM lp)
{
    PopupSearch *s = (PopupSearch *)lp;
    DWORD pid = 0;

    GetWindowThreadProcessId(h, &pid);
    if (pid != s->pid || h == s->skip) return TRUE;
    if (!IsWindowVisible(h) || GetWindowTextLengthW(h) == 0) return TRUE;
    s->found = h;
    return FALSE;
}

/* The dialog the wizard is blocked on, or NULL.
 *
 * Windows disables the owner while a modal is up, so IsWindowEnabled is the
 * test - it cannot be fooled by a tooltip or a balloon the way enumerating
 * visible windows alone can. The enumeration only runs afterwards, to name
 * the thing.
 *
 * This matters because a blocked page and a slow page look identical from the
 * outside: the header never changes either way. NVCleanstall raises a dialog
 * when a tweak is ticked but not configured - the NVENC patch with no target
 * version is the one that bit us - and without this the run sat silently for
 * the full download timeout against a wizard that had never started. */
static HWND modal_window(void)
{
    PopupSearch s;

    if (!g_nvcs_hwnd || !g_nvcs_pid)   return NULL;
    if (IsWindowEnabled(g_nvcs_hwnd))  return NULL;

    s.pid   = g_nvcs_pid;
    s.skip  = g_nvcs_hwnd;
    s.found = NULL;
    EnumWindows(enum_popup_cb, (LPARAM)&s);
    return s.found;
}

/* Key presses into whatever has focus, one after another.
 *
 * Safe to call inside input_guard: BlockInput stops physical input, but
 * SendInput from the thread that called it is still delivered, and every
 * caller here runs on that thread. A refusal is logged rather than swallowed,
 * because the combos it drives cannot be read back and a silent refusal there
 * looks exactly like a control that ignored the key.
 *
 * The gap between presses is there because the only caller is driving a combo
 * box. Every press moves a selection and WPF raises an event for it. */
static BOOL send_key(WORD vk, int times)
{
    INPUT in[2];
    int   i;

    ZeroMemory(in, sizeof(in));
    in[0].type       = INPUT_KEYBOARD;
    in[0].ki.wVk     = vk;
    in[1].type       = INPUT_KEYBOARD;
    in[1].ki.wVk     = vk;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;

    for (i = 0; i < times; i++) {
        if (SendInput(2, in, sizeof(INPUT)) != 2) {
            log_write(LG_WARN, L"Windows refused the key press after %d of %d (%lu)",
                      i, times, GetLastError());
            return FALSE;
        }
        Sleep(120);
    }
    return TRUE;
}

/* A real mouse click at a point on screen.
 *
 * Everything else in this program drives a control through its UI Automation
 * provider. The combos on the tweak page are the one place that cannot be
 * done: they expose no pattern to open them with, so the drop-down has to be
 * opened the way a person opens it.
 *
 * Absolute coordinates are normalised across the whole virtual desktop, which
 * is why the metrics below are the virtual ones rather than the primary
 * monitor's; the manifest asks for PerMonitorV2, so the rectangles UI
 * Automation reports are in the same pixels these are. The cursor goes back
 * where it was afterwards, because the pointer belongs to whoever is sitting
 * in front of the machine.
 *
 * Safe inside input_guard for the same reason send_key is: BlockInput stops
 * physical input, not SendInput from the thread that called it. */
static BOOL click_point(int x, int y)
{
    INPUT in[3];
    POINT save;
    int   vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int   vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int   vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int   vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    BOOL  ok;

    if (vw < 2 || vh < 2) return FALSE;
    if (!GetCursorPos(&save)) { save.x = x; save.y = y; }

    ZeroMemory(in, sizeof(in));
    in[0].type       = INPUT_MOUSE;
    in[0].mi.dx      = (LONG)(((double)(x - vx) * 65535.0) / (double)(vw - 1));
    in[0].mi.dy      = (LONG)(((double)(y - vy) * 65535.0) / (double)(vh - 1));
    in[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE |
                       MOUSEEVENTF_VIRTUALDESK;
    in[1].type       = INPUT_MOUSE;
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[2].type       = INPUT_MOUSE;
    in[2].mi.dwFlags = MOUSEEVENTF_LEFTUP;

    ok = SendInput(3, in, sizeof(INPUT)) == 3;
    if (!ok)
        log_write(LG_WARN, L"Windows refused the mouse click at %d,%d (%lu)",
                  x, y, GetLastError());
    Sleep(80);
    SetCursorPos(save.x, save.y);
    return ok;
}

static BOOL wait_page(UiaCtx *ctx, UiaEl *win, const wchar_t *header,
                      DWORD timeout_ms, volatile LONG *cancel)
{
    DWORD start = GetTickCount();
    DWORD beat  = start;
    BOOL  noted = FALSE;

    log_write(LG_INFO, L"Waiting for page \"%s\"...", header);
    for (;;) {
        UiaEl *h;
        DWORD  now;

        if (cancelled(cancel)) return FALSE;
        h = uia_find_by_name(ctx, win, header, CT_ANY);
        if (h) {
            uia_release(h);
            log_write(LG_OK, L"Page: %s", header);
            return TRUE;
        }

        now = GetTickCount();
        if (now - start >= timeout_ms) {
            log_write(LG_FAIL, L"Page \"%s\" did not appear within %lu s",
                      header, timeout_ms / 1000);
            return FALSE;
        }

        /* Blocked behind a dialog. Checked a second time after a pause so a
         * dialog the wizard puts up and takes down itself is not reported as
         * a failure. Nothing here can answer it: a dialog nobody anticipated
         * is exactly the case where clicking a button at random is worse than
         * stopping, so it is named, its contents dumped, and the run ends. */
        {
            HWND dlg = modal_window();
            if (dlg) {
                Sleep(800);
                dlg = modal_window();
            }
            if (dlg) {
                wchar_t title[256] = L"";
                UiaEl  *d;

                GetWindowTextW(dlg, title, 256);
                log_write(LG_FAIL, L"NVCleanstall is waiting on a dialog%s%s%s. "
                          L"\"%s\" cannot appear until it is answered.",
                          title[0] ? L": \"" : L"", title, title[0] ? L"\"" : L"",
                          header);
                d = uia_from_hwnd(ctx, dlg);
                if (d) {
                    uia_dump_tree(ctx, d, 4);
                    uia_release(d);
                }
                return FALSE;
            }
        }

        /* A silent 45 minute wait is indistinguishable from a hang, so say
         * periodically that it is still alive, and name the page the wizard
         * looks to be sitting on if it is one we know.
         *
         * This warns rather than aborts on purpose. Whether an earlier page
         * legitimately stays in the tree while the download runs has not been
         * established here, and ending a valid 45 minute run on that guess
         * would be worse than a stale warning. */
        if (now - beat >= T_BEAT_MS) {
            beat = now;
            log_write(LG_INFO, L"Still waiting for \"%s\" (%lu s elapsed)",
                      header, (now - start) / 1000);
            if (!noted) {
                const wchar_t *seen = visible_page(ctx, win, header);
                if (seen) {
                    noted = TRUE;
                    log_write(LG_WARN, L"The wizard looks to be on \"%s\". If a "
                              L"keystroke reached it, this run is off-script.",
                              seen);
                }
            }
        }
        Sleep(400);
    }
}

static BOOL click_named(UiaCtx *ctx, UiaEl *win, const wchar_t *name, int type)
{
    UiaEl *el = uia_wait_for_name(ctx, win, name, type, 10000);
    BOOL ok;
    if (!el) {
        log_write(LG_FAIL, L"Control not found: \"%s\"", name);
        return FALSE;
    }
    uia_scroll_into_view(el);
    ok = uia_invoke(el);
    uia_release(el);
    if (!ok) log_write(LG_FAIL, L"Could not activate \"%s\"", name);
    else     log_write(LG_INFO, L"Clicked \"%s\"", name);
    Sleep(350);
    return ok;
}

/* Dump the live control tree. Called whenever a page step fails, so a broken
 * run leaves behind exactly what is needed to re-map it. */
static void dump_on_failure(UiaCtx *ctx, UiaEl *win)
{
    log_write(LG_INFO, L"---- control tree at the point of failure ----");
    uia_dump_tree(ctx, win, 12);
    log_write(LG_INFO, L"---- end of tree ----");
}

static BOOL click_by_id(UiaCtx *ctx, UiaEl *win, const wchar_t *id)
{
    UiaEl *el = uia_wait_for_id(ctx, win, id, 10000);
    BOOL ok;

    if (!el) {
        log_write(LG_FAIL, L"Control id \"%s\" not found", id);
        return FALSE;
    }
    uia_scroll_into_view(el);
    ok = uia_invoke(el);
    uia_release(el);
    if (!ok) log_write(LG_FAIL, L"Could not activate id \"%s\"", id);
    else     log_write(LG_INFO, L"Clicked \"%s\"", id);
    Sleep(350);
    return ok;
}

/* Checkbox by AutomationId. Preferred over the name variant: the visible
 * labels carry long parenthetical suffixes that are easy to get wrong. */
static BOOL ensure_checkbox_id(UiaCtx *ctx, UiaEl *win, const wchar_t *id,
                               const wchar_t *label, int want)
{
    UiaEl *el = uia_find_by_id(ctx, win, id);
    int state = -1;

    if (!el) {
        log_write(LG_FAIL, L"Checkbox id \"%s\" not found", id);
        return FALSE;
    }
    uia_scroll_into_view(el);

    if (!uia_get_toggle(el, &state)) {
        log_write(LG_FAIL, L"Cannot read checkbox \"%s\"", label);
        uia_release(el);
        return FALSE;
    }
    if (state != want) {
        log_write(LG_WARN, L"%-44s was %s, correcting", label, state ? L"on" : L"off");
        if (!uia_set_toggle(el, want) || !uia_get_toggle(el, &state) || state != want) {
            log_write(LG_FAIL, L"Could not set \"%s\" to %s", label, want ? L"on" : L"off");
            uia_release(el);
            return FALSE;
        }
    }
    log_write(LG_OK, L"%-44s %s", label, want ? L"on" : L"off");
    uia_release(el);
    return TRUE;
}

/* How many quarter-seconds to wait for a drop-down to finish opening. */
#define DROPDOWN_TRIES 10

/* Enough for the NVENC patch list, which runs to dozens of driver builds. */
#define COMBO_MAX_ITEMS 192

/* Candidate windows for an open combo drop-down.
 *
 * A drop-down is a window of its own rather than a part of the wizard, so a
 * search rooted at the wizard never finds its entries. Unlike the dialog
 * search above this one does not look at the title: a drop-down has none. */
typedef struct { DWORD pid; HWND skip; HWND list[8]; int n; } PopupList;

static BOOL CALLBACK enum_dropdown_cb(HWND h, LPARAM lp)
{
    PopupList *s = (PopupList *)lp;
    DWORD      pid = 0;

    GetWindowThreadProcessId(h, &pid);
    if (pid != s->pid || h == s->skip) return TRUE;
    if (!IsWindowVisible(h))           return TRUE;
    s->list[s->n++] = h;
    return s->n < (int)(sizeof(s->list) / sizeof(s->list[0]));
}

/* The entries of a drop-down that has just been opened.
 *
 * Returns how many were stored; the caller releases each one. Only the
 * process's other visible windows are searched, never the wizard itself: the
 * tweak page has list items of its own and picking one of those by mistake
 * would be worse than failing. When nothing is found the windows that were
 * looked at are logged with their class names, so the next run says what the
 * drop-down actually is rather than leaving it to be guessed at again. */
static int dropdown_items(UiaCtx *ctx, const wchar_t *id, UiaEl **out, int max,
                          BOOL explain)
{
    PopupList s;
    int       i;

    s.pid  = g_nvcs_pid;
    s.skip = g_nvcs_hwnd;
    s.n    = 0;
    if (!g_nvcs_pid) return 0;
    EnumWindows(enum_dropdown_cb, (LPARAM)&s);

    for (i = 0; i < s.n; i++) {
        UiaEl *root = uia_from_hwnd(ctx, s.list[i]);
        int    n;

        if (!root) continue;
        n = uia_find_all_of_type(ctx, root, CT_LISTITEM, out, max);
        uia_release(root);
        if (n > 0) return n;
    }

    if (!explain) return 0;

    log_write(LG_WARN, L"No drop-down appeared for \"%s\"; NVCleanstall has %d "
                       L"other visible window(s)", id, s.n);
    for (i = 0; i < s.n; i++) {
        wchar_t cls[64] = L"";
        RECT    r = { 0, 0, 0, 0 };

        GetClassNameW(s.list[i], cls, 64);
        GetWindowRect(s.list[i], &r);
        log_write(LG_INFO, L"    window class \"%s\" at %ld,%ld %ldx%ld",
                  cls, r.left, r.top, r.right - r.left, r.bottom - r.top);
    }
    return 0;
}

/* Which entry was actually selected, in NVCleanstall's own numbering.
 *
 * NVCleanstall counts the blank entry its NVENC list opens with, so the entry
 * this program calls 0 is the one it saves as 1. Comparing its saved settings
 * against the manifest would report that difference as a failed selection, so
 * what gets compared is the position of the entry that was chosen. */
typedef struct { const wchar_t *id; int raw; } ComboChoice;

static ComboChoice g_combo_choice[] = {
    { L"MSIPriority",        -1 },
    { L"NvEncPatchVersions", -1 },
};

static void combo_remember(const wchar_t *id, int raw)
{
    size_t i;

    for (i = 0; i < sizeof(g_combo_choice) / sizeof(g_combo_choice[0]); i++)
        if (wcscmp(g_combo_choice[i].id, id) == 0)
            g_combo_choice[i].raw = raw;
}

static int combo_chosen(const wchar_t *id)
{
    size_t i;

    for (i = 0; i < sizeof(g_combo_choice) / sizeof(g_combo_choice[0]); i++)
        if (wcscmp(g_combo_choice[i].id, id) == 0)
            return g_combo_choice[i].raw;
    return -1;
}

/* Does this drop-down entry belong to this driver build?
 *
 * The NVENC entries read "621.40 / GeForce / DCH": the build the patch was
 * made for, then what it is for. Only the build matters here, and it has to
 * match exactly. A patch is a list of byte offsets into one specific
 * nvencodeapi64.dll. Pointed at a different build it does not do a worse job
 * of patching that build, it writes over whatever happens to lie at those
 * offsets, which is how a package that looked fine came to be rolled straight
 * back out by the installer.
 *
 * The length check stops "621.4" from matching "621.40 / GeForce / DCH". */
static BOOL entry_is_version(const wchar_t *name, const wchar_t *version)
{
    size_t n;

    if (!name || !version || !version[0]) return FALSE;
    n = wcslen(version);
    if (_wcsnicmp(name, version, n) != 0) return FALSE;
    return name[n] == L'\0' || name[n] == L' ' || name[n] == L'\t';
}

/* Case-insensitive substring, which the C library does not provide for wide
 * strings. Only used on drop-down entry names, which are short. */
static BOOL name_has(const wchar_t *hay, const wchar_t *needle)
{
    size_t n = wcslen(needle);

    if (!hay || !n) return FALSE;
    for (; *hay; hay++)
        if (_wcsnicmp(hay, needle, n) == 0) return TRUE;
    return FALSE;
}

/* Move a combo to the entry at the given index, or to one for a given build.
 *
 * These combos expose no UI Automation pattern at all: no Selection, no
 * Value, no ExpandCollapse, not even LegacyIAccessible. Three releases drove
 * them by focusing the control and sending key presses, and the logs say that
 * never once worked. The runs that looked like successes were NVCleanstall
 * selecting an entry itself, which it does when the driver being packaged has
 * a patch of its own build number. The first driver to arrive with no exact
 * match in the list left the combo empty, and NVCleanstall then refused to
 * leave the page.
 *
 * So this does what a person does. It clicks the control to open the
 * drop-down, reads the entries out of the window that appears - they exist as
 * elements only while the list is down, which is why every dump of a closed
 * combo showed a control with no children - and selects the one asked for
 * through its own SelectionItem pattern, falling back to clicking it. The
 * entry is then logged by name, which is the read-back this page has never
 * had: "621.40 / GeForce / DCH" in the log means that is what is in the box.
 *
 * With "require" set, the index is ignored and the entry has to be one built
 * for that driver. Nothing matching means nothing is selected and FALSE comes
 * back, which is the honest answer: the caller then decides what to do
 * without the patch. Simply taking the newest entry, which is what the list
 * offers first, is how 621.47 came to be packaged with a 621.40 patch.
 * NVCleanstall accepted it and built it, and NVIDIA's installer then unwound
 * the entire install in 55 seconds while reporting success.
 *
 * Key presses stay as a fallback for the case where no drop-down window can
 * be found, since they are no worse than doing nothing. Enter is never sent:
 * on a wizard page it can reach the default button and move the page on. */
static BOOL combo_pick(UiaCtx *ctx, UiaEl *win, const wchar_t *id, int index,
                       const wchar_t *require)
{
    UiaEl  *el = uia_find_by_id(ctx, win, id);
    UiaEl  *items[COMBO_MAX_ITEMS];
    int     raw[COMBO_MAX_ITEMS];
    wchar_t name[256]    = L"";
    wchar_t focused[128] = L"";
    RECT    r;
    int     count = 0, want = index, i;
    BOOL    picked = FALSE, enabled = TRUE, capped = FALSE;

    if (!el) {
        log_write(LG_WARN, L"Combo \"%s\" not found", id);
        return FALSE;
    }
    uia_scroll_into_view(el);

    if (uia_is_enabled(el, &enabled) && !enabled) {
        log_write(LG_WARN, L"Combo \"%s\" is disabled - left at default", id);
        uia_release(el);
        return FALSE;
    }

    /* A synthesised click goes to the window in front, as a key press does. */
    if (g_nvcs_hwnd && GetForegroundWindow() != g_nvcs_hwnd) {
        SetForegroundWindow(g_nvcs_hwnd);
        Sleep(250);
        if (GetForegroundWindow() != g_nvcs_hwnd)
            log_write(LG_WARN, L"NVCleanstall is not the window in front, so the "
                               L"input meant for \"%s\" may land in another "
                               L"program", id);
    }

    if (!uia_get_rect(el, &r)) {
        log_write(LG_WARN, L"Combo \"%s\" has no place on screen - left at "
                           L"default", id);
        uia_release(el);
        return FALSE;
    }

    /* The list is waited for rather than assumed to be up after a fixed pause:
     * a drop-down animates open, and how long that takes is not ours to
     * predict. The last attempt is the one that reports what it saw. */
    click_point((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    for (i = 0; i < DROPDOWN_TRIES && count <= 0; i++) {
        Sleep(250);
        count = dropdown_items(ctx, id, items, COMBO_MAX_ITEMS,
                               i == DROPDOWN_TRIES - 1);
    }

    /* A list that fills the array was probably cut short by it. Only the top
     * of the list is ever picked from, so this changes nothing about what is
     * selected, but a total that is really a limit should not be logged as
     * though it were a count. */
    capped = (count >= COMBO_MAX_ITEMS);

    /* The NVENC list opens with a nameless entry above the real ones, and
     * selecting it is what "no version chosen" means to NVCleanstall: the
     * first run of this code picked it, reported success, and was then told
     * to select a patch version. A blank is not something a person would pick
     * out of a list, so it is not something an index should land on either. */
    if (count > 0) {
        int keep = 0;

        for (i = 0; i < count; i++) {
            wchar_t n[256] = L"";

            if (uia_get_name(items[i], n, 256) && n[0]) {
                raw[keep]     = i;
                items[keep++] = items[i];
            } else {
                uia_release(items[i]);
            }
        }
        if (keep != count)
            log_write(LG_INFO, L"%-44s %d of %d entries are blank and are not "
                               L"counted", id, count - keep, count);
        count = keep;
    }

    /* With a build required, the index means nothing: what matters is whether
     * the list holds an entry made for that build. If it does not, nothing is
     * selected and the list is shut again. Picking the nearest thing would be
     * worse than picking nothing, because nothing is a state the caller can
     * recover from and a wrong patch is not. */
    if (count > 0 && require) {
        wchar_t newest[256] = L"";
        int     match = -1, loose = -1;

        uia_get_name(items[0], newest, 256);

        for (i = 0; i < count; i++) {
            wchar_t n[256] = L"";

            if (!uia_get_name(items[i], n, 256) || !entry_is_version(n, require))
                continue;

            /* The list holds a patch per driver per card family per driver
             * model, so the version alone does not identify one. This program
             * packages the GeForce DCH driver, and the Quadro entry for the
             * same version patches a file that package does not contain,
             * which is the same mistake as using the wrong version. Anything
             * else that matches the version is kept as a second choice rather
             * than thrown away, since one of them is still far likelier to be
             * right than no patch at all. */
            if (loose < 0) loose = i;
            if (name_has(n, L"GeForce") && name_has(n, L"DCH")) {
                match = i;
                break;
            }
        }

        if (match < 0 && loose >= 0) {
            wchar_t n[256] = L"";

            uia_get_name(items[loose], n, 256);
            log_write(LG_WARN, L"%-44s has no GeForce DCH entry for driver %s. "
                               L"Taking \"%s\", which is the right driver but not "
                               L"the expected kind.", id, require, n);
            match = loose;
        }

        if (match < 0) {
            log_write(LG_WARN, L"%-44s offers nothing built for driver %s. The "
                               L"newest it has is \"%s\", which is for a "
                               L"different driver and will not be used.",
                      id, require, newest);
            for (i = 0; i < count; i++) uia_release(items[i]);
            click_point((r.left + r.right) / 2, (r.top + r.bottom) / 2);
            Sleep(250);
            uia_release(el);
            return FALSE;
        }
        want = match;
    }

    if (count > 0) {
        if (want < 0) want = 0;
        if (want >= count) {
            log_write(LG_WARN, L"%-44s entry %d was asked for but the list holds "
                               L"%d - taking the last one", id, index, count);
            want = count - 1;
        }

        uia_get_name(items[want], name, 256);
        uia_scroll_into_view(items[want]);

        picked = uia_select(items[want]);
        if (!picked) {
            RECT ir;
            if (uia_get_rect(items[want], &ir))
                picked = click_point((ir.left + ir.right) / 2,
                                     (ir.top + ir.bottom) / 2);
        }
        Sleep(300);

        for (i = 0; i < count; i++) uia_release(items[i]);
    }

    if (picked) {
        combo_remember(id, raw[want]);
        log_write(LG_OK, L"%-44s entry %d of %s%d: \"%s\"", id, want,
                  capped ? L"at least " : L"", count, name);
        uia_release(el);
        return TRUE;
    }

    /* Either no drop-down was found or the entry refused to select. Click the
     * control again so an open list is not left hanging over the page, then
     * try the keys. */
    click_point((r.left + r.right) / 2, (r.top + r.bottom) / 2);
    Sleep(250);
    log_write(LG_WARN, L"%-44s could not be set from its drop-down - trying key "
                       L"presses, which have never been shown to move this "
                       L"control", id);

    if (!uia_set_focus(el)) {
        log_write(LG_WARN, L"Could not focus \"%s\" - left at default", id);
        uia_release(el);
        return FALSE;
    }
    Sleep(250);

    /* SetFocus can report success without focus having moved. */
    if (uia_focused_id(ctx, focused, 128) && _wcsicmp(focused, id) != 0)
        log_write(LG_WARN, L"Keyboard focus is on \"%s\" rather than \"%s\" - the "
                           L"presses will go to the wrong control", focused, id);

    send_key(VK_HOME, 1);
    send_key(VK_DOWN, index);
    Sleep(350);

    uia_release(el);
    return FALSE;
}

/* What NVCleanstall itself says the combos ended up on, read once it has
 * exited.
 *
 * NVCleanstall rewrites PreviousTweaks from its own UI as it shuts down, so
 * this is as close to a read-back as controls with no UI Automation patterns
 * are going to get, and it has to wait for the shutdown. 1.2.1 asked the
 * moment the Finished page appeared, with NVCleanstall still running, which
 * only read back the manifest this program had written before the run: it
 * reported a match every time and proved nothing.
 *
 * What it compares against is the entry combo_pick actually selected, not the
 * manifest. Those are not the same number: NVCleanstall counts the blank
 * entry at the top of its NVENC list, so the entry chosen as 0 here is saved
 * as 1 there, and comparing against the manifest reported that as a failure
 * on a run that had plainly worked.
 *
 * A match still proves less than it looks wherever the chosen entry happens
 * to equal what tw_write_manifest wrote before the run, since nothing here
 * can tell an unchanged value from one NVCleanstall wrote itself. The checks
 * that do carry weight are elsewhere: the entry name in the log, which comes
 * from the control, and the wizard leaving the tweak page at all, which
 * NVCleanstall only allows once a patch version is set.
 *
 * A mismatch warns rather than fails. By the time this runs the wizard has
 * been let go of, and the interrupt priority is written to the device key
 * after the install as well, so a missed selection costs the baked-in
 * setting rather than the run. */
static void combo_read_back(BOOL tweaks_set, BOOL exited)
{
    static const wchar_t *const keys[] = { L"MSIPriority", L"NvEncPatchVersions" };
    size_t i;

    if (!tweaks_set) return;
    if (!exited) {
        log_write(LG_WARN, L"NVCleanstall was terminated before it could save its "
                           L"settings, so the combo selections cannot be read back");
        return;
    }

    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        int want = combo_chosen(keys[i]);
        int got  = -1;

        if (want < 0) {
            log_write(LG_WARN, L"%-44s was never set, so there is nothing to "
                               L"read back", keys[i]);
            continue;
        }
        if (!tw_read_int(keys[i], &got)) {
            log_write(LG_WARN, L"Could not read \"%s\" back from NVCleanstall's "
                               L"settings", keys[i]);
            continue;
        }
        if (got == want)
            log_write(LG_OK, L"%-44s reads back as %d", keys[i], got);
        else
            log_write(LG_WARN, L"%-44s reads back as %d, but entry %d was the one "
                               L"selected", keys[i], got, want);
    }
}

/* ====================================================================
 *  Page 1 - driver version
 * ==================================================================== */

static BOOL page_driver(UiaCtx *ctx, UiaEl *win, const NvDriverInfo *cur,
                        wchar_t *avail_out, BOOL *up_to_date, BOOL force)
{
    UiaEl *pkg;
    wchar_t pkgname[256] = L"";

    *up_to_date = FALSE;

    /* Cross-check the wizard's own reading against the registry. */
    pkg = uia_find_by_id(ctx, win, ID_CURRENT_VERSION);
    if (pkg) {
        wchar_t shown[64] = L"";
        if (uia_get_name(pkg, shown, 64) && shown[0] &&
            wcscmp(shown, cur->nv_version) != 0)
            log_write(LG_WARN, L"Wizard shows current driver %s, registry says %s",
                      shown, cur->nv_version);
        uia_release(pkg);
    }

    /* BestDriver holds the package filename, but it is EMPTY until the online
     * version lookup finishes - the combo still reads "Loading...". Polling
     * for a non-empty name is what makes this reliable. */
    pkg = uia_wait_for_id(ctx, win, ID_BEST_DRIVER, 15000);
    if (!pkg) {
        log_write(LG_FAIL, L"Control id \"%s\" not found on the driver page",
                  ID_BEST_DRIVER);
        return FALSE;
    }
    log_write(LG_INFO, L"Waiting for the online driver lookup...");
    if (!uia_wait_nonempty_name(pkg, pkgname, 256, 90000)) {
        log_write(LG_FAIL, L"The wizard never reported an available driver "
                           L"(still loading after 90 s) - check connectivity.");
        uia_release(pkg);
        return FALSE;
    }
    uia_release(pkg);

    if (!nv_version_from_package_name(pkgname, avail_out, 16)) {
        log_write(LG_FAIL, L"Unrecognised package name: %s", pkgname);
        return FALSE;
    }
    log_write(LG_INFO, L"Installed: %s   Available: %s", cur->nv_version, avail_out);
    log_write(LG_INFO, L"Package:   %s", pkgname);

    if (nv_compare_versions(cur->nv_version, avail_out) >= 0) {
        *up_to_date = TRUE;
        if (!force)
            return TRUE;
        log_write(LG_WARN, L"Already on %s - continuing anyway (--force). "
                           L"This reinstalls the same version cleanly.", avail_out);
    }

    {
        UiaEl *radio = uia_find_by_id(ctx, win, ID_RADIO_AUTODETECT);
        BOOL sel = FALSE;
        if (!radio) {
            log_write(LG_FAIL, L"Radio id \"%s\" not found", ID_RADIO_AUTODETECT);
            return FALSE;
        }
        if (!uia_is_selected(radio, &sel)) sel = FALSE;
        if (!sel) uia_select(radio);
        if (!uia_is_selected(radio, &sel) || !sel) {
            log_write(LG_FAIL, L"Could not select \"Install best driver for my hardware\"");
            uia_release(radio);
            return FALSE;
        }
        uia_release(radio);
        log_write(LG_OK, L"Source: install best driver for my hardware");
    }

    /* By id, not by label: the real names carry long suffixes
     * ("... bypass Cloudflare content delivery network in problem areas"). */
    if (!ensure_checkbox_id(ctx, win, ID_FALLBACK_SERVERS, L"Use fallback servers", 0))
        return FALSE;
    ensure_checkbox_id(ctx, win, ID_CHECK_BACKGROUND,
                       L"Periodic background update check", 1);

    return click_by_id(ctx, win, ID_BUTTON_NEXT);
}

/* ====================================================================
 *  Page 2 - components
 * ==================================================================== */

static BOOL page_components(UiaCtx *ctx, UiaEl *win)
{
    wchar_t checked[1024] = L"";
    int n;

    /* "Minimum" leaves only the required display driver ticked. */
    if (!click_by_id(ctx, win, ID_BUTTON_MINIMUM))
        return FALSE;
    Sleep(600);

    /* Rows are ListItems wrapping an unnamed CheckBox, so the label has to be
     * read from the row rather than the box. */
    n = uia_list_checked_items(ctx, win, checked, 1024);
    if (n < 0) {
        log_write(LG_FAIL, L"Could not enumerate the component list");
        return FALSE;
    }
    log_write(LG_INFO, L"Components ticked (%d): %s", n, checked[0] ? checked : L"(none)");

    if (n != 1 || !wcsstr(checked, COMPONENT_REQUIRED)) {
        log_write(LG_FAIL, L"Expected only \"%s\" to be selected", COMPONENT_REQUIRED);
        return FALSE;
    }
    log_write(LG_OK, L"Components: display driver only");
    return click_by_id(ctx, win, ID_BUTTON_NEXT);
}

/* ====================================================================
 *  Page 3 - tweaks
 * ==================================================================== */

static BOOL page_tweaks(UiaCtx *ctx, UiaEl *win, const wchar_t *avail)
{
    size_t n, i;
    const Tweak *m = tw_manifest(&n);
    BOOL all_ok = TRUE;

    /* Every checkbox on this page has an AutomationId identical to its key in
     * PreviousTweaks, so each one is driven directly. That is far steadier
     * than clicking "Use Previous Settings" and hoping: one of these labels is
     * empty (RebuildSignatureEAC) and would never match by name. */
    log_write(LG_STEP, L"Setting every tweak by AutomationId");

    for (i = 0; i < n; i++) {
        if (m[i].type != TW_BOOL) continue;
        if (!ensure_checkbox_id(ctx, win, m[i].key,
                                m[i].ui_name ? m[i].ui_name : m[i].key, m[i].num))
            all_ok = FALSE;
        /* The expert tweaks are hidden until this one is on. */
        if (wcscmp(m[i].key, L"ShowExpertOptions") == 0)
            Sleep(600);
    }

    if (!all_ok) {
        log_write(LG_FAIL, L"Tweak page does not match the manifest - stopping "
                           L"before anything is built.");
        return FALSE;
    }

    /* The Interrupt Policy/Priority and NVENC-target combos expose no UI
     * Automation pattern and, while closed, no children either. A dump reads:
     *
     *     MSIPriority: type=50003 enabled=yes patterns=none 0 descendant(s)
     *
     * which for three releases was read as "nothing can drive this". It only
     * means nothing can drive it while it is shut. combo_pick opens the list
     * first, and the entries inside it are ordinary selectable elements.
     *
     * NvEncPatchVersions is the one that cannot be left: the patch rewrites a
     * driver DLL while NVCleanstall builds the package, so there is no
     * afterwards to fix it up in, and with the patch ticked and no version
     * chosen Next does nothing but raise a dialog. The entry has to be the
     * one built for the driver being packaged, which is not always on offer:
     * TechPowerUp publishes a patch per driver build, days or weeks behind
     * the driver itself.
     *
     * The interrupt priority is set here too. Writing it to the device key
     * after the install does work, but only for the install that just ran:
     * the next driver package carries the default again. Choosing it on this
     * page bakes it into the package instead. nv_set_interrupt_priority stays
     * where it is, because it is the only half of this that can read the
     * result back and prove it. */
    {
        UiaEl *el = uia_find_by_id(ctx, win, L"MSIPolicy");
        if (el) {
            log_write(LG_INFO, L"%-44s left alone (the manifest asks for "
                               L"NVCleanstall's own default)", L"MSIPolicy");
            uia_release(el);
        } else {
            log_write(LG_WARN, L"Combo \"MSIPolicy\" not found");
        }
    }
    combo_pick(ctx, win, L"MSIPriority", tw_int(L"MSIPriority", 3), NULL);

    /* No patch for this driver means the patch comes off, and the same goes
     * for a patch that simply will not set: NVCleanstall holds the page shut
     * until the combo has something in it. Either way the run goes on without
     * the patch rather than losing a staged driver to a dialog nobody asked
     * for, or shipping a package the installer will later unwind.
     *
     * Dropping the patch is a real change to what gets built, so it is said
     * plainly in the log rather than quietly worked around. Losing the
     * encoding session limit is a small thing next to a driver that installs
     * and then removes itself. */
    if (!combo_pick(ctx, win, L"NvEncPatchVersions",
                    tw_int(L"NvEncPatchVersions", 0), avail)) {
        log_write(LG_WARN, L"No NVENC patch for driver %s. Unticking the patch so "
                           L"the package can still be built - this driver will "
                           L"install WITHOUT the encoding session limit patch.",
                  (avail && avail[0]) ? avail : L"(unknown)");
        if (!ensure_checkbox_id(ctx, win, L"NvEncPatch",
                                L"Apply NVENC Video Encoding Session Limit Patch", 0)) {
            log_write(LG_FAIL, L"The NVENC patch could not be unticked either, so "
                               L"NVCleanstall will not leave this page.");
            return FALSE;
        }
    }

    log_write(LG_OK, L"All tweak checkboxes set and read back");
    return click_by_id(ctx, win, ID_BUTTON_NEXT);
}

/* ====================================================================
 *  Finished page - build the package
 * ==================================================================== */

static BOOL wait_file_stable(const wchar_t *path, DWORD timeout_ms,
                             volatile LONG *cancel)
{
    DWORD start = GetTickCount();
    LARGE_INTEGER last = { 0 };
    int stable = 0;

    for (;;) {
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (cancelled(cancel)) return FALSE;

        if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) {
            LARGE_INTEGER sz;
            sz.LowPart  = fad.nFileSizeLow;
            sz.HighPart = (LONG)fad.nFileSizeHigh;

            if (sz.QuadPart > 0 && sz.QuadPart == last.QuadPart) {
                if (++stable >= 5) {           /* unchanged for ~5 s */
                    log_write(LG_OK, L"Package built: %.1f MB",
                              (double)sz.QuadPart / (1024.0 * 1024.0));
                    return TRUE;
                }
            } else {
                stable = 0;
                last = sz;
            }
        }
        if (GetTickCount() - start >= timeout_ms) {
            log_write(LG_FAIL, L"Package build did not finish within %lu minutes",
                      timeout_ms / 60000);
            return FALSE;
        }
        Sleep(1000);
    }
}

static BOOL page_build(UiaCtx *ctx, UiaEl *win, DWORD nvcs_pid,
                       const wchar_t *pkg_path, volatile LONG *cancel)
{
    HWND dlg = NULL;
    UiaEl *droot = NULL, *edit = NULL;
    DWORD start;
    BOOL ok = FALSE;

    if (!click_by_id(ctx, win, ID_BUILD_PACKAGE))
        return FALSE;

    /* Save dialog */
    start = GetTickCount();
    while (!proc_dialog_window(nvcs_pid, &dlg)) {
        if (cancelled(cancel)) return FALSE;
        if (GetTickCount() - start > 30000) {
            log_write(LG_FAIL, L"Save dialog did not appear");
            return FALSE;
        }
        Sleep(300);
    }

    droot = uia_from_hwnd(ctx, dlg);
    if (!droot) {
        log_write(LG_FAIL, L"Could not attach to the save dialog");
        return FALSE;
    }

    edit = uia_wait_for_name(ctx, droot, L"File name:", CT_EDIT, 10000);
    if (!edit) edit = uia_find_by_name(ctx, droot, L"File name", CT_EDIT);
    if (!edit) {
        log_write(LG_FAIL, L"File name field not found in the save dialog");
        uia_release(droot);
        return FALSE;
    }

    if (uia_set_value(edit, pkg_path)) {
        wchar_t back[NVDK_MAX_PATH] = L"";
        uia_get_value(edit, back, NVDK_MAX_PATH);
        log_write(LG_INFO, L"Save path: %s", back);
        ok = click_named(ctx, droot, L"Save", CT_BUTTON);
    } else {
        log_write(LG_FAIL, L"Could not set the save path");
    }
    uia_release(edit);
    uia_release(droot);
    if (!ok) return FALSE;

    log_write(LG_STEP, L"Building package (this downloads the driver, ~1 GB)");
    return wait_file_stable(pkg_path, T_BUILD_MS, cancel);
}

/* ====================================================================
 *  Main sequence
 * ==================================================================== */

/* Ask NVCleanstall to quit. TRUE when it went on its own.
 *
 * The distinction matters to combo_read_back: a process that had to be
 * terminated never reached the code that saves its settings, so there is
 * nothing of its own in the registry to compare against. */
static BOOL close_nvcleanstall(HANDLE proc, DWORD pid)
{
    HWND h = NULL;

    if (proc_main_window(pid, &h) && h)
        PostMessageW(h, WM_CLOSE, 0, 0);
    if (!proc) return FALSE;
    if (WaitForSingleObject(proc, 8000) == WAIT_TIMEOUT) {
        log_write(LG_WARN, L"NVCleanstall did not exit; terminating");
        TerminateProcess(proc, 0);
        return FALSE;
    }
    return TRUE;
}

/* Remember a package that installed cleanly.
 *
 * This is the whole input to the recovery below, so it is written only after
 * the installed version has been read back off the machine and matched. A
 * package that merely built, or merely ran, is not evidence of anything: the
 * installer that wrecked this machine twice on 8 Dec 2026 exited 0 both
 * times. */
static void remember_good_package(const RunConfig *cfg, const wchar_t *pkg,
                                  const wchar_t *version, const wchar_t *sha)
{
    WritePrivateProfileStringW(L"recovery", L"LastGoodPackage", pkg,
                               cfg->config_ini);
    WritePrivateProfileStringW(L"recovery", L"LastGoodVersion", version,
                               cfg->config_ini);
    WritePrivateProfileStringW(L"recovery", L"LastGoodSha256", sha,
                               cfg->config_ini);
    log_write(LG_INFO, L"Recorded as the package to fall back to if a later "
                       L"install fails.");
}

/* Put the last driver that installed cleanly back on the machine.
 *
 * An install that removes the driver it is replacing and then fails leaves
 * the machine with no display driver at all. Windows falls back to its basic
 * adapter, everything that wanted the GPU stops, and the program that caused
 * it used to print one line and exit. That happened twice on 8 Dec 2026, and
 * both times the way out was identical and entirely mechanical: run the last
 * package that worked. There is no reason a person should be left to work
 * that out from a log while their screen is at 1024x768.
 *
 * It is deliberately narrow. One recorded package, the one this program
 * itself watched install and verified afterwards, hash-pinned the same way
 * the forward install is, staged to the admin-only directory and run from
 * there. It does not search the disk or take the newest file it can find: a
 * wrong guess here costs another twenty minutes and another black screen.
 *
 * Returning TRUE means a driver is on the machine again, not that the run
 * succeeded. The run did not: the caller still reports it as aborted. */
static BOOL recover_last_good(const RunConfig *cfg, NvDriverInfo *after)
{
    wchar_t last[NVDK_MAX_PATH] = L"", want[80] = L"", got[80] = L"";
    wchar_t staged[NVDK_MAX_PATH];
    const wchar_t *leaf;
    DWORD   exitcode = 0;
    BOOL    writable = TRUE;

    GetPrivateProfileStringW(L"recovery", L"LastGoodPackage", L"", last,
                             NVDK_MAX_PATH, cfg->config_ini);
    GetPrivateProfileStringW(L"recovery", L"LastGoodSha256", L"", want,
                             80, cfg->config_ini);

    if (!last[0]) {
        log_write(LG_WARN, L"No package is on record as having installed "
                           L"cleanly, so there is nothing to fall back to. A "
                           L"driver has to be installed by hand.");
        return FALSE;
    }
    if (!file_present(last)) {
        log_write(LG_WARN, L"The last package that worked is recorded as %s, "
                           L"and it is not there any more.", last);
        return FALSE;
    }

    log_write(LG_STEP, L"Putting the last working driver back");
    log_write(LG_INFO, L"Falling back to %s", last);

    /* Pinned exactly as the forward install is. A package kept on the Desktop
     * for weeks is more exposed than one built minutes ago, not less. */
    if (!sec_sha256_file(last, got, 80)) {
        log_write(LG_FAIL, L"Could not hash the fallback package");
        return FALSE;
    }
    if (want[0] && _wcsicmp(want, got) != 0) {
        log_write(LG_FAIL, L"The fallback package no longer matches the hash "
                           L"recorded when it installed. Not running it.");
        return FALSE;
    }

    leaf = wcsrchr(last, L'\\');
    _snwprintf(staged, NVDK_MAX_PATH, L"%s\\%s", cfg->exec_dir,
               leaf ? leaf + 1 : last);
    staged[NVDK_MAX_PATH - 1] = L'\0';

    if (!CopyFileW(last, staged, FALSE)) {
        log_write(LG_FAIL, L"Could not stage the fallback package (%lu)",
                  GetLastError());
        return FALSE;
    }
    if (!sec_path_is_nonadmin_writable(staged, &writable) || writable) {
        log_write(LG_FAIL, L"The staged fallback package is writable by a "
                           L"non-admin. Not running it.");
        DeleteFileW(staged);
        return FALSE;
    }

    log_write(LG_INFO, L"Installing it - the screen may go black again.");
    if (!install_run(staged, T_INSTALL_MS, &exitcode)) {
        log_write(LG_FAIL, L"The fallback package would not run.");
        DeleteFileW(staged);
        return FALSE;
    }
    log_write(LG_INFO, L"Fallback installer exit code %lu", exitcode);
    DeleteFileW(staged);

    Sleep(5000);
    if (!nv_get_installed(after)) {
        log_write(LG_FAIL, L"Still no driver after the fallback install. This "
                           L"one needs a driver put on by hand.");
        return FALSE;
    }

    log_write(LG_OK, L"Driver %s is back. The upgrade did not happen, but the "
                     L"machine is no worse off than before the run.",
              after->nv_version);
    return TRUE;
}

RunResult wizard_run(const RunConfig *cfg, volatile LONG *cancel)
{
    NvDriverInfo before, after;
    wchar_t nvcs[NVDK_MAX_PATH], script[NVDK_MAX_PATH], pkg[NVDK_MAX_PATH];
    wchar_t runpkg[NVDK_MAX_PATH];
    wchar_t avail[16] = L"", pshell[NVDK_MAX_PATH], args[NVDK_MAX_PATH], hash[80];
    HANDLE hproc = NULL;
    DWORD pid = 0, exitcode = 0;
    HWND hwnd = NULL;
    UiaCtx *ctx = NULL;
    UiaEl *win = NULL;
    SYSTEMTIME st;
    RunResult result = RUN_ERROR;
    BOOL up_to_date = FALSE;
    BOOL tweaks_set = FALSE;

    log_write(LG_STEP, L"Preflight");

    if (!sec_is_elevated()) {
        log_write(LG_FAIL, L"Not running elevated.");
        return RUN_ABORTED;
    }
    log_write(LG_OK, L"Running elevated");

    if (!nv_get_installed(&before)) {
        log_write(LG_FAIL, L"No NVIDIA display adapter found");
        return RUN_ABORTED;
    }
    log_write(LG_OK, L"%s - driver %s (%s)", before.desc, before.nv_version,
              before.raw_version);

    if (!check_settings_capture())
        return RUN_ABORTED;

    /* Reported here rather than in cfg_load, which runs before there is
     * anywhere to report to. Swapping out the executable we are about to run
     * elevated is not something to do quietly. */
    if (cfg->nvcs_relocated)
        log_write(LG_WARN, L"config.ini pointed at %s, which is gone. Using %s",
                  cfg->nvcs_prev, cfg->nvcleanstall);

    if (!file_present(cfg->nvcleanstall)) {
        wchar_t cand[NVCS_SEARCH_MAX][NVDK_MAX_PATH];
        int     n, i;

        log_write(LG_FAIL, L"NVCleanstall 1.19.0 not found. Checked:");
        n = nvcs_candidates(cand);
        for (i = 0; i < n; i++)
            log_write(LG_INFO, L"    %s", cand[i]);
        log_write(LG_INFO, L"Set [paths] NVCleanstall in %s to point at it.",
                  cfg->config_ini);
        return RUN_ABORTED;
    }

    if (!stage_input(cfg, cfg->nvcleanstall, L"NVCleanstall.exe", TRUE,
                     L"nvcleanstall_sha256", nvcs))
        return RUN_ABORTED;
    if (!stage_input(cfg, cfg->post_script, L"NvPostInstall.ps1", FALSE,
                     L"postinstall_sha256", script))
        return RUN_ABORTED;

    clear_stale_workspace();

    log_write(LG_STEP, L"Writing tweak manifest");
    if (!tw_write_manifest())
        return RUN_ABORTED;
    if (!tw_verify_registry(NULL, 0)) {
        log_write(LG_FAIL, L"Tweak manifest did not read back correctly");
        return RUN_ABORTED;
    }
    log_write(LG_OK, L"Manifest verified in the registry");
    log_write(LG_INFO, L"UnattendedReboot is forced off so the post-install "
                       L"script always gets to run.");

    /* ---- drive the wizard ---- */
    log_write(LG_STEP, L"Launching NVCleanstall");
    if (!proc_run(nvcs, NULL, FALSE, 0, NULL, &hproc))
        return RUN_ERROR;
    job_adopt(hproc);
    pid = GetProcessId(hproc);

    {
        DWORD start = GetTickCount();
        while (!proc_main_window(pid, &hwnd)) {
            if (cancelled(cancel)) goto cleanup;
            if (GetTickCount() - start > T_WINDOW_MS) {
                log_write(LG_FAIL, L"NVCleanstall window never appeared");
                goto cleanup;
            }
            Sleep(300);
        }
    }
    Sleep(1200);

    /* Recorded for modal_window, which the page waits use to tell a page that
     * is slow from one that is blocked behind a dialog. */
    g_nvcs_pid  = pid;
    g_nvcs_hwnd = hwnd;

    if (!uia_init(&ctx)) goto cleanup;
    win = uia_from_hwnd(ctx, hwnd);
    if (!win) {
        log_write(LG_FAIL, L"Could not attach UI Automation to NVCleanstall");
        goto cleanup;
    }
    {
        wchar_t title[256] = L"";
        GetWindowTextW(hwnd, title, 256);
        log_write(LG_INFO, L"Window: \"%s\"", title);
        if (wcscmp(title, NVCS_WINDOW_TITLE) != 0)
            log_write(LG_WARN, L"Expected \"%s\". The automation is validated "
                               L"against that build only.", NVCS_WINDOW_TITLE);
    }

    log_write(LG_STEP, L"Checking for a newer driver");
    if (!wait_page(ctx, win, PAGE_DRIVER, T_PAGE_MS, cancel)) { dump_on_failure(ctx, win); goto cleanup; }
    {
        BOOL ok;
        input_guard(TRUE);
        ok = page_driver(ctx, win, &before, avail, &up_to_date, cfg->force);
        input_guard(FALSE);
        if (!ok) { dump_on_failure(ctx, win); goto cleanup; }
    }

    if (up_to_date && !cfg->force) {
        log_write(LG_OK, L"Up to date - driver %s is current. Nothing to do.",
                  before.nv_version);
        result = RUN_UP_TO_DATE;
        goto cleanup;
    }
    log_write(LG_OK, L"Update available: %s -> %s", before.nv_version, avail);

    log_write(LG_STEP, L"Selecting components");
    if (!wait_page(ctx, win, PAGE_COMPONENTS, T_PAGE_MS, cancel)) { dump_on_failure(ctx, win); goto cleanup; }
    {
        BOOL ok;
        input_guard(TRUE);
        ok = page_components(ctx, win);
        input_guard(FALSE);
        if (!ok) { dump_on_failure(ctx, win); goto cleanup; }
    }

    log_write(LG_STEP, L"Applying installation tweaks");
    if (!wait_page(ctx, win, PAGE_TWEAKS, T_PAGE_MS, cancel)) { dump_on_failure(ctx, win); goto cleanup; }
    {
        BOOL ok;
        input_guard(TRUE);
        ok = page_tweaks(ctx, win, avail);
        input_guard(FALSE);
        if (!ok) { dump_on_failure(ctx, win); goto cleanup; }
        tweaks_set = TRUE;
    }

    log_write(LG_STEP, L"Downloading and repacking the driver");
    if (!wait_page(ctx, win, PAGE_FINISHED, T_DOWNLOAD_MS, cancel)) { dump_on_failure(ctx, win); goto cleanup; }

    if (cfg->dry_run) {
        log_write(LG_OK, L"Dry run: reached the Finished page. Stopping before build.");
        result = RUN_ABORTED;
        goto cleanup;
    }

    GetLocalTime(&st);
    _snwprintf(pkg, NVDK_MAX_PATH,
               L"%s\\NVIDIA-%s-clean-%04u%02u%02u-%02u%02u%02u.exe",
               cfg->package_dir, avail, st.wYear, st.wMonth, st.wDay,
               st.wHour, st.wMinute, st.wSecond);
    pkg[NVDK_MAX_PATH - 1] = L'\0';

    log_write(LG_STEP, L"Building the installer package");
    if (!page_build(ctx, win, pid, pkg, cancel)) { dump_on_failure(ctx, win); goto cleanup; }

    /* ---- install ---- */
    log_write(LG_STEP, L"Installing");

    if (!sec_sha256_file(pkg, hash, 80)) {
        log_write(LG_FAIL, L"Could not hash the built package");
        goto cleanup;
    }
    log_write(LG_OK, L"Package saved to %s", pkg);
    log_write(LG_INFO, L"sha256 %s", hash);

    {
        const wchar_t *leaf = wcsrchr(pkg, L'\\');
        wchar_t hash2[80];
        BOOL writable = TRUE;

        /* Clear anything an earlier run left here. Each package is ~800 MB,
         * so leftovers accumulate fast on the system drive. */
        {
            wchar_t glob[NVDK_MAX_PATH];
            WIN32_FIND_DATAW fd;
            HANDLE h;

            _snwprintf(glob, NVDK_MAX_PATH, L"%s\\*.exe", cfg->exec_dir);
            glob[NVDK_MAX_PATH - 1] = L'\0';

            h = FindFirstFileW(glob, &fd);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    wchar_t old[NVDK_MAX_PATH];
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    _snwprintf(old, NVDK_MAX_PATH, L"%s\\%s", cfg->exec_dir, fd.cFileName);
                    old[NVDK_MAX_PATH - 1] = L'\0';
                    if (DeleteFileW(old))
                        log_write(LG_INFO, L"Removed leftover staged package %s", fd.cFileName);
                } while (FindNextFileW(h, &fd));
                FindClose(h);
            }
        }

        _snwprintf(runpkg, NVDK_MAX_PATH, L"%s\\%s", cfg->exec_dir,
                   leaf ? leaf + 1 : L"package.exe");
        runpkg[NVDK_MAX_PATH - 1] = L'\0';

        if (!CopyFileW(pkg, runpkg, FALSE)) {
            log_write(LG_FAIL, L"Could not stage the package for execution (%lu)",
                      GetLastError());
            goto cleanup;
        }
        if (!sec_sha256_file(runpkg, hash2, 80) || _wcsicmp(hash, hash2) != 0) {
            log_write(LG_FAIL, L"Staged copy does not match the package that was built");
            goto cleanup;
        }
        if (!sec_path_is_nonadmin_writable(runpkg, &writable) || writable) {
            log_write(LG_FAIL, L"Run directory is writable by a non-administrator - refusing");
            goto cleanup;
        }
        log_write(LG_OK, L"Running a hash-verified copy from the admin-only directory");
    }

    {
        BOOL exited = close_nvcleanstall(hproc, pid);

        CloseHandle(hproc);
        hproc = NULL;
        combo_read_back(tweaks_set, exited);
    }

    warn_file_holders();
    log_write(LG_INFO, L"Installing the driver - the screen may go black for a moment.");
    if (!install_run(runpkg, T_INSTALL_MS, &exitcode))
        goto cleanup;
    log_write(LG_INFO, L"Installer exit code %lu", exitcode);

    /* The staged copy has served its purpose and the Desktop package is the
     * one that is kept, so drop it rather than leaving ~800 MB per run on
     * the system drive. */
    if (DeleteFileW(runpkg))
        log_write(LG_OK, L"Removed the staged copy (%s)", cfg->exec_dir);
    else
        log_write(LG_WARN, L"Could not remove the staged copy from %s (%lu)",
                  cfg->exec_dir, GetLastError());

    /* ---- verify the install actually landed ---- */
    log_write(LG_STEP, L"Verifying the installed driver");
    Sleep(3000);
    /* An installer that exits 0 has not necessarily installed anything. On
     * 8 Dec 2026 NVIDIA's unwound the whole install, took the old driver with
     * it, disabled its own services and still reported success, all in 55
     * seconds against the nine minutes a real install takes. The only thing
     * that noticed was this check, and all it said was that a version could
     * not be read. Say what is actually true of the machine instead, and name
     * the package that is sitting there ready to be run again. */
    if (!nv_get_installed(&after)) {
        log_write(LG_FAIL, L"Could not read the driver version after install");
        nv_report_missing_driver();

        /* What the 8 Dec 2026 logs actually showed, so nobody else loses an
         * afternoon to it. Three runs removed the driver and exited within
         * five seconds, and setupapi recorded the uninstall followed by no
         * Device Install section at all: the new driver was never attempted,
         * let alone attempted and failed. The fourth run, after those
         * teardowns had cleared whatever stood in the way, installed in 27
         * seconds from the same kind of package. Nothing about the package
         * changed in between. */
        log_write(LG_WARN, L"An installer that takes the old driver off and "
                           L"then stops without putting one on is usually "
                           L"leftover state from earlier driver installs, not "
                           L"a bad package.");
        log_write(LG_WARN, L"The fix is DDU (Display Driver Uninstaller) in "
                           L"safe mode, then installing the package by hand. "
                           L"This program cannot do that part for you.");
        log_write(LG_INFO, L"The package that was built is still at %s.", pkg);

        /* Do not leave the machine without a driver. The run has failed
         * either way; the only question left is whether it failed with a
         * working GPU or a dead one. */
        if (recover_last_good(cfg, &after))
            result = RUN_ABORTED;
        goto cleanup;
    }
    log_write(LG_INFO, L"Driver is now %s (%s)", after.nv_version, after.raw_version);

    if (nv_compare_versions(after.nv_version, avail) != 0) {
        log_write(LG_FAIL, L"Expected %s but found %s. Not running the post-install "
                           L"script - restore your settings manually once the driver "
                           L"is correct.", avail, after.nv_version);
        result = RUN_ABORTED;
        goto cleanup;
    }
    log_write(LG_OK, L"Driver %s installed", after.nv_version);
    remember_good_package(cfg, pkg, after.nv_version, hash);

    /* ---- post-install script ---- */
    log_write(LG_STEP, L"Restoring driver settings (NvPostInstall.ps1)");
    _snwprintf(pshell, NVDK_MAX_PATH,
               L"%s\\System32\\WindowsPowerShell\\v1.0\\powershell.exe",
               _wgetenv(L"SystemRoot") ? _wgetenv(L"SystemRoot") : L"C:\\Windows");
    pshell[NVDK_MAX_PATH - 1] = L'\0';

    _snwprintf(args, NVDK_MAX_PATH,
               L"-NoProfile -ExecutionPolicy Bypass -File \"%s\"", script);
    args[NVDK_MAX_PATH - 1] = L'\0';

    /* No console window: output is relayed into this program's own log, and
     * "n" is fed to the script's reboot prompt so it cannot block. The reboot
     * question is asked once, by this program, at the end. */
    if (!proc_run_logged(pshell, args, "n\r\n", T_INSTALL_MS, &exitcode)) {
        log_write(LG_FAIL, L"Post-install script did not complete");
        goto cleanup;
    }
    log_write(LG_INFO, L"Script exit code %lu", exitcode);

    /* ---- interrupt priority ----
     * The tweak page sets this as well, which is what bakes it into the
     * package. This write covers the install that just ran, and it is the
     * half that can read its own result back and prove it. The driver
     * consults the value when the device restarts, which the reboot below
     * covers. */
    log_write(LG_STEP, L"Setting GPU interrupt priority");
    {
        int want = tw_int(L"MSIPriority", 3);
        wchar_t dev[512] = L"";
        static const wchar_t *names[] = { L"Undefined", L"Low", L"Normal", L"High" };

        if (nv_set_interrupt_priority(want, dev, 512)) {
            log_write(LG_OK, L"DevicePriority = %d (%s) on %s", want,
                      (want >= 0 && want <= 3) ? names[want] : L"?", dev);
            log_write(LG_INFO, L"Takes effect at the next restart.");
        } else {
            log_write(LG_WARN, L"Could not set DevicePriority. Message Signaled "
                               L"Interrupts are still enabled; only the priority "
                               L"is unset.");
        }
    }

    log_write(LG_OK, L"Done.");
    result = RUN_INSTALLED;

cleanup:
    if (win) uia_release(win);
    if (ctx) uia_shutdown(ctx);
    if (hproc) {
        BOOL exited = close_nvcleanstall(hproc, pid);

        CloseHandle(hproc);
        combo_read_back(tweaks_set, exited);
    }
    return result;
}

/* ====================================================================
 *  Fetch Settings - save what the driver is set to right now, so a later
 *  clean install has something to restore.
 * ==================================================================== */

/* Counts "<ProfileSetting" in a .nip, so the outcome is reported from what
 * reached the disk rather than from what the script said it did.
 *
 * Profile Inspector writes the file as UTF-8 with a BOM while declaring
 * encoding="utf-16" in the XML header. The bytes really are UTF-8, so a byte
 * search is right here despite what the declaration claims. Returns -1 when
 * the file cannot be read. */
static int nip_setting_count(const wchar_t *path)
{
    HANDLE      h;
    DWORD       size, got = 0;
    char       *buf;
    const char *p;
    int         n = 0;

    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;

    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size > (8u << 20)) {
        CloseHandle(h);
        return -1;
    }
    buf = (char *)malloc((size_t)size + 1);
    if (!buf) {
        CloseHandle(h);
        return -1;
    }
    if (!ReadFile(h, buf, size, &got, NULL)) {
        free(buf);
        CloseHandle(h);
        return -1;
    }
    CloseHandle(h);
    buf[got] = '\0';

    for (p = buf; (p = strstr(p, "<ProfileSetting")) != NULL; p++)
        n++;

    free(buf);
    return n;
}

/* Documents\NvPostInstall\<leaf>, following a relocated Documents folder the
 * same way the script does. */
static BOOL docs_file(const wchar_t *leaf, wchar_t *out)
{
    wchar_t *docs = NULL;

    if (FAILED(SHGetKnownFolderPath(&k_FOLDERID_Documents, 0, NULL, &docs)) || !docs)
        return FALSE;
    _snwprintf(out, NVDK_MAX_PATH, L"%s\\NvPostInstall\\%s", docs, leaf);
    CoTaskMemFree(docs);
    out[NVDK_MAX_PATH - 1] = L'\0';
    return TRUE;
}

/* Logs size and write time for one saved file. The timestamp is the tell that
 * the script wrote it now rather than leaving an older copy in place. */
static BOOL report_saved(const wchar_t *path, const wchar_t *what)
{
    WIN32_FILE_ATTRIBUTE_DATA fad;
    FILETIME    local;
    SYSTEMTIME  st;

    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad))
        return FALSE;

    FileTimeToLocalFileTime(&fad.ftLastWriteTime, &local);
    FileTimeToSystemTime(&local, &st);
    log_write(LG_OK, L"%s: %lu bytes, written %04d-%02d-%02d %02d:%02d",
              what, fad.nFileSizeLow,
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return TRUE;
}

RunResult wizard_capture(const RunConfig *cfg, volatile LONG *cancel)
{
    wchar_t script[NVDK_MAX_PATH], pshell[NVDK_MAX_PATH], args[NVDK_MAX_PATH];
    wchar_t nip[NVDK_MAX_PATH], dsr[NVDK_MAX_PATH];
    DWORD   exitcode = 0;
    int     count;

    log_write(LG_STEP, L"Fetching your current driver settings");
    log_write(LG_INFO, L"This reads the driver and saves what it finds. "
                       L"Nothing is installed and no setting is changed.");

    if (cancelled(cancel)) return RUN_ABORTED;

    /* Staged exactly like the install path: hash pinned, copied into an
     * admin-only directory and run from there, never from Downloads. */
    if (!stage_input(cfg, cfg->post_script, L"NvPostInstall.ps1", FALSE,
                     L"postinstall_sha256", script))
        return RUN_ABORTED;

    if (cancelled(cancel)) return RUN_ABORTED;

    _snwprintf(pshell, NVDK_MAX_PATH,
               L"%s\\System32\\WindowsPowerShell\\v1.0\\powershell.exe",
               _wgetenv(L"SystemRoot") ? _wgetenv(L"SystemRoot") : L"C:\\Windows");
    pshell[NVDK_MAX_PATH - 1] = L'\0';

    _snwprintf(args, NVDK_MAX_PATH,
               L"-NoProfile -ExecutionPolicy Bypass -File \"%s\" -Capture", script);
    args[NVDK_MAX_PATH - 1] = L'\0';

    /* -Capture never calls Read-Host, so there is nothing to feed it. Its
     * output is relayed into this program's log, which is where the table of
     * captured settings appears. */
    log_write(LG_STEP, L"Running NvPostInstall.ps1 -Capture");
    if (!proc_run_logged(pshell, args, NULL, T_CAPTURE_MS, &exitcode)) {
        log_write(LG_FAIL, L"The capture script did not complete");
        return RUN_ERROR;
    }
    if (exitcode != 0) {
        log_write(LG_FAIL, L"Capture script exited with code %lu", exitcode);
        return RUN_ERROR;
    }

    /* Confirm against the disk rather than trusting the script's own output. */
    log_write(LG_STEP, L"Checking what was saved");
    if (!docs_file(L"MySettings.nip", nip) || !docs_file(L"DsrSettings.json", dsr)) {
        log_write(LG_FAIL, L"Could not locate your Documents folder");
        return RUN_ERROR;
    }

    if (!report_saved(nip, L"Driver profile (MySettings.nip)")) {
        log_write(LG_FAIL, L"Nothing was written to %s", nip);
        return RUN_ERROR;
    }

    count = nip_setting_count(nip);
    if (count < 0) {
        log_write(LG_FAIL, L"The saved profile could not be read back");
        return RUN_ERROR;
    }
    if (count == 0) {
        log_write(LG_FAIL, L"No customized settings found. Change something in "
                           L"the NVIDIA Control Panel, click Apply, then fetch "
                           L"again.");
        return RUN_ABORTED;
    }
    log_write(LG_OK, L"Found %d customized driver setting(s)", count);

    /* DSR is optional: the registry values only exist once DSR has been set
     * at least once, so a miss here is worth saying but is not a failure. */
    if (!report_saved(dsr, L"DSR factors and smoothness (DsrSettings.json)"))
        log_write(LG_WARN, L"No DSR data saved. Set DSR once in the Control "
                           L"Panel, click Apply, then fetch again.");

    log_write(LG_OK, L"Settings saved. A clean install can now restore them.");
    return RUN_CAPTURED;
}

/* ====================================================================
 *  Probe - dump the control tree so the UI can be re-mapped after an
 *  NVCleanstall update without guessing.
 * ==================================================================== */

static BOOL CALLBACK enum_by_title_cb(HWND h, LPARAM lp)
{
    HWND *out = (HWND *)lp;
    wchar_t title[256] = L"";

    if (!IsWindowVisible(h) || GetWindow(h, GW_OWNER) != NULL)
        return TRUE;
    GetWindowTextW(h, title, 256);
    if (wcsncmp(title, L"NVCleanstall", 12) == 0) {
        *out = h;
        return FALSE;
    }
    return TRUE;
}

BOOL wizard_probe_attach(void)
{
    HWND hwnd = NULL;
    UiaCtx *ctx = NULL;
    UiaEl *win = NULL;
    wchar_t title[256] = L"";
    int n;

    log_write(LG_STEP, L"Probe (attach) - dumping an already-open NVCleanstall");

    EnumWindows(enum_by_title_cb, (LPARAM)&hwnd);
    if (!hwnd) {
        log_write(LG_FAIL, L"No visible NVCleanstall window found. Open it first.");
        return FALSE;
    }
    GetWindowTextW(hwnd, title, 256);
    log_write(LG_INFO, L"Attached to \"%s\"", title);

    if (!uia_init(&ctx)) return FALSE;
    win = uia_from_hwnd(ctx, hwnd);
    if (!win) {
        log_write(LG_FAIL, L"Could not attach UI Automation to that window");
        uia_shutdown(ctx);
        return FALSE;
    }
    n = uia_dump_tree(ctx, win, 12);
    log_write(LG_OK, L"%d elements dumped", n);
    uia_release(win);
    uia_shutdown(ctx);
    return TRUE;
}

/* Walk backwards from whatever page is open, dumping each one. Back is pure
 * navigation in NVCleanstall - nothing is downloaded, built or installed - so
 * this maps the middle pages without a 1 GB round trip. */
BOOL wizard_probe_back(int steps)
{
    HWND hwnd = NULL;
    UiaCtx *ctx = NULL;
    UiaEl *win = NULL;
    int i;

    log_write(LG_STEP, L"Probe (walk back %d page(s))", steps);

    EnumWindows(enum_by_title_cb, (LPARAM)&hwnd);
    if (!hwnd) {
        log_write(LG_FAIL, L"No visible NVCleanstall window found.");
        return FALSE;
    }
    if (!uia_init(&ctx)) return FALSE;
    win = uia_from_hwnd(ctx, hwnd);
    if (!win) {
        uia_shutdown(ctx);
        return FALSE;
    }

    for (i = 0; i <= steps; i++) {
        UiaEl *back;

        log_write(LG_STEP, L"---- dump %d ----", i);
        uia_dump_tree(ctx, win, 12);

        if (i == steps) break;

        back = uia_find_by_name(ctx, win, L"Back", CT_BUTTON);
        if (!back) {
            log_write(LG_WARN, L"No Back button on this page; stopping.");
            break;
        }
        {
            BOOL on = FALSE;
            if (uia_is_enabled(back, &on) && !on) {
                log_write(LG_WARN, L"Back is disabled on this page; stopping.");
                uia_release(back);
                break;
            }
        }
        if (!uia_invoke(back)) {
            log_write(LG_WARN, L"Could not click Back; stopping.");
            uia_release(back);
            break;
        }
        uia_release(back);
        Sleep(1500);
    }

    uia_release(win);
    uia_shutdown(ctx);
    log_write(LG_OK, L"Walk-back probe complete");
    return TRUE;
}

BOOL wizard_probe(const RunConfig *cfg)
{
    HANDLE hproc = NULL;
    DWORD pid, start;
    HWND hwnd = NULL;
    UiaCtx *ctx = NULL;
    UiaEl *win = NULL;
    int n;

    log_write(LG_STEP, L"Probe mode - dumping the NVCleanstall control tree");
    if (!proc_run(cfg->nvcleanstall, NULL, FALSE, 0, NULL, &hproc))
        return FALSE;
    job_adopt(hproc);
    pid = GetProcessId(hproc);

    start = GetTickCount();
    while (!proc_main_window(pid, &hwnd)) {
        if (GetTickCount() - start > T_WINDOW_MS) {
            CloseHandle(hproc);
            return FALSE;
        }
        Sleep(300);
    }
    Sleep(1500);

    if (!uia_init(&ctx)) { CloseHandle(hproc); return FALSE; }
    win = uia_from_hwnd(ctx, hwnd);
    if (win) {
        n = uia_dump_tree(ctx, win, 12);
        log_write(LG_OK, L"%d elements dumped to the log", n);
        uia_release(win);
    }
    uia_shutdown(ctx);
    log_write(LG_INFO, L"NVCleanstall left open so you can step pages and probe again.");
    CloseHandle(hproc);
    return TRUE;
}
