/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room no-op KITL stub for SHARP Brain PW-SH1.
 * PW-SH1 has no Ethernet KITL transport; returning FALSE from OEMKitlStartup()
 * and OEMKitlInit() lets CE 6.0 boot cleanly even when a VS2005 GUI OS Design
 * leaves Enable KITL (IMGNOKITL unset) enabled.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4201 4204 4214)
#include <windows.h>
#include <nkexport.h>
#include <kitl.h>
#pragma warning(pop)

#ifdef DEBUG
DBGPARAM dpCurSettings = {
    L"KITL", {
        L"Warning", L"Init", L"Frame Dump", L"Timer",
        L"Send", L"Recv", L"Retransmit", L"Cmd",
        L"Zone 8", L"Zone 9", L"Zone 10", L"Zone 11",
        L"Zone 12", L"Zone 13", L"Zone 14", L"Zone 15"
    },
    0x00000001
};
#endif

BOOL OEMKitlStartup(void)
{
    return FALSE;
}

BOOL OEMKitlInit(PKITLTRANSPORT pKitl)
{
    UNREFERENCED_PARAMETER(pKitl);
    return FALSE;
}

BOOL OEMKitlIoctl(DWORD code, VOID *pInBuffer, DWORD inSize,
                  VOID *pOutBuffer, DWORD outSize, DWORD *pOutSize)
{
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(pInBuffer);
    UNREFERENCED_PARAMETER(inSize);
    UNREFERENCED_PARAMETER(pOutBuffer);
    UNREFERENCED_PARAMETER(outSize);
    if (pOutSize != NULL)
    {
        *pOutSize = 0;
    }
    /* CE 6.0 KernelIoctl() only falls through from CallKitlIoctl() to
     * OEMIoControl() when LastError is ERROR_NOT_SUPPORTED (0x32). */
    NKSetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}
