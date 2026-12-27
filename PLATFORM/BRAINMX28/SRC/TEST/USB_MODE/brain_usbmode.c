/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room PW-SH1 USB0 Mode Switcher & USB Audio (UAC1) Test Utility.
 *
 * Features:
 *   - Displays configured USB0 mode and active drivers (UFN1: / HCD1: / WAV1:).
 *   - Switches USB0 role in Hive-Based Registry between:
 *       1) USB Function: RNDIS Ethernet (PC network over micro-USB)
 *       2) USB Function: USB Serial     (PC virtual COM port over micro-USB)
 *       3) USB Host (HID / Storage / USB Audio via externally powered OTG hub)
 *   - Flushes HKLM to Hive (\Storage Card\System\system.hv) and optionally reboots.
 *   - Plays a clean 440 Hz 1-second test tone via waveOutOpen/waveOutWrite
 *     (dynamically resolved from coredll.dll so the app still runs without waveapi).
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <winioctl.h>
#include <storemgr.h>
#include <mmsystem.h>
#include <pm.h>
#pragma warning(pop)

#ifndef FILE_DEVICE_HAL
#define FILE_DEVICE_HAL     0x00000101UL
#endif
#define IOCTL_BRAIN_READ_RINGLOG \
    CTL_CODE(FILE_DEVICE_HAL, 3102, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BRAIN_KBD_GET_HINGE_STATE \
    CTL_CODE(FILE_DEVICE_KEYBOARD, 3201, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _BRAIN_HINGE_STATE {
    DWORD lidClosed;
    DWORD tabletMode;
    DWORD usbVbusOn;
    DWORD hingeControlEnable;
    DWORD switchEvents;
    DWORD blockedEvents;
    BYTE  lastSwitchRaw;
    BYTE  closingDir;
    BYTE  reserved[2];
} BRAIN_HINGE_STATE;

extern BOOL KernelIoControl(DWORD dwIoControlCode, LPVOID lpInBuf, DWORD nInBufSize,
                            LPVOID lpOutBuf, DWORD nOutBufSize, LPDWORD lpBytesReturned);

#define IDC_STATUS_TEXT     101
#define IDC_BTN_RNDIS       102
#define IDC_BTN_MSC         103
#define IDC_BTN_SERIAL      104
#define IDC_BTN_HOST        105
#define IDC_BTN_ACTIVESYNC  106
#define IDC_BTN_TONE        107
#define IDC_BTN_REBOOT      108
#define IDC_BTN_STORINFO    109
#define IDC_BTN_CLOSE       110

#define USB_MODE_RNDIS      0
#define USB_MODE_MSC        1
#define USB_MODE_SERIAL     2
#define USB_MODE_HOST       3

/* 16-entry quarter-wave sine lookup table (0..pi/2, scaled to 0..16000) */
static const INT16 s_qSin[17] = {
    0, 1568, 3121, 4644, 6123, 7543, 8889, 10150,
    11314, 12369, 13304, 14111, 14782, 15311, 15693, 15923, 16000
};

typedef UINT (WINAPI *PFN_WAVEOUT_GETNUMDEVS)(void);
typedef MMRESULT (WINAPI *PFN_WAVEOUT_OPEN)(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD, DWORD, DWORD);
typedef MMRESULT (WINAPI *PFN_WAVEOUT_PREP)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (WINAPI *PFN_WAVEOUT_WRITE)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (WINAPI *PFN_WAVEOUT_RESET)(HWAVEOUT);
typedef MMRESULT (WINAPI *PFN_WAVEOUT_UNPREP)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (WINAPI *PFN_WAVEOUT_CLOSE)(HWAVEOUT);

static HWND g_hStatus = NULL;

static UINT SafeWaveOutGetNumDevs(void)
{
    HMODULE hCore = GetModuleHandleW(L"coredll.dll");
    PFN_WAVEOUT_GETNUMDEVS pfn = (hCore != NULL)
        ? (PFN_WAVEOUT_GETNUMDEVS)GetProcAddressW(hCore, L"waveOutGetNumDevs") : NULL;
    return (pfn != NULL) ? pfn() : 0U;
}

static INT16 EvalSine64(UINT32 phase64)
{
    UINT32 p = phase64 & 63U;
    if (p <= 16U) return s_qSin[p];
    if (p <= 32U) return s_qSin[32U - p];
    if (p <= 48U) return (INT16)(-s_qSin[p - 32U]);
    return (INT16)(-s_qSin[64U - p]);
}

static BOOL QueryRegDword(HKEY hRoot, LPCWSTR subKey, LPCWSTR valName, DWORD *outVal)
{
    HKEY hKey = NULL;
    DWORD type = 0, cb = sizeof(DWORD);
    if (RegOpenKeyExW(hRoot, subKey, 0, 0, &hKey) != ERROR_SUCCESS)
    {
        return FALSE;
    }
    if (RegQueryValueExW(hKey, valName, NULL, &type, (LPBYTE)outVal, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD)
    {
        RegCloseKey(hKey);
        return TRUE;
    }
    RegCloseKey(hKey);
    return FALSE;
}

static BOOL QueryRegString(HKEY hRoot, LPCWSTR subKey, LPCWSTR valName, WCHAR *buf, DWORD cchBuf)
{
    HKEY hKey = NULL;
    DWORD type = 0, cb = cchBuf * sizeof(WCHAR);
    if (RegOpenKeyExW(hRoot, subKey, 0, 0, &hKey) != ERROR_SUCCESS)
    {
        return FALSE;
    }
    if (RegQueryValueExW(hKey, valName, NULL, &type, (LPBYTE)buf, &cb) == ERROR_SUCCESS &&
        type == REG_SZ)
    {
        buf[cchBuf - 1] = L'\0';
        RegCloseKey(hKey);
        return TRUE;
    }
    RegCloseKey(hKey);
    return FALSE;
}

static BOOL SetExistingRegDword(HKEY hRoot, LPCWSTR subKey, LPCWSTR valName, DWORD val)
{
    HKEY hKey = NULL;
    LONG r = RegOpenKeyExW(hRoot, subKey, 0, 0, &hKey);
    if (r != ERROR_SUCCESS)
    {
        return FALSE;
    }
    r = RegSetValueExW(hKey, valName, 0, REG_DWORD, (const BYTE *)&val, sizeof(DWORD));
    RegCloseKey(hKey);
    return (r == ERROR_SUCCESS) ? TRUE : FALSE;
}

static BOOL SetExistingRegString(HKEY hRoot, LPCWSTR subKey, LPCWSTR valName, LPCWSTR val)
{
    HKEY hKey = NULL;
    LONG r = RegOpenKeyExW(hRoot, subKey, 0, 0, &hKey);
    if (r != ERROR_SUCCESS)
    {
        return FALSE;
    }
    r = RegSetValueExW(hKey, valName, 0, REG_SZ,
                       (const BYTE *)val, (DWORD)((wcslen(val) + 1U) * sizeof(WCHAR)));
    RegCloseKey(hKey);
    return (r == ERROR_SUCCESS) ? TRUE : FALSE;
}

static BOOL IsActiveDriverPresent(LPCWSTR prefix)
{
    HKEY hActive = NULL;
    DWORD idx = 0;
    WCHAR sub[32];
    DWORD subLen;
    BOOL found = FALSE;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Drivers\\Active", 0, 0, &hActive) != ERROR_SUCCESS)
    {
        return FALSE;
    }
    for (;;)
    {
        HKEY hSub = NULL;
        WCHAR name[32];
        DWORD cb = sizeof(name), type = 0;
        subLen = 32;
        if (RegEnumKeyExW(hActive, idx++, sub, &subLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
        {
            break;
        }
        if (RegOpenKeyExW(hActive, sub, 0, 0, &hSub) == ERROR_SUCCESS)
        {
            if (RegQueryValueExW(hSub, L"Name", NULL, &type, (LPBYTE)name, &cb) == ERROR_SUCCESS &&
                type == REG_SZ)
            {
                name[31] = L'\0';
                if (wcsncmp(name, prefix, wcslen(prefix)) == 0)
                {
                    found = TRUE;
                }
            }
            RegCloseKey(hSub);
        }
        if (found) break;
    }
    RegCloseKey(hActive);
    return found;
}

static BOOL SetOrCreateRegDword(HKEY hRoot, LPCWSTR subKey, LPCWSTR valName, DWORD val)
{
    HKEY hKey = NULL;
    DWORD disp = 0;
    LONG r = RegCreateKeyExW(hRoot, subKey, 0, NULL, 0, 0, NULL, &hKey, &disp);
    if (r != ERROR_SUCCESS)
    {
        return FALSE;
    }
    r = RegSetValueExW(hKey, valName, 0, REG_DWORD, (const BYTE *)&val, sizeof(DWORD));
    RegCloseKey(hKey);
    return (r == ERROR_SUCCESS) ? TRUE : FALSE;
}

static BOOL RegKeyExists(HKEY hRoot, LPCWSTR subKey)
{
    HKEY hKey = NULL;
    if (RegOpenKeyExW(hRoot, subKey, 0, 0, &hKey) != ERROR_SUCCESS)
    {
        return FALSE;
    }
    RegCloseKey(hKey);
    return TRUE;
}

static void RefreshStatus(LPCWSTR extraMsg)
{
    DWORD ufnFlags = 0, hcdFlags = 4;
    WCHAR client[64];
    LPCWSTR cfgMode;
    BOOL hasUfnKey, hasHcdKey;
    BOOL hasUfn, hasHcd, hasWam, hasWav;
    UINT numWaveOut = 0;
    WCHAR text[1024];

    hasUfnKey = QueryRegDword(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn\\UFN", L"Flags", &ufnFlags);
    hasHcdKey = QueryRegDword(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn\\HCD_HSOTG", L"Flags", &hcdFlags);
    client[0] = L'\0';
    (void)QueryRegString(HKEY_LOCAL_MACHINE, L"Drivers\\USB\\FunctionDrivers",
                         L"DefaultClientDriver", client, 64);

    if (!hasUfnKey || !hasHcdKey)
    {
        cfgMode = L"MISSING REGISTRY KEYS (stale system.hv)";
    }
    else if ((hcdFlags & 4U) == 0U && (ufnFlags & 4U) != 0U)
    {
        cfgMode = L"USB Host (HID / Storage / USB Audio)";
    }
    else if (wcscmp(client, L"Mass_Storage_Class") == 0)
    {
        WCHAR devName[32];
        devName[0] = L'\0';
        if (QueryRegString(HKEY_LOCAL_MACHINE,
                           L"Drivers\\USB\\FunctionDrivers\\Mass_Storage_Class",
                           L"DeviceName", devName, 32) && devName[0] != L'\0')
        {
            cfgMode = L"USB Function: Mass Storage (disk bound)";
        }
        else
        {
            cfgMode = L"USB Function: Mass Storage (no disk bound)";
        }
    }
    else if (wcscmp(client, L"Serial_Class") == 0)
    {
        cfgMode = L"USB Function: Serial (ActiveSync / COM)";
    }
    else
    {
        cfgMode = L"USB Function: RNDIS (Win10 Auto / ActiveSync)";
    }

    hasUfn = IsActiveDriverPresent(L"UFN");
    hasHcd = IsActiveDriverPresent(L"HCD");
    hasWam = IsActiveDriverPresent(L"WAM");
    hasWav = IsActiveDriverPresent(L"WAV");
    numWaveOut = SafeWaveOutGetNumDevs();

    if (extraMsg == NULL && (!hasUfnKey || !hasHcdKey))
    {
        extraMsg = L"Delete \\Storage Card\\System\\system.hv and reboot to load v0.3 Hive.";
    }

    wsprintfW(text,
              L"Configured USB0 Mode (Hive):\r\n  %s\r\n\r\n"
              L"Active Drivers:\r\n  UFN (Device): %s   HCD (Host): %s\r\n"
              L"  WAM (WaveAPI): %s   WAV (USB Audio): %s   waveOut: %u\r\n\r\n"
              L"Note: Host needs powered OTG hub; MSC has no disk bound by default.\r\n"
              L"%s",
              cfgMode,
              hasUfn ? L"ACTIVE" : L"off",
              hasHcd ? L"ACTIVE" : L"off",
              hasWam ? L"ACTIVE" : L"off",
              hasWav ? L"ACTIVE" : L"off",
              numWaveOut,
              (extraMsg != NULL) ? extraMsg : L"");

    if (g_hStatus != NULL)
    {
        SetWindowTextW(g_hStatus, text);
    }
}

static void ApplyUsbMode(int mode)
{
    BOOL ok = FALSE;
    LPCWSTR doneMsg = L"Saved to Hive! Tap 'Reboot Now' to apply.";

    if (mode == USB_MODE_HOST)
    {
        if (SetExistingRegDword(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn\\UFN", L"Flags", 4U) &&
            SetExistingRegDword(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn\\HCD_HSOTG", L"Flags", 0U))
        {
            ok = TRUE;
        }
    }
    else if (mode == USB_MODE_MSC)
    {
        if (!RegKeyExists(HKEY_LOCAL_MACHINE, L"Drivers\\USB\\FunctionDrivers\\Mass_Storage_Class"))
        {
            RefreshStatus(L"ERROR: Mass_Storage_Class missing (delete old system.hv and reboot).");
            return;
        }
        if (SetExistingRegDword(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn\\UFN", L"Flags", 0U) &&
            SetExistingRegDword(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn\\HCD_HSOTG", L"Flags", 4U) &&
            SetExistingRegString(HKEY_LOCAL_MACHINE, L"Drivers\\USB\\FunctionDrivers",
                                 L"DefaultClientDriver", L"Mass_Storage_Class"))
        {
            ok = TRUE;
            doneMsg = L"Saved Mass Storage (no disk bound by default). Tap 'Reboot Now'.";
        }
    }
    else
    {
        LPCWSTR drv = (mode == USB_MODE_SERIAL) ? L"Serial_Class" : L"RNDIS";
        if (mode == USB_MODE_RNDIS)
        {
            (void)SetOrCreateRegDword(HKEY_LOCAL_MACHINE, L"Comm\\RndisFn\\InternetSharing",
                                      L"Enabled", 1U);
        }
        if (SetExistingRegDword(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn\\UFN", L"Flags", 0U) &&
            SetExistingRegDword(HKEY_LOCAL_MACHINE, L"Drivers\\BuiltIn\\HCD_HSOTG", L"Flags", 4U) &&
            SetExistingRegString(HKEY_LOCAL_MACHINE, L"Drivers\\USB\\FunctionDrivers",
                                 L"DefaultClientDriver", drv))
        {
            ok = TRUE;
        }
    }

    RegFlushKey(HKEY_LOCAL_MACHINE);
    RegFlushKey(HKEY_CURRENT_USER);
    RefreshStatus(ok ? doneMsg : L"ERROR: Failed to update USB registry keys.");
}

static void LaunchActiveSync(void)
{
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    if (CreateProcessW(L"\\Windows\\repllog.exe", NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        RefreshStatus(L"Started ActiveSync (repllog.exe).");
    }
    else
    {
        WCHAR msg[96];
        wsprintfW(msg, L"Failed to start repllog.exe (err=%lu).", GetLastError());
        RefreshStatus(msg);
    }
}

static void PlayTestTone(void)
{
    HMODULE hCore = GetModuleHandleW(L"coredll.dll");
    PFN_WAVEOUT_OPEN   pfnOpen   = (hCore != NULL) ? (PFN_WAVEOUT_OPEN)GetProcAddressW(hCore, L"waveOutOpen") : NULL;
    PFN_WAVEOUT_PREP   pfnPrep   = (hCore != NULL) ? (PFN_WAVEOUT_PREP)GetProcAddressW(hCore, L"waveOutPrepareHeader") : NULL;
    PFN_WAVEOUT_WRITE  pfnWrite  = (hCore != NULL) ? (PFN_WAVEOUT_WRITE)GetProcAddressW(hCore, L"waveOutWrite") : NULL;
    PFN_WAVEOUT_RESET  pfnReset  = (hCore != NULL) ? (PFN_WAVEOUT_RESET)GetProcAddressW(hCore, L"waveOutReset") : NULL;
    PFN_WAVEOUT_UNPREP pfnUnprep = (hCore != NULL) ? (PFN_WAVEOUT_UNPREP)GetProcAddressW(hCore, L"waveOutUnprepareHeader") : NULL;
    PFN_WAVEOUT_CLOSE  pfnClose  = (hCore != NULL) ? (PFN_WAVEOUT_CLOSE)GetProcAddressW(hCore, L"waveOutClose") : NULL;
    WAVEFORMATEX wfx;
    HWAVEOUT hwo = NULL;
    WAVEHDR wh;
    INT16 *pcm;
    DWORD sampleRate = 44100U;
    DWORD numSamples = 44100U; /* 1.0 second */
    DWORD i;
    MMRESULT mr;
    WCHAR msg[128];

    if (pfnOpen == NULL || pfnPrep == NULL || pfnWrite == NULL ||
        pfnReset == NULL || pfnUnprep == NULL || pfnClose == NULL)
    {
        RefreshStatus(L"WaveAPI not included in this OS image.");
        return;
    }

    if (SafeWaveOutGetNumDevs() == 0U)
    {
        RefreshStatus(L"No WAV device active. Switch to USB Host & attach a UAC1 USB DAC.");
        return;
    }

    pcm = (INT16 *)LocalAlloc(LPTR, numSamples * 2U * sizeof(INT16));
    if (pcm == NULL)
    {
        RefreshStatus(L"Out of memory allocating tone buffer.");
        return;
    }

    /* 440 Hz sine wave with short 20 ms fade-in/out */
    for (i = 0U; i < numSamples; i++)
    {
        UINT32 phase = (UINT32)(((ULONGLONG)i * 440ULL * 64ULL) / (ULONGLONG)sampleRate);
        INT32 val = (INT32)EvalSine64(phase);
        if (i < 882U)
        {
            val = (val * (INT32)i) / 882;
        }
        else if (i > (numSamples - 882U))
        {
            val = (val * (INT32)(numSamples - i)) / 882;
        }
        pcm[i * 2U]     = (INT16)val;
        pcm[i * 2U + 1] = (INT16)val;
    }

    memset(&wfx, 0, sizeof(wfx));
    wfx.wFormatTag      = WAVE_FORMAT_PCM;
    wfx.nChannels       = 2;
    wfx.nSamplesPerSec  = sampleRate;
    wfx.wBitsPerSample  = 16;
    wfx.nBlockAlign     = 4;
    wfx.nAvgBytesPerSec = sampleRate * 4U;

    mr = pfnOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR)
    {
        wsprintfW(msg, L"waveOutOpen failed (err=%u).", (UINT)mr);
        RefreshStatus(msg);
        LocalFree(pcm);
        return;
    }

    memset(&wh, 0, sizeof(wh));
    wh.lpData         = (LPSTR)pcm;
    wh.dwBufferLength = numSamples * 4U;
    mr = pfnPrep(hwo, &wh, sizeof(wh));
    if (mr != MMSYSERR_NOERROR)
    {
        wsprintfW(msg, L"waveOutPrepareHeader failed (err=%u).", (UINT)mr);
        RefreshStatus(msg);
        pfnClose(hwo);
        LocalFree(pcm);
        return;
    }
    mr = pfnWrite(hwo, &wh, sizeof(wh));
    if (mr == MMSYSERR_NOERROR)
    {
        DWORD t0 = GetTickCount();
        while ((wh.dwFlags & WHDR_DONE) == 0U && (GetTickCount() - t0) < 2500U)
        {
            Sleep(20);
        }
        RefreshStatus(L"Played 440 Hz test tone via USB Audio (UAC1).");
    }
    else
    {
        wsprintfW(msg, L"waveOutWrite failed (err=%u).", (UINT)mr);
        RefreshStatus(msg);
    }

    pfnReset(hwo);
    pfnUnprep(hwo, &wh, sizeof(wh));
    pfnClose(hwo);
    LocalFree(pcm);
}

static void AppendStr(WCHAR *dst, DWORD cchDst, const WCHAR *src)
{
    DWORD cur = (DWORD)wcslen(dst);
    DWORD add = (DWORD)wcslen(src);
    if (cur + 1U >= cchDst) return;
    if (add > (cchDst - 1U - cur)) add = cchDst - 1U - cur;
    memcpy(dst + cur, src, add * sizeof(WCHAR));
    dst[cur + add] = L'\0';
}

static void ShowStorageAndEmmcInfo(void)
{
    static WCHAR buf[4096];
    static char ring[8192];
    STOREINFO si;
    HANDLE hFindStore;
    DWORD cbRet = 0U;
    WCHAR line[256];

    buf[0] = L'\0';
    AppendStr(buf, 4096, L"=== StorageManager Stores & Partitions ===\r\n");

    memset(&si, 0, sizeof(si));
    si.cbSize = sizeof(si);
    hFindStore = FindFirstStore(&si);
    if (hFindStore != INVALID_HANDLE_VALUE)
    {
        do
        {
            HANDLE hStore;
            wsprintfW(line, L"[STORE] %s (%s) secs=%lu parts=%lu mnt=%lu attr=0x%X\r\n",
                      si.szDeviceName, si.szStoreName, (DWORD)si.snNumSectors,
                      si.dwPartitionCount, si.dwMountCount, si.dwAttributes);
            AppendStr(buf, 4096, line);

            hStore = OpenStore(si.szDeviceName);
            if (hStore != INVALID_HANDLE_VALUE)
            {
                PARTINFO pi;
                HANDLE hFindPart;
                memset(&pi, 0, sizeof(pi));
                pi.cbSize = sizeof(pi);
                hFindPart = FindFirstPartition(hStore, &pi);
                if (hFindPart != INVALID_HANDLE_VALUE)
                {
                    do
                    {
                        wsprintfW(line, L"  [PART] %s vol='%s' type=0x%02X attr=0x%02X secs=%lu\r\n",
                                  pi.szPartitionName, pi.szVolumeName,
                                  (UINT)pi.bPartType, (UINT)pi.dwAttributes,
                                  (DWORD)pi.snNumSectors);
                        AppendStr(buf, 4096, line);
                    } while (FindNextPartition(hFindPart, &pi));
                    FindClosePartition(hFindPart);
                }
                CloseHandle(hStore);
            }
            memset(&si, 0, sizeof(si));
            si.cbSize = sizeof(si);
        } while (FindNextStore(hFindStore, &si));
        FindCloseStore(hFindStore);
    }
    else
    {
        AppendStr(buf, 4096, L"  (FindFirstStore returned none)\r\n");
    }

    wsprintfW(line, L"[ATTR] \\InternalFlash=0x%08X\r\n",
              GetFileAttributesW(L"\\InternalFlash"));
    AppendStr(buf, 4096, line);

    {
        HANDLE hKbd = CreateFileW(L"BKB1:", GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  NULL, OPEN_EXISTING, 0, NULL);
        if (hKbd != INVALID_HANDLE_VALUE)
        {
            BRAIN_HINGE_STATE hs;
            DWORD hsRet = 0U;
            memset(&hs, 0, sizeof(hs));
            if (DeviceIoControl(hKbd, IOCTL_BRAIN_KBD_GET_HINGE_STATE,
                                NULL, 0, &hs, sizeof(hs), &hsRet, NULL))
            {
                wsprintfW(line, L"[HINGE] en=%lu lid=%lu tab=%lu dir=%u vbus=%lu sw=%lu blk=%lu lastRaw=0x%02X\r\n",
                          hs.hingeControlEnable, hs.lidClosed, hs.tabletMode,
                          (UINT)hs.closingDir, hs.usbVbusOn, hs.switchEvents,
                          hs.blockedEvents, (UINT)hs.lastSwitchRaw);
                AppendStr(buf, 4096, line);
            }
            CloseHandle(hKbd);
        }
    }

    AppendStr(buf, 4096, L"=== Kernel Log ([EMMC]/[KBD]/[BKL]) ===\r\n");
    memset(ring, 0, sizeof(ring));
    if (KernelIoControl(IOCTL_BRAIN_READ_RINGLOG, NULL, 0, ring, sizeof(ring) - 1, &cbRet) && cbRet > 0)
    {
        char *p = ring;
        ring[cbRet] = '\0';
        while (*p)
        {
            char *nl = strchr(p, '\n');
            if (nl != NULL) *nl = '\0';
            if (strstr(p, "[EMMC]") != NULL ||
                strstr(p, "[KBD]") != NULL ||
                strstr(p, "[BKL]") != NULL)
            {
                WCHAR wln[180];
                int n = MultiByteToWideChar(CP_ACP, 0, p, -1, wln, 178);
                if (n > 0)
                {
                    wln[177] = L'\0';
                    AppendStr(buf, 4096, wln);
                    AppendStr(buf, 4096, L"\r\n");
                }
            }
            if (nl == NULL) break;
            p = nl + 1;
        }
    }

    if (g_hStatus != NULL)
    {
        SetWindowTextW(g_hStatus, buf);
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
        case WM_CREATE:
            g_hStatus = CreateWindowW(L"EDIT", L"",
                                      WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL |
                                      ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                      12, 10, 496, 134, hwnd, (HMENU)IDC_STATUS_TEXT, NULL, NULL);
            CreateWindowW(L"BUTTON", L"1. RNDIS (Win10/ActiveSync)", WS_CHILD | WS_VISIBLE,
                          12, 150, 240, 34, hwnd, (HMENU)IDC_BTN_RNDIS, NULL, NULL);
            CreateWindowW(L"BUTTON", L"2. Mass Storage (driver only)", WS_CHILD | WS_VISIBLE,
                          268, 150, 240, 34, hwnd, (HMENU)IDC_BTN_MSC, NULL, NULL);
            CreateWindowW(L"BUTTON", L"3. USB Serial (ActiveSync/COM)", WS_CHILD | WS_VISIBLE,
                          12, 192, 240, 34, hwnd, (HMENU)IDC_BTN_SERIAL, NULL, NULL);
            CreateWindowW(L"BUTTON", L"4. USB Host (HID/MSC/Audio)", WS_CHILD | WS_VISIBLE,
                          268, 192, 240, 34, hwnd, (HMENU)IDC_BTN_HOST, NULL, NULL);
            CreateWindowW(L"BUTTON", L"Start ActiveSync (repllog)", WS_CHILD | WS_VISIBLE,
                          12, 234, 240, 34, hwnd, (HMENU)IDC_BTN_ACTIVESYNC, NULL, NULL);
            CreateWindowW(L"BUTTON", L"Play 440Hz Audio Test", WS_CHILD | WS_VISIBLE,
                          268, 234, 240, 34, hwnd, (HMENU)IDC_BTN_TONE, NULL, NULL);
            CreateWindowW(L"BUTTON", L"Reboot Now", WS_CHILD | WS_VISIBLE,
                          12, 280, 155, 34, hwnd, (HMENU)IDC_BTN_REBOOT, NULL, NULL);
            CreateWindowW(L"BUTTON", L"eMMC/Storage Info", WS_CHILD | WS_VISIBLE,
                          182, 280, 155, 34, hwnd, (HMENU)IDC_BTN_STORINFO, NULL, NULL);
            CreateWindowW(L"BUTTON", L"Close", WS_CHILD | WS_VISIBLE,
                          353, 280, 155, 34, hwnd, (HMENU)IDC_BTN_CLOSE, NULL, NULL);
            RefreshStatus(NULL);
            return 0;

        case WM_COMMAND:
            switch (LOWORD(wp))
            {
                case IDC_BTN_RNDIS:      ApplyUsbMode(USB_MODE_RNDIS);   return 0;
                case IDC_BTN_MSC:        ApplyUsbMode(USB_MODE_MSC);     return 0;
                case IDC_BTN_SERIAL:     ApplyUsbMode(USB_MODE_SERIAL);  return 0;
                case IDC_BTN_HOST:       ApplyUsbMode(USB_MODE_HOST);    return 0;
                case IDC_BTN_ACTIVESYNC: LaunchActiveSync();             return 0;
                case IDC_BTN_TONE:       PlayTestTone();                 return 0;
                case IDC_BTN_STORINFO:   ShowStorageAndEmmcInfo();       return 0;
                case IDC_BTN_REBOOT:
                {
                    DWORD pmRes;
                    RegFlushKey(HKEY_LOCAL_MACHINE);
                    RegFlushKey(HKEY_CURRENT_USER);
                    Sleep(200);
                    /* Use Power Manager so FATFS/Hive dismounts cleanly before IOCTL_HAL_REBOOT */
                    pmRes = SetSystemPowerState(NULL, POWER_STATE_RESET, POWER_FORCE);
                    if (pmRes != ERROR_SUCCESS)
                    {
                        WCHAR rmsg[96];
                        wsprintfW(rmsg, L"Reboot failed (pm err=%lu); please press Reset.", pmRes);
                        RefreshStatus(rmsg);
                    }
                    return 0;
                }
                case IDC_BTN_CLOSE:
                    DestroyWindow(hwnd);
                    return 0;
            }
            break;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nShow)
{
    WNDCLASSW wc;
    HWND hwnd;
    MSG msg;

    UNREFERENCED_PARAMETER(hPrev);
    UNREFERENCED_PARAMETER(lpCmdLine);

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"BrainUsbModeWnd";
    RegisterClassW(&wc);

    hwnd = CreateWindowW(L"BrainUsbModeWnd", L"BRAINMX28 USB0 Mode & USB Audio",
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                         130, 55, 528, 355, NULL, NULL, hInst, NULL);
    if (hwnd == NULL)
    {
        return 1;
    }

    ShowWindow(hwnd, nShow);
    UpdateWindow(hwnd);

    while (GetMessageW(&msg, NULL, 0, 0))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
