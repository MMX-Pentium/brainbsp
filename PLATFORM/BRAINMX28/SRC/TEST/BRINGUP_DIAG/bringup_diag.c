/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * User-mode M3 bringup verifier (bringup_diag.exe).
 * Auto-launched from HKLM\Init\Launch90.
 *
 * Verifies:
 *   1. User-mode process execution & SignalStarted() handshake.
 *   2. RAM filesystem file create / write / read-back / verify (\Temp\brain_diag.txt).
 *   3. Worker thread creation, Sleep(), and Event wait/signal scheduling.
 *   4. OAL IOCTL_BRAIN_GET_BOOT_STATE telemetry readback (timerIrqCount).
 *   5. Continuous 1-second heartbeat logged via NKDbgPrintfW (rendered live on PW-SH1 LCD).
 */

#pragma warning(push)
#pragma warning(disable: 4115 4201 4204 4214)
#include <windows.h>
#include <winioctl.h>
#pragma warning(pop)

#include "pwsh1_board.h"
#include "ioctl_cfg.h"

static HANDLE g_hWorkerDone = NULL;
static volatile DWORD g_workerTicks = 0;

static DWORD WINAPI DiagWorkerThread(LPVOID lpParam)
{
    UNREFERENCED_PARAMETER(lpParam);
    Sleep(250);
    g_workerTicks = GetTickCount();
    if (g_hWorkerDone != NULL)
    {
        SetEvent(g_hWorkerDone);
    }
    return 0;
}

static BOOL TestRamFs(VOID)
{
    static const char s_pattern[] = "BRAINMX28-RAMFS-OK-2026";
    char buf[64];
    DWORD written = 0, readBytes = 0;
    HANDLE hFile;
    BOOL ok = FALSE;

    CreateDirectory(L"\\Temp", NULL);
    hFile = CreateFile(L"\\Temp\\brain_diag.txt",
                       GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        return FALSE;
    }
    if (!WriteFile(hFile, s_pattern, (DWORD)(sizeof(s_pattern) - 1), &written, NULL) ||
        written != (DWORD)(sizeof(s_pattern) - 1))
    {
        CloseHandle(hFile);
        return FALSE;
    }
    CloseHandle(hFile);

    memset(buf, 0, sizeof(buf));
    hFile = CreateFile(L"\\Temp\\brain_diag.txt",
                       GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        return FALSE;
    }
    if (ReadFile(hFile, buf, sizeof(buf) - 1, &readBytes, NULL) &&
        readBytes == written &&
        memcmp(buf, s_pattern, written) == 0)
    {
        ok = TRUE;
    }
    CloseHandle(hFile);
    return ok;
}

static BOOL TestWorkerThread(VOID)
{
    HANDLE hThread;
    DWORD waitRes;

    g_hWorkerDone = CreateEvent(NULL, TRUE, FALSE, NULL);
    if (g_hWorkerDone == NULL)
    {
        return FALSE;
    }

    hThread = CreateThread(NULL, 0, DiagWorkerThread, NULL, 0, NULL);
    if (hThread == NULL)
    {
        CloseHandle(g_hWorkerDone);
        g_hWorkerDone = NULL;
        return FALSE;
    }

    waitRes = WaitForSingleObject(g_hWorkerDone, 2000);
    WaitForSingleObject(hThread, 1000);
    CloseHandle(hThread);
    CloseHandle(g_hWorkerDone);
    g_hWorkerDone = NULL;

    return (waitRes == WAIT_OBJECT_0) ? TRUE : FALSE;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nShowCmd)
{
    BOOL ramfsOk, threadOk;
    DWORD seq = 0;
    BRAIN_BOOT_STATE st;
    DWORD bytesRet = 0;
    SYSTEMTIME now;

    UNREFERENCED_PARAMETER(hInst);
    UNREFERENCED_PARAMETER(hPrev);
    UNREFERENCED_PARAMETER(nShowCmd);

    if (lpCmdLine != NULL && lpCmdLine[0] != L'\0')
    {
        SignalStarted((DWORD)_wtol(lpCmdLine));
    }

    RETAILMSG(1, (L"====================================================\r\n"));
    RETAILMSG(1, (L"[DIAG] BrainBringup user-mode process STARTED!\r\n"));

    ramfsOk  = TestRamFs();
    threadOk = TestWorkerThread();
    RETAILMSG(1, (L"[DIAG] M3 Check: RAMFS=%s  THREAD=%s (wTick=%u)\r\n",
                  ramfsOk ? L"PASS" : L"FAIL",
                  threadOk ? L"PASS" : L"FAIL",
                  g_workerTicks));

    for (;;)
    {
        seq++;
        GetLocalTime(&now);
        memset(&st, 0, sizeof(st));
        bytesRet = 0;
        KernelIoControl(IOCTL_BRAIN_GET_BOOT_STATE, NULL, 0,
                        &st, sizeof(st), &bytesRet);

        RETAILMSG(1, (L"[DIAG] #%04u tick=%u ms  %02u:%02u:%02u  irq=%u  RAMFS=%s THR=%s\r\n",
                      seq,
                      GetTickCount(),
                      now.wHour, now.wMinute, now.wSecond,
                      st.timerIrqCount,
                      ramfsOk ? L"OK" : L"NG",
                      threadOk ? L"OK" : L"NG"));
        Sleep(1000);
    }
}
