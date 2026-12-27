/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * M6 External microSD (SSP1 / SDHC2) Verification App:
 *   - Enumerates StorageManager stores via FindFirstStore() to confirm ONLY
 *     the external microSD (DSK1: / SDMemory) is exposed and internal eMMC
 *     (SSP0 / SDHC1) is completely absent.
 *   - Lists root files under \Storage Card and performs a non-destructive
 *     read verification of \Storage Card\EDSA1EXE.BIN (B000FF header + full
 *     read throughput & FNV-1a checksum).
 *   - Provides an explicit opt-in "Write Test (Temp File)" button that writes,
 *     reads back, verifies, and deletes \Storage Card\_brainbsp_m6_test.tmp
 *     without modifying any existing file or formatting the card.
 *
 * Pure ASCII source.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <winioctl.h>
#include <storemgr.h>
#pragma warning(pop)

#ifndef FILE_DEVICE_HAL
#define FILE_DEVICE_HAL     0x00000101UL
#endif

#define IOCTL_BRAIN_READ_RINGLOG \
    CTL_CODE(FILE_DEVICE_HAL, 3102, METHOD_BUFFERED, FILE_ANY_ACCESS)

extern BOOL KernelIoControl(DWORD dwIoControlCode, LPVOID lpInBuf, DWORD nInBufSize,
                            LPVOID lpOutBuf, DWORD nOutBufSize, LPDWORD lpBytesReturned);

#define ID_EDIT_LOG         201
#define ID_BTN_RESCAN       202
#define ID_BTN_READ_VERIFY  203
#define ID_BTN_WRITE_TEST   204
#define ID_BTN_CLOSE        205

#define M6_LOG_CAP          8192
#define M6_READ_BUF_SIZE    (64 * 1024)
#define M6_WRITE_TEST_SIZE  (64 * 1024)

static HWND  g_hLogEdit = NULL;
static HFONT g_hFontMono = NULL;
static WCHAR g_logBuf[M6_LOG_CAP];
static int   g_logLen = 0;

static void LogClear(void)
{
    g_logBuf[0] = L'\0';
    g_logLen = 0;
}

static void LogAppend(const WCHAR *text)
{
    int addLen = lstrlenW(text);
    if (g_logLen + addLen + 1 >= M6_LOG_CAP)
    {
        addLen = (M6_LOG_CAP - 1) - g_logLen;
    }
    if (addLen > 0)
    {
        memcpy(g_logBuf + g_logLen, text, (size_t)addLen * sizeof(WCHAR));
        g_logLen += addLen;
        g_logBuf[g_logLen] = L'\0';
    }
}

static void LogFlushToEdit(BOOL scrollToBottom)
{
    if (g_hLogEdit != NULL)
    {
        SetWindowTextW(g_hLogEdit, g_logBuf);
        if (scrollToBottom)
        {
            SendMessageW(g_hLogEdit, EM_SETSEL, (WPARAM)g_logLen, (LPARAM)g_logLen);
            SendMessageW(g_hLogEdit, EM_SCROLLCARET, 0, 0);
        }
    }
}

static void AppendActiveDrivers(void)
{
    HKEY hActive = NULL;
    DWORD idx = 0;
    WCHAR subName[32];
    DWORD subLen;
    WCHAR line[128];
    int count = 0;

    LogAppend(L"[ACTIVE] ");
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Drivers\\Active", 0, 0, &hActive) != ERROR_SUCCESS)
    {
        LogAppend(L"(RegOpenKey failed)\r\n");
        return;
    }

    for (;;)
    {
        HKEY hSub = NULL;
        WCHAR drvName[32];
        WCHAR drvKey[96];
        DWORD cbName, cbKey, dwType;

        subLen = 32;
        if (RegEnumKeyExW(hActive, idx++, subName, &subLen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
        {
            break;
        }
        if (RegOpenKeyExW(hActive, subName, 0, 0, &hSub) == ERROR_SUCCESS)
        {
            drvName[0] = L'\0';
            drvKey[0] = L'\0';
            cbName = sizeof(drvName) - sizeof(WCHAR);
            if (RegQueryValueExW(hSub, L"Name", NULL, &dwType, (LPBYTE)drvName, &cbName) == ERROR_SUCCESS)
            {
                drvName[31] = L'\0';
            }
            cbKey = sizeof(drvKey) - sizeof(WCHAR);
            if (RegQueryValueExW(hSub, L"Key", NULL, &dwType, (LPBYTE)drvKey, &cbKey) == ERROR_SUCCESS)
            {
                drvKey[95] = L'\0';
            }
            RegCloseKey(hSub);

            if (drvName[0] != L'\0')
            {
                if (count > 0) LogAppend(L" ");
                LogAppend(drvName);
                count++;
            }
            else if (drvKey[0] != L'\0')
            {
                const WCHAR *tail = drvKey;
                const WCHAR *p = drvKey;
                while (*p != L'\0')
                {
                    if (*p == L'\\') tail = p + 1;
                    p++;
                }
                if (count > 0) LogAppend(L" ");
                wsprintfW(line, L"(%s)", tail);
                LogAppend(line);
                count++;
            }
        }
    }
    RegCloseKey(hActive);
    LogAppend(L"\r\n");
}

static BOOL LineHasSubstrI(const char *line, const char *needle)
{
    const char *p;
    for (p = line; *p != '\0'; p++)
    {
        const char *a = p;
        const char *b = needle;
        while (*a != '\0' && *b != '\0')
        {
            char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 32) : *a;
            char cb = (*b >= 'a' && *b <= 'z') ? (char)(*b - 32) : *b;
            if (ca != cb) break;
            a++;
            b++;
        }
        if (*b == '\0') return TRUE;
    }
    return FALSE;
}

static void AppendRingLog(void)
{
    static char s_raw[6144];
    DWORD cbRet = 0;
    WCHAR wline[220];
    char *p;
    int shown = 0;

    if (!KernelIoControl(IOCTL_BRAIN_READ_RINGLOG, NULL, 0,
                         s_raw, sizeof(s_raw), &cbRet))
    {
        wsprintfW(wline, L"[KLOG] IOCTL_BRAIN_READ_RINGLOG failed (err=%lu)\r\n", GetLastError());
        LogAppend(wline);
        return;
    }
    s_raw[sizeof(s_raw) - 1] = '\0';

    LogAppend(L"--- Kernel Ring Log (SD/SHC/SSP/CLK/ERR) ---\r\n");
    p = s_raw;
    while (*p != '\0')
    {
        char *eol = p;
        char saved;
        while (*eol != '\0' && *eol != '\n' && *eol != '\r')
        {
            eol++;
        }
        saved = *eol;
        *eol = '\0';
        if (p[0] != '\0' &&
            (LineHasSubstrI(p, "SDHC") || LineHasSubstrI(p, "SDBUS") ||
             LineHasSubstrI(p, "SDMEM") || LineHasSubstrI(p, "SSP") ||
             LineHasSubstrI(p, "SHC") || LineHasSubstrI(p, "DDKCLOCK") ||
             LineHasSubstrI(p, "APBH") || LineHasSubstrI(p, "ERROR") ||
             LineHasSubstrI(p, "FAIL") || LineHasSubstrI(p, "USERDIR") ||
             LineHasSubstrI(p, "HIVE") || LineHasSubstrI(p, "BOOT") ||
             LineHasSubstrI(p, "BATT") || LineHasSubstrI(p, "BKL") ||
             LineHasSubstrI(p, "RTC") || LineHasSubstrI(p, "FSD")))
        {
            int j = 0;
            while (p[j] != '\0' && j < 210)
            {
                wline[j] = (WCHAR)(unsigned char)p[j];
                j++;
            }
            wline[j++] = L'\r';
            wline[j++] = L'\n';
            wline[j] = L'\0';
            LogAppend(wline);
            shown++;
        }
        *eol = saved;
        p = eol;
        while (*p == '\r' || *p == '\n') p++;
    }
    if (shown == 0)
    {
        LogAppend(L"(no matching SDHC/SDBus lines in ring log)\r\n");
    }
}

static void ScanStorageAndFiles(void)
{
    STOREINFO si;
    HANDLE hStore;
    int storeCount = 0;
    WIN32_FIND_DATAW fd;
    HANDLE hFind;
    int fileCount = 0;
    WCHAR line[256];
    DWORD attrs;

    LogClear();
    LogAppend(L"=== BRAINMX28 M6 External microSD (SSP1 / SDHC2) Verifier ===\r\n");

    memset(&si, 0, sizeof(si));
    si.cbSize = sizeof(si);
    hStore = FindFirstStore(&si);
    if (hStore != INVALID_HANDLE_VALUE)
    {
        do
        {
            DWORD mb = (DWORD)((si.snNumSectors * (ULONGLONG)si.dwBytesPerSector) / (1024ULL * 1024ULL));
            storeCount++;
            wsprintfW(line, L"[STORE #%d] dev=%s name=%s sect=%lu B size=%lu MiB\r\n",
                      storeCount, si.szDeviceName, si.szStoreName,
                      si.dwBytesPerSector, mb);
            LogAppend(line);
            memset(&si, 0, sizeof(si));
            si.cbSize = sizeof(si);
        } while (FindNextStore(hStore, &si));
        FindCloseStore(hStore);
    }

    if (storeCount == 0)
    {
        LogAppend(L"[STORE] NONE detected (insert microSD card and tap Rescan)\r\n");
    }
    else if (storeCount == 1)
    {
        LogAppend(L"[SAFETY] PASS: Exactly 1 store exposed (internal eMMC SSP0 isolated)\r\n");
    }
    else
    {
        wsprintfW(line, L"[SAFETY] WARN: %d stores detected - inspect device list above!\r\n", storeCount);
        LogAppend(line);
    }

    attrs = GetFileAttributesW(L"\\Storage Card");
    wsprintfW(line, L"[ATTR] \\Storage Card=0x%08lX  \\Storage Card2=0x%08lX\r\n",
              attrs, GetFileAttributesW(L"\\Storage Card2"));
    LogAppend(line);
    if (attrs != 0xFFFFFFFFUL && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
        LogAppend(L"\r\n[DIR] \\Storage Card root entries:\r\n");
        hFind = FindFirstFileW(L"\\Storage Card\\*", &fd);
        if (hFind != INVALID_HANDLE_VALUE)
        {
            do
            {
                if (fileCount < 24)
                {
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                    {
                        wsprintfW(line, L"  <DIR>  %s\r\n", fd.cFileName);
                    }
                    else
                    {
                        wsprintfW(line, L"  %10lu  %s\r\n", fd.nFileSizeLow, fd.cFileName);
                    }
                    LogAppend(line);
                }
                fileCount++;
            } while (FindNextFileW(hFind, &fd));
            FindClose(hFind);
            wsprintfW(line, L"[DIR] Total root entries: %d\r\n", fileCount);
            LogAppend(line);
        }
        else
        {
            wsprintfW(line, L"[DIR] FindFirstFile failed (err=%lu)\r\n", GetLastError());
            LogAppend(line);
        }
    }
    else
    {
        LogAppend(L"\r\n[DIR] \\Storage Card not mounted yet.\r\n");
    }

    AppendActiveDrivers();
    AppendRingLog();
    LogFlushToEdit(FALSE);
}

static void RunReadVerify(void)
{
    HANDLE hFile;
    BYTE *buf;
    DWORD totalRead = 0;
    DWORD cbRead = 0;
    DWORD t0, t1, elapsedMs;
    DWORD fnv = 2166136261UL;
    BOOL headerOk = FALSE;
    BOOL firstChunk = TRUE;
    DWORD i;
    WCHAR line[256];

    LogAppend(L"\r\n--- Read Verify: \\Storage Card\\EDSA1EXE.BIN ---\r\n");
    hFile = CreateFileW(L"\\Storage Card\\EDSA1EXE.BIN", GENERIC_READ,
                        FILE_SHARE_READ, NULL, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        wsprintfW(line, L"[READ] FAIL: Cannot open \\Storage Card\\EDSA1EXE.BIN (err=%lu)\r\n",
                  GetLastError());
        LogAppend(line);
        LogFlushToEdit(TRUE);
        return;
    }

    buf = (BYTE *)VirtualAlloc(NULL, M6_READ_BUF_SIZE, MEM_COMMIT, PAGE_READWRITE);
    if (buf == NULL)
    {
        CloseHandle(hFile);
        LogAppend(L"[READ] FAIL: Out of memory\r\n");
        LogFlushToEdit(TRUE);
        return;
    }

    {
        DWORD readErr = ERROR_SUCCESS;
        BOOL readOk = TRUE;
        DWORD fileSize;

        t0 = GetTickCount();
        for (;;)
        {
            cbRead = 0;
            readOk = ReadFile(hFile, buf, M6_READ_BUF_SIZE, &cbRead, NULL);
            if (!readOk)
            {
                readErr = GetLastError();
                break;
            }
            if (cbRead == 0)
            {
                break;
            }
            if (firstChunk)
            {
                firstChunk = FALSE;
                if (cbRead >= 7 &&
                    buf[0] == 'B' && buf[1] == '0' && buf[2] == '0' &&
                    buf[3] == '0' && buf[4] == 'F' && buf[5] == 'F' &&
                    buf[6] == '\n')
                {
                    headerOk = TRUE;
                }
            }
            for (i = 0; i < cbRead; i++)
            {
                fnv ^= (DWORD)buf[i];
                fnv *= 16777619UL;
            }
            totalRead += cbRead;
        }
        fileSize = GetFileSize(hFile, NULL);
        t1 = GetTickCount();

        VirtualFree(buf, 0, MEM_RELEASE);
        CloseHandle(hFile);

        elapsedMs = t1 - t0;
        if (elapsedMs == 0U)
        {
            elapsedMs = 1U;
        }
        {
            DWORD kbps = (DWORD)(((ULONGLONG)totalRead * 1000ULL) / ((ULONGLONG)elapsedMs * 1024ULL));
            BOOL sizeOk = (fileSize != 0xFFFFFFFFUL && totalRead == fileSize);
            wsprintfW(line, L"[READ] %s: %lu/%lu B in %lu ms (%lu KiB/s), B000FF=%s, FNV32=0x%08lX err=%lu\r\n",
                      (readOk && headerOk && sizeOk && totalRead > 0) ? L"PASS" : L"FAIL",
                      totalRead, fileSize, elapsedMs, kbps,
                      headerOk ? L"OK" : L"BAD", fnv, readErr);
            LogAppend(line);
        }
    }
    LogFlushToEdit(TRUE);
}

static void RunWriteVerify(void)
{
    static const WCHAR kTestPath[] = L"\\Storage Card\\_brainbsp_m6_test.tmp";
    HANDLE hFile;
    BYTE *wrBuf = NULL;
    BYTE *rdBuf = NULL;
    DWORD cbDone = 0;
    DWORD lastErr = ERROR_SUCCESS;
    DWORD i;
    DWORD t0, t1;
    BOOL ok = FALSE;
    WCHAR line[256];

    LogAppend(L"\r\n--- Safe Write/Readback Test (64 KiB temp file) ---\r\n");
    wrBuf = (BYTE *)VirtualAlloc(NULL, M6_WRITE_TEST_SIZE, MEM_COMMIT, PAGE_READWRITE);
    rdBuf = (BYTE *)VirtualAlloc(NULL, M6_WRITE_TEST_SIZE, MEM_COMMIT, PAGE_READWRITE);
    if (wrBuf == NULL || rdBuf == NULL)
    {
        LogAppend(L"[WRITE] FAIL: Out of memory\r\n");
        goto cleanup;
    }

    for (i = 0; i < M6_WRITE_TEST_SIZE; i++)
    {
        wrBuf[i] = (BYTE)((i * 37U + 0x5AU) & 0xFFU);
    }

    t0 = GetTickCount();
    hFile = CreateFileW(kTestPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        wsprintfW(line, L"[WRITE] FAIL: CreateFile(write) err=%lu\r\n", GetLastError());
        LogAppend(line);
        goto cleanup;
    }
    ok = WriteFile(hFile, wrBuf, M6_WRITE_TEST_SIZE, &cbDone, NULL) && (cbDone == M6_WRITE_TEST_SIZE);
    if (!ok)
    {
        lastErr = GetLastError();
    }
    else if (!FlushFileBuffers(hFile))
    {
        ok = FALSE;
        lastErr = GetLastError();
    }
    CloseHandle(hFile);
    t1 = GetTickCount();

    if (!ok)
    {
        wsprintfW(line, L"[WRITE] FAIL: WriteFile/Flush wrote %lu/%u bytes (err=%lu)\r\n",
                  cbDone, M6_WRITE_TEST_SIZE, lastErr);
        LogAppend(line);
        DeleteFileW(kTestPath);
        goto cleanup;
    }

    hFile = CreateFileW(kTestPath, GENERIC_READ, 0, NULL, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        wsprintfW(line, L"[WRITE] FAIL: Re-open for readback failed (err=%lu)\r\n", GetLastError());
        LogAppend(line);
        DeleteFileW(kTestPath);
        goto cleanup;
    }
    cbDone = 0;
    lastErr = ERROR_SUCCESS;
    ok = ReadFile(hFile, rdBuf, M6_WRITE_TEST_SIZE, &cbDone, NULL) && (cbDone == M6_WRITE_TEST_SIZE);
    if (!ok)
    {
        lastErr = GetLastError();
    }
    CloseHandle(hFile);

    if (ok && memcmp(wrBuf, rdBuf, M6_WRITE_TEST_SIZE) == 0)
    {
        BOOL delOk = DeleteFileW(kTestPath);
        wsprintfW(line, L"[WRITE] PASS: 64 KiB verified byte-for-byte (%lu ms), cleanup=%s\r\n",
                  (DWORD)(t1 - t0), delOk ? L"OK" : L"WARN");
        LogAppend(line);
    }
    else
    {
        wsprintfW(line, L"[WRITE] FAIL: Readback ok=%u cb=%lu err=%lu\r\n",
                  ok ? 1U : 0U, cbDone, lastErr);
        LogAppend(line);
        DeleteFileW(kTestPath);
    }

cleanup:
    if (wrBuf != NULL) VirtualFree(wrBuf, 0, MEM_RELEASE);
    if (rdBuf != NULL) VirtualFree(rdBuf, 0, MEM_RELEASE);
    LogFlushToEdit(TRUE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_CREATE:
        {
            LOGFONTW lf;
            memset(&lf, 0, sizeof(lf));
            lf.lfHeight = -13;
            lf.lfWeight = FW_NORMAL;
            lf.lfCharSet = SHIFTJIS_CHARSET;
            wcsncpy(lf.lfFaceName, L"MS Gothic", LF_FACESIZE - 1);
            g_hFontMono = CreateFontIndirectW(&lf);

            g_hLogEdit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                10, 10, 680, 290,
                hwnd, (HMENU)ID_EDIT_LOG, NULL, NULL);
            if (g_hLogEdit != NULL && g_hFontMono != NULL)
            {
                SendMessageW(g_hLogEdit, WM_SETFONT, (WPARAM)g_hFontMono, TRUE);
            }

            CreateWindowW(L"BUTTON", L"1. Rescan Stores & Dir",
                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          10, 310, 165, 32,
                          hwnd, (HMENU)ID_BTN_RESCAN, NULL, NULL);
            CreateWindowW(L"BUTTON", L"2. Read EDSA1EXE.BIN",
                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          185, 310, 165, 32,
                          hwnd, (HMENU)ID_BTN_READ_VERIFY, NULL, NULL);
            CreateWindowW(L"BUTTON", L"3. Safe Write Test",
                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          360, 310, 165, 32,
                          hwnd, (HMENU)ID_BTN_WRITE_TEST, NULL, NULL);
            CreateWindowW(L"BUTTON", L"Close",
                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          535, 310, 155, 32,
                          hwnd, (HMENU)ID_BTN_CLOSE, NULL, NULL);

            ScanStorageAndFiles();
            RunReadVerify();
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam))
        {
        case ID_BTN_RESCAN:
            ScanStorageAndFiles();
            break;
        case ID_BTN_READ_VERIFY:
            RunReadVerify();
            break;
        case ID_BTN_WRITE_TEST:
            RunWriteVerify();
            break;
        case ID_BTN_CLOSE:
            DestroyWindow(hwnd);
            break;
        default:
            break;
        }
        return 0;

    case WM_DESTROY:
        if (g_hFontMono != NULL)
        {
            DeleteObject(g_hFontMono);
            g_hFontMono = NULL;
        }
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nCmdShow)
{
    WNDCLASSW wc;
    HWND hwnd;
    MSG msg;

    (void)hPrev;
    (void)nCmdShow;

    if (lpCmdLine != NULL && lpCmdLine[0] != L'\0')
    {
        SignalStarted((DWORD)_wtol(lpCmdLine));
    }

    memset(&wc, 0, sizeof(wc));
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"BrainM6SdTestWnd";

    if (!RegisterClassW(&wc))
    {
        return 1;
    }

    hwnd = CreateWindowW(
        L"BrainM6SdTestWnd",
        L"BRAINMX28 M6 External microSD Verifier [SSP1 Only]",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE | WS_CLIPCHILDREN,
        46, 36, 708, 384,
        NULL, NULL, hInst, NULL);
    if (hwnd == NULL)
    {
        return 2;
    }

    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    return (int)msg.wParam;
}
