/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Boot-time initializer for persistent user directories under
 * \Storage Card\System (external microSD SSP1 ONLY).
 *
 * Safety invariants:
 *   - NEVER creates a RAM \Storage Card directory (checks FILE_ATTRIBUTE_TEMPORARY
 *     which CE 6.0 FSDMGR sets on mounted external volumes so SDMemory never gets
 *     displaced to \Storage Card2).
 *   - Always calls SignalStarted() promptly so HKLM\Init never stalls.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4201 4214)
#include <windows.h>
#pragma warning(pop)

#define SD_WAIT_RETRIES     30U
#define SD_WAIT_STEP_MS     100U

static const WCHAR * const s_userDirs[] = {
    L"\\Storage Card\\System",
    L"\\Storage Card\\System\\My Documents",
    L"\\Storage Card\\System\\Favorites",
    L"\\Storage Card\\System\\Application Data",
    L"\\Storage Card\\System\\Program Files",
    L"\\Storage Card\\System\\Recent",
    L"\\Storage Card\\System\\StartUp"
};

static BOOL IsExternalSdMounted(VOID)
{
    DWORD attr = GetFileAttributesW(L"\\Storage Card");
    if (attr == INVALID_FILE_ATTRIBUTES)
    {
        return FALSE;
    }
    return ((attr & FILE_ATTRIBUTE_DIRECTORY) != 0U &&
            (attr & FILE_ATTRIBUTE_TEMPORARY) != 0U) ? TRUE : FALSE;
}

static DWORD ParseLaunchId(LPWSTR lpCmdLine)
{
    DWORD val = 0U;
    if (lpCmdLine == NULL)
    {
        return 0U;
    }
    while (*lpCmdLine == L' ' || *lpCmdLine == L'\t')
    {
        lpCmdLine++;
    }
    while (*lpCmdLine >= L'0' && *lpCmdLine <= L'9')
    {
        val = (val * 10U) + (DWORD)(*lpCmdLine - L'0');
        lpCmdLine++;
    }
    return val;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nShow)
{
    DWORD launchId = ParseLaunchId(lpCmdLine);
    UINT32 retry, i;
    BOOL mounted = FALSE;

    UNREFERENCED_PARAMETER(hInst);
    UNREFERENCED_PARAMETER(hPrev);
    UNREFERENCED_PARAMETER(nShow);

    for (retry = 0U; retry < SD_WAIT_RETRIES; retry++)
    {
        if (IsExternalSdMounted())
        {
            mounted = TRUE;
            break;
        }
        Sleep(SD_WAIT_STEP_MS);
    }

    if (mounted)
    {
        for (i = 0U; i < (sizeof(s_userDirs) / sizeof(s_userDirs[0])); i++)
        {
            CreateDirectoryW(s_userDirs[i], NULL);
        }
        RETAILMSG(1, (L"[USERDIR] Ensured \\Storage Card\\System user folders\r\n"));
    }
    else
    {
        RETAILMSG(1, (L"[USERDIR] \\Storage Card not mounted yet; skipped folder init\r\n"));
    }

    if (launchId != 0U)
    {
        SignalStarted(launchId);
    }
    return 0;
}
