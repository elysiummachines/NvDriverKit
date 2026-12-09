/* Installed driver version, and the NVCleanstall tweak manifest. */
#include "common.h"
#include <stdio.h>

/* ====================================================================
 *  Installed driver version
 * ==================================================================== */

/* NVIDIA's marketing version is the last five digits of the Windows driver
 * version with a dot before the final two: 32.0.16.2101 -> 621.01 */
BOOL nv_raw_to_nv_version(const wchar_t *raw, wchar_t *out, size_t cch)
{
    wchar_t digits[64];
    size_t  n = 0, i;

    if (cch < 8) return FALSE;

    for (i = 0; raw[i] && n < 63; i++)
        if (raw[i] >= L'0' && raw[i] <= L'9')
            digits[n++] = raw[i];
    digits[n] = L'\0';

    if (n < 5) return FALSE;

    _snwprintf(out, cch, L"%.3s.%.2s", digits + n - 5, digits + n - 2);
    out[cch - 1] = L'\0';
    return TRUE;
}

/* "621.01-desktop-win10-win11-64bit-international-dch-whql" -> "621.01" */
BOOL nv_version_from_package_name(const wchar_t *pkg, wchar_t *out, size_t cch)
{
    size_t i = 0;

    if (!pkg || cch < 8) return FALSE;

    while (pkg[i] && ((pkg[i] >= L'0' && pkg[i] <= L'9') || pkg[i] == L'.')) {
        if (i >= cch - 1) return FALSE;
        out[i] = pkg[i];
        i++;
    }
    out[i] = L'\0';

    /* Must look like NNN.NN */
    return i >= 5 && wcschr(out, L'.') != NULL;
}

int nv_compare_versions(const wchar_t *a, const wchar_t *b)
{
    double da = _wtof(a);
    double db = _wtof(b);
    if (da < db) return -1;
    if (da > db) return 1;
    return 0;
}

BOOL nv_get_installed(NvDriverInfo *out)
{
    HKEY  cls = NULL;
    DWORD idx = 0;
    BOOL  found = FALSE;

    ZeroMemory(out, sizeof(*out));

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, DISPLAY_CLASS_KEY, 0,
                      KEY_READ | KEY_WOW64_64KEY, &cls) != ERROR_SUCCESS)
        return FALSE;

    for (;; idx++) {
        wchar_t sub[64];
        DWORD   sub_cch = 64;
        HKEY    dev = NULL;
        wchar_t provider[80] = L"";
        DWORD   cb, type;

        if (RegEnumKeyExW(cls, idx, sub, &sub_cch, NULL, NULL, NULL, NULL)
                != ERROR_SUCCESS)
            break;

        if (RegOpenKeyExW(cls, sub, 0, KEY_READ | KEY_WOW64_64KEY, &dev)
                != ERROR_SUCCESS)
            continue;

        cb = sizeof(provider);
        if (RegQueryValueExW(dev, L"ProviderName", NULL, &type,
                             (BYTE *)provider, &cb) == ERROR_SUCCESS &&
            type == REG_SZ && wcsstr(provider, L"NVIDIA")) {

            wcsncpy(out->provider, provider, 79);

            cb = sizeof(out->raw_version);
            RegQueryValueExW(dev, L"DriverVersion", NULL, &type,
                             (BYTE *)out->raw_version, &cb);
            cb = sizeof(out->desc);
            RegQueryValueExW(dev, L"DriverDesc", NULL, &type,
                             (BYTE *)out->desc, &cb);

            if (nv_raw_to_nv_version(out->raw_version, out->nv_version, 16))
                found = TRUE;
        }
        RegCloseKey(dev);
        if (found) break;
    }

    RegCloseKey(cls);
    return found;
}

/* Is an NVIDIA display adapter present on the PCI bus?
 *
 * Present means Windows can see the card, whether or not anything is driving
 * it. The Enum key is the only place that tells "no card" apart from "card
 * with no driver"; the Display class key that nv_get_installed reads shows
 * both of them as nothing at all. */
/* The display adapter class. Windows writes this on every display device
 * key, while the readable "Class" name beside it is frequently absent. */
#define DISPLAY_CLASS_GUID L"{4d36e968-e325-11ce-bfc1-08002be10318}"

static BOOL nv_adapter_on_bus(wchar_t *desc, size_t cch)
{
    HKEY  pci = NULL;
    DWORD i = 0;
    BOOL  found = FALSE;

    if (desc && cch) desc[0] = L'\0';

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Enum\\PCI", 0,
                      KEY_READ | KEY_WOW64_64KEY, &pci) != ERROR_SUCCESS)
        return FALSE;

    for (; !found; i++) {
        wchar_t id[256];
        DWORD   id_cch = 256;
        HKEY    dev = NULL;
        DWORD   j = 0;

        if (RegEnumKeyExW(pci, i, id, &id_cch, NULL, NULL, NULL, NULL)
                != ERROR_SUCCESS)
            break;
        if (_wcsnicmp(id, L"VEN_10DE", 8) != 0) continue;
        if (RegOpenKeyExW(pci, id, 0, KEY_READ | KEY_WOW64_64KEY, &dev)
                != ERROR_SUCCESS)
            continue;

        for (;; j++) {
            wchar_t inst[256];
            DWORD   inst_cch = 256;
            HKEY    k = NULL;
            wchar_t cls[64] = L"";
            DWORD   cb, type;
            BOOL    is_display;

            if (RegEnumKeyExW(dev, j, inst, &inst_cch, NULL, NULL, NULL, NULL)
                    != ERROR_SUCCESS)
                break;
            if (RegOpenKeyExW(dev, inst, 0, KEY_READ | KEY_WOW64_64KEY, &k)
                    != ERROR_SUCCESS)
                continue;

            /* Class is the readable name, ClassGUID the identifier, and
             * modern Windows often writes only the second. On this machine
             * the RTX 3080 key has Class empty and ClassGUID set, so a test
             * on Class alone reported no NVIDIA card on the bus while Device
             * Manager was showing the card sitting at code 28. Take either. */
            cb = sizeof(cls);
            is_display =
                RegQueryValueExW(k, L"Class", NULL, &type, (BYTE *)cls, &cb)
                    == ERROR_SUCCESS && type == REG_SZ &&
                _wcsicmp(cls, L"Display") == 0;

            if (!is_display) {
                cb = sizeof(cls);
                is_display =
                    RegQueryValueExW(k, L"ClassGUID", NULL, &type,
                                     (BYTE *)cls, &cb) == ERROR_SUCCESS &&
                    type == REG_SZ && _wcsicmp(cls, DISPLAY_CLASS_GUID) == 0;
            }

            if (is_display) {

                if (desc && cch) {
                    cb = (DWORD)(cch * sizeof(wchar_t));
                    if (RegQueryValueExW(k, L"DeviceDesc", NULL, &type,
                                         (BYTE *)desc, &cb) != ERROR_SUCCESS)
                        desc[0] = L'\0';
                    desc[cch - 1] = L'\0';
                }
                found = TRUE;
            }
            RegCloseKey(k);
            if (found) break;
        }
        RegCloseKey(dev);
    }

    RegCloseKey(pci);
    return found;
}

/* Why there is no driver version to read.
 *
 * nv_get_installed returning FALSE after an install has just run can mean two
 * very different things, and the difference is the whole story: either the
 * card is gone, or the installer took the driver off and left nothing in its
 * place. On 8 Dec 2026 it was the second. All that was said about it was that
 * a version could not be read, which is true and useless, and the machine sat
 * with no display driver at all until it was worked out by hand.
 *
 * Everything below comes out of the registry, so it needs no library this
 * program does not already link. */
void nv_report_missing_driver(void)
{
    wchar_t        desc[256] = L"";
    const wchar_t *name, *semi;
    HKEY           svc = NULL;

    if (!nv_adapter_on_bus(desc, 256)) {
        log_write(LG_FAIL, L"No NVIDIA display adapter is on the PCI bus either, "
                           L"so this is not a driver problem.");
        return;
    }

    /* DeviceDesc reads "@oem12.inf,%nv_dev.2216%;NVIDIA GeForce RTX 3080".
     * The half after the semicolon is the part meant for people. */
    semi = wcschr(desc, L';');
    name = semi ? semi + 1 : desc;
    if (!name[0]) name = L"NVIDIA display adapter";

    log_write(LG_INFO, L"The card is still on the bus (%s), so it is the driver "
                       L"that is gone and not the hardware.", name);

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Services\\nvlddmkm", 0,
                      KEY_READ | KEY_WOW64_64KEY, &svc) != ERROR_SUCCESS) {
        log_write(LG_INFO, L"The nvlddmkm service is not registered at all.");
    } else {
        DWORD start = 0, cb = sizeof(start), type = 0;

        if (RegQueryValueExW(svc, L"Start", NULL, &type, (BYTE *)&start, &cb)
                == ERROR_SUCCESS && type == REG_DWORD)
            log_write(LG_INFO, L"The nvlddmkm service start type is %lu%s.", start,
                      start == SERVICE_DISABLED
                          ? L" (disabled, which is what an uninstall leaves behind)"
                          : L"");
        RegCloseKey(svc);
    }

    log_write(LG_FAIL, L"The installer removed the driver and did not leave a "
                       L"working one behind. Windows is on its basic display "
                       L"adapter until a driver is installed.");
}

/* ====================================================================
 *  Tweak manifest
 *
 *  This is the single source of truth for the Installation Tweaks page.
 *  It mirrors the configuration captured from the working setup, with one
 *  deliberate change: UnattendedReboot is forced off so the NVIDIA installer
 *  cannot reboot the machine before NvPostInstall.ps1 has run. This program
 *  owns the reboot decision.
 * ==================================================================== */

static const Tweak g_manifest[] = {
    /* key                        type      num  str   UI checkbox name */
    { L"DisableInstallerTelemetry", TW_BOOL, 1, NULL, L"Disable Installer Telemetry & Advertising" },
    { L"Unattended",                TW_BOOL, 1, NULL, L"Unattended Express Installation" },
    { L"UnattendedReboot",          TW_BOOL, 0, NULL, L"Allow automatic reboot, if needed" },
    { L"CleanInstall",              TW_BOOL, 1, NULL, L"Perform a Clean Installation" },
    { L"InstallDCHControlPanel",    TW_BOOL, 0, NULL, NULL },
    { L"AddHardwareId",             TW_BOOL, 0, NULL, L"Add Hardware Support" },
    { L"ShowDlssIndicator",         TW_BOOL, 0, NULL, L"Enable DLSS Indicator" },
    { L"DisableMPO",                TW_BOOL, 1, NULL, L"Disable Multiplane Overlay (MPO)" },
    { L"DisableNvCamera",           TW_BOOL, 0, NULL, L"Disable Ansel" },
    { L"ShowExpertOptions",         TW_BOOL, 1, NULL, L"Show Expert Tweaks" },
    { L"DisableDriverTelemetry",    TW_BOOL, 1, NULL, L"Disable Driver Telemetry" },
    /* Must stay off: NvPostInstall.ps1 requires NVDisplay.ContainerLocalSystem
     * and the NVIDIA Control Panel will not open without it. */
    { L"DisableNvContainer",        TW_BOOL, 0, NULL, L"Disable NVIDIA Container" },
    { L"DisableHDAudioSleepTimer",  TW_BOOL, 0, NULL, L"Disable NVIDIA HD Audio device sleep timer" },
    { L"EnableMSI",                 TW_BOOL, 1, NULL, L"Enable Message Signaled Interrupts" },
    { L"DisableHDCP",               TW_BOOL, 1, NULL, L"Disable HDCP" },
    { L"NvEncPatch",                TW_BOOL, 1, NULL, L"Apply NVENC Video Encoding Session Limit Patch" },
    { L"RunProgram",                TW_BOOL, 0, NULL, L"Start external application" },
    { L"RebuildSignatureEAC",       TW_BOOL, 1, NULL, L"Use method compatible with Easy-Anti-Cheat" },
    { L"SkipUnsignedDriverWarning", TW_BOOL, 1, NULL, L"Automatically accept the \"driver unsigned\" warning" },
    { L"AddIdId",                   TW_STR,  0, L"",  NULL },
    { L"AddIdName",                 TW_STR,  0, L"NVIDIA Graphics Device", NULL },
    { L"RunBefore",                 TW_STR,  0, L"",  NULL },
    { L"RunAfter",                  TW_STR,  0, L"",  NULL },
    { L"AddIdTemplate",             TW_STR,  0, L"",  NULL },
    { L"MSIPolicy",                 TW_INT,  0, NULL, NULL },   /* Default */
    { L"MSIPriority",               TW_INT,  3, NULL, NULL },   /* High    */
    { L"NvEncPatchVersions",        TW_INT,  0, NULL, NULL },
};

const Tweak *tw_manifest(size_t *count)
{
    *count = sizeof(g_manifest) / sizeof(g_manifest[0]);
    return g_manifest;
}

int tw_int(const wchar_t *key, int fallback)
{
    size_t n, i;
    const Tweak *m = tw_manifest(&n);
    for (i = 0; i < n; i++)
        if (wcscmp(m[i].key, key) == 0)
            return m[i].num;
    return fallback;
}

/* ====================================================================
 *  Interrupt priority, written directly to the device key
 * ==================================================================== */

BOOL nv_set_interrupt_priority(int priority, wchar_t *device_out, size_t cch)
{
    HKEY  pci = NULL, ven = NULL, inst = NULL, ap = NULL;
    DWORD i;
    BOOL  done = FALSE;

    if (device_out && cch) device_out[0] = L'\0';

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Enum\\PCI", 0,
                      KEY_READ | KEY_WOW64_64KEY, &pci) != ERROR_SUCCESS)
        return FALSE;

    for (i = 0; !done; i++) {
        wchar_t vname[256];
        DWORD   vcch = 256, j;

        if (RegEnumKeyExW(pci, i, vname, &vcch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (_wcsnicmp(vname, L"VEN_10DE", 8) != 0)      /* NVIDIA */
            continue;
        if (RegOpenKeyExW(pci, vname, 0, KEY_READ | KEY_WOW64_64KEY, &ven) != ERROR_SUCCESS)
            continue;

        for (j = 0; !done; j++) {
            wchar_t iname[256], svc[64] = L"";
            DWORD   icch = 256, cb = sizeof(svc), type = 0;

            if (RegEnumKeyExW(ven, j, iname, &icch, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
                break;
            if (RegOpenKeyExW(ven, iname, 0, KEY_READ | KEY_WOW64_64KEY, &inst)
                    != ERROR_SUCCESS)
                continue;

            /* The display adapter is the one bound to the nvlddmkm driver. */
            if (RegQueryValueExW(inst, L"Service", NULL, &type, (BYTE *)svc, &cb)
                    == ERROR_SUCCESS && _wcsicmp(svc, L"nvlddmkm") == 0) {
                wchar_t sub[640];
                _snwprintf(sub, 640,
                           L"%s\\%s\\Device Parameters\\Interrupt Management\\Affinity Policy",
                           vname, iname);
                sub[639] = L'\0';

                if (RegCreateKeyExW(pci, sub, 0, NULL, REG_OPTION_NON_VOLATILE,
                                    KEY_SET_VALUE | KEY_QUERY_VALUE | KEY_WOW64_64KEY,
                                    NULL, &ap, NULL) == ERROR_SUCCESS) {
                    DWORD want = (DWORD)priority, got = 0, gcb = sizeof(got);

                    if (RegSetValueExW(ap, L"DevicePriority", 0, REG_DWORD,
                                       (const BYTE *)&want, sizeof(want)) == ERROR_SUCCESS &&
                        RegQueryValueExW(ap, L"DevicePriority", NULL, &type,
                                         (BYTE *)&got, &gcb) == ERROR_SUCCESS &&
                        got == want)
                        done = TRUE;

                    RegCloseKey(ap);
                    ap = NULL;
                }
                if (device_out && cch)
                    _snwprintf(device_out, cch, L"%s\\%s", vname, iname);
            }
            RegCloseKey(inst);
            inst = NULL;
        }
        RegCloseKey(ven);
        ven = NULL;
    }

    RegCloseKey(pci);
    return done;
}

BOOL tw_write_manifest(void)
{
    wchar_t json[8192];
    size_t  n, i, used = 0;
    const Tweak *m = tw_manifest(&n);
    HKEY    key = NULL;
    LONG    rc;
    int     w;

    w = _snwprintf(json, 8192, L"{\r\n");
    if (w < 0) return FALSE;
    used = (size_t)w;

    for (i = 0; i < n; i++) {
        const wchar_t *comma = (i + 1 < n) ? L"," : L"";
        switch (m[i].type) {
        case TW_BOOL:
            w = _snwprintf(json + used, 8192 - used, L"  \"%s\": %s%s\r\n",
                           m[i].key, m[i].num ? L"true" : L"false", comma);
            break;
        case TW_INT:
            w = _snwprintf(json + used, 8192 - used, L"  \"%s\": %d%s\r\n",
                           m[i].key, m[i].num, comma);
            break;
        default:
            w = _snwprintf(json + used, 8192 - used, L"  \"%s\": \"%s\"%s\r\n",
                           m[i].key, m[i].str ? m[i].str : L"", comma);
            break;
        }
        if (w < 0) return FALSE;
        used += (size_t)w;
        if (used >= 8000) return FALSE;
    }
    _snwprintf(json + used, 8192 - used, L"}");
    json[8191] = L'\0';

    rc = RegCreateKeyExW(HKEY_CURRENT_USER, NVCS_REG_KEY, 0, NULL,
                         REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, NULL, &key, NULL);
    if (rc != ERROR_SUCCESS) {
        log_write(LG_FAIL, L"Cannot open %s (error %ld)", NVCS_REG_KEY, rc);
        return FALSE;
    }
    rc = RegSetValueExW(key, NVCS_REG_VALUE, 0, REG_SZ, (const BYTE *)json,
                        (DWORD)((wcslen(json) + 1) * sizeof(wchar_t)));
    RegCloseKey(key);

    if (rc != ERROR_SUCCESS) {
        log_write(LG_FAIL, L"Cannot write %s (error %ld)", NVCS_REG_VALUE, rc);
        return FALSE;
    }
    log_write(LG_OK, L"Wrote tweak manifest (%u settings) to HKCU\\%s",
              (unsigned)n, NVCS_REG_KEY);
    return TRUE;
}

/* Minimal reader for the flat JSON object NVCleanstall stores. Looks up one
 * key and returns the raw token after the colon. Not a general parser; the
 * value shapes are bool, int and quoted string only. */
static BOOL json_lookup(const wchar_t *json, const wchar_t *key,
                        wchar_t *out, size_t cch)
{
    wchar_t pat[128];
    const wchar_t *p, *q;
    size_t i = 0;

    _snwprintf(pat, 128, L"\"%s\"", key);
    pat[127] = L'\0';

    p = wcsstr(json, pat);
    if (!p) return FALSE;
    p += wcslen(pat);

    while (*p == L' ' || *p == L'\t') p++;
    if (*p != L':') return FALSE;
    p++;
    while (*p == L' ' || *p == L'\t') p++;

    if (*p == L'"') {                      /* quoted string */
        p++;
        q = p;
        while (*q && *q != L'"') {
            if (i >= cch - 1) return FALSE;
            out[i++] = *q++;
        }
    } else {                               /* bool or number */
        q = p;
        while (*q && *q != L',' && *q != L'\r' && *q != L'\n' && *q != L'}') {
            if (i >= cch - 1) return FALSE;
            out[i++] = *q++;
        }
        while (i > 0 && (out[i - 1] == L' ' || out[i - 1] == L'\t')) i--;
    }
    out[i] = L'\0';
    return TRUE;
}

/* The PreviousTweaks blob as it stands right now, or NULL. Caller frees.
 *
 * NVCleanstall rewrites this value from its own UI, so reading it after the
 * wizard has been driven reports what the wizard actually had set rather than
 * what was written into it beforehand. */
static wchar_t *tw_read_json(void)
{
    wchar_t *json = NULL;
    HKEY     key = NULL;
    DWORD    cb = 0, type = 0;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, NVCS_REG_KEY, 0, KEY_QUERY_VALUE, &key)
            != ERROR_SUCCESS)
        return NULL;

    if (RegQueryValueExW(key, NVCS_REG_VALUE, NULL, &type, NULL, &cb)
            != ERROR_SUCCESS || type != REG_SZ) {
        RegCloseKey(key);
        return NULL;
    }
    json = (wchar_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cb + sizeof(wchar_t));
    if (!json) { RegCloseKey(key); return NULL; }

    if (RegQueryValueExW(key, NVCS_REG_VALUE, NULL, &type, (BYTE *)json, &cb)
            != ERROR_SUCCESS) {
        HeapFree(GetProcessHeap(), 0, json);
        RegCloseKey(key);
        return NULL;
    }
    RegCloseKey(key);
    return json;
}

/* One integer out of that blob.
 *
 * Read after the wizard has run, this is the only read-back the combo boxes
 * have, since they expose nothing to UI Automation. It is not symmetric: a
 * value that does not match proves the selection did not take, while a value
 * that matches is only consistent with it, because the same number was
 * written into the blob before NVCleanstall ever started. */
BOOL tw_read_int(const wchar_t *key, int *out)
{
    wchar_t *json = tw_read_json();
    wchar_t  got[64];
    BOOL     ok = FALSE;

    if (!json) return FALSE;
    if (json_lookup(json, key, got, 64)) {
        *out = _wtoi(got);
        ok = TRUE;
    }
    HeapFree(GetProcessHeap(), 0, json);
    return ok;
}

BOOL tw_verify_registry(wchar_t *problems, size_t cch)
{
    wchar_t *json;
    size_t   n, i;
    const Tweak *m = tw_manifest(&n);
    BOOL     ok = TRUE;

    if (problems && cch) problems[0] = L'\0';

    json = tw_read_json();
    if (!json) return FALSE;

    for (i = 0; i < n; i++) {
        wchar_t got[256], want[256];

        if (!json_lookup(json, m[i].key, got, 256)) {
            ok = FALSE;
            log_write(LG_FAIL, L"Tweak %s missing from registry", m[i].key);
            continue;
        }
        switch (m[i].type) {
        case TW_BOOL: wcscpy(want, m[i].num ? L"true" : L"false"); break;
        case TW_INT:  _snwprintf(want, 256, L"%d", m[i].num); break;
        default:      wcsncpy(want, m[i].str ? m[i].str : L"", 255); want[255] = L'\0'; break;
        }
        if (wcscmp(got, want) != 0) {
            ok = FALSE;
            log_write(LG_FAIL, L"Tweak %s is \"%s\", expected \"%s\"",
                      m[i].key, got, want);
            if (problems && cch) {
                size_t len = wcslen(problems);
                _snwprintf(problems + len, cch - len, L"%s%s", len ? L", " : L"", m[i].key);
            }
        }
    }

    HeapFree(GetProcessHeap(), 0, json);
    return ok;
}
