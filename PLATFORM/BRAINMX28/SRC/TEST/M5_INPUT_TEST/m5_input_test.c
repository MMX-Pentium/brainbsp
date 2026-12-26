/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * M5 Interactive Verification App:
 *   - Verifies Japanese font rendering (msgothic.ac3 / MS UI Gothic)
 *   - Displays live BKB1: I2C1 keyboard driver telemetry via IOCTL_BRAIN_KBD_GET_STATS
 *   - Provides a multiline EDIT control for physical keyboard & IME 3.1 kanji conversion
 *   - Provides a live touch/stylus drawing pad + TouchCalibrate() + WordPad launcher
 *
 * Pure ASCII source: Japanese UTF-16 test strings use \xXXXX escapes.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#include <winioctl.h>
#pragma warning(pop)

#define ID_TIMER_POLL       1
#define ID_EDIT_INPUT       101
#define ID_BTN_CALIBRATE    102
#define ID_BTN_WORDPAD      103
#define ID_BTN_CLEAR        104

#define IOCTL_BRAIN_KBD_GET_STATS \
    CTL_CODE(FILE_DEVICE_KEYBOARD, 3200, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _BRAIN_KBD_STATS {
    DWORD ready;
    DWORD i2cOpenOk;
    DWORD irqBoundOk;
    DWORD irqCount;
    DWORD i2cErrors;
    DWORD keyEvents;
    DWORD switchEvents;
    BYTE  lastRawByte;
    BYTE  lastVk;
    BYTE  symbolHeld;
    BYTE  reserved;
} BRAIN_KBD_STATS;

typedef BOOL (WINAPI *PFN_TOUCH_CALIBRATE)(void);

#define MAX_TRAIL_PTS 128

static HWND    g_hMainWnd = NULL;
static HWND    g_hEdit = NULL;
static WNDPROC g_pfnOrigEditProc = NULL;
static HFONT   g_hFontUi = NULL;
static HFONT   g_hFontMono = NULL;
static HBRUSH  g_hBrBg = NULL;
static HBRUSH  g_hBrHdr = NULL;
static HBRUSH  g_hBrWhite = NULL;
static HBRUSH  g_hBrDot = NULL;
static HPEN    g_hPenBorder = NULL;
static HPEN    g_hPenCross = NULL;

static HANDLE  g_hKbdDev = INVALID_HANDLE_VALUE;
static BRAIN_KBD_STATS g_kbdStats;
static BOOL    g_kbdStatsValid = FALSE;

static BOOL    g_touchDown = FALSE;
static int     g_touchX = 0;
static int     g_touchY = 0;
static DWORD   g_tapCount = 0;
static POINT   g_trail[MAX_TRAIL_PTS];
static int     g_trailCount = 0;

static DWORD   g_lastVk = 0;
static WCHAR   g_lastCh = 0;
static WCHAR   g_actionMsg[96] = L"Ready. Type in box or tap touch pad.";

/* Pad rectangle in client coordinates */
static const RECT g_padRect = { 508, 128, 720, 340 };

/* Japanese UTF-16 strings (pure ASCII escapes):
 * "Nihongo hyoji test: Kanji / Hiragana / Katakana [PW-SH1 M5]" */
static const WCHAR g_jpBanner[] =
    L"\x65E5\x672C\x8A9E\x8868\x793A\x30C6\x30B9\x30C8: "
    L"\x6F22\x5B57\x30FB\x3072\x3089\x304C\x306A\x30FB\x30AB\x30BF\x30AB\x30CA [PW-SH1 M5]";

/* "Type here to test IME conversion: " (Japanese prompt) */
static const WCHAR g_jpPrompt[] =
    L"\x3053\x3053\x306B\x5165\x529B\x3057\x3066IME\x5909\x63DB\x3092\x78BA\x8A8D: ";

static void CopyWStr(WCHAR *dst, const WCHAR *src, size_t cap)
{
    if (cap == 0)
    {
        return;
    }
    wcsncpy(dst, src, cap - 1);
    dst[cap - 1] = L'\0';
}

static BOOL PollKbdStats(void)
{
    DWORD cbRet = 0;
    BRAIN_KBD_STATS newStats;
    BOOL changed = FALSE;

    if (g_hKbdDev == INVALID_HANDLE_VALUE)
    {
        g_hKbdDev = CreateFileW(L"BKB1:", GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                NULL, OPEN_EXISTING, 0, NULL);
    }

    if (g_hKbdDev != INVALID_HANDLE_VALUE)
    {
        if (DeviceIoControl(g_hKbdDev, IOCTL_BRAIN_KBD_GET_STATS,
                            NULL, 0,
                            &newStats, sizeof(newStats),
                            &cbRet, NULL) &&
            cbRet >= sizeof(newStats))
        {
            if (!g_kbdStatsValid || memcmp(&newStats, &g_kbdStats, sizeof(newStats)) != 0)
            {
                g_kbdStats = newStats;
                g_kbdStatsValid = TRUE;
                changed = TRUE;
            }
            return changed;
        }
        CloseHandle(g_hKbdDev);
        g_hKbdDev = INVALID_HANDLE_VALUE;
    }

    if (g_kbdStatsValid)
    {
        g_kbdStatsValid = FALSE;
        changed = TRUE;
    }
    return changed;
}

static void RunTouchCalibration(HWND hwnd)
{
    HMODULE hCore = LoadLibraryW(L"coredll.dll");
    PFN_TOUCH_CALIBRATE pfnCal = NULL;

    if (hCore != NULL)
    {
        pfnCal = (PFN_TOUCH_CALIBRATE)GetProcAddressW(hCore, L"TouchCalibrate");
    }

    if (pfnCal != NULL)
    {
        if (pfnCal())
        {
            HKEY hKey = NULL;
            WCHAR calBuf[80];
            DWORD cb = sizeof(calBuf);
            DWORD type = 0;

            calBuf[0] = L'\0';
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\TOUCH", 0, 0, &hKey) == ERROR_SUCCESS)
            {
                if (RegQueryValueExW(hKey, L"CalibrationData", NULL, &type, (LPBYTE)calBuf, &cb) != ERROR_SUCCESS ||
                    type != REG_SZ)
                {
                    calBuf[0] = L'\0';
                }
                calBuf[79] = L'\0';
                RegCloseKey(hKey);
            }
            if (calBuf[0] != L'\0')
            {
                wsprintfW(g_actionMsg, L"Cal OK: %s", calBuf);
            }
            else
            {
                CopyWStr(g_actionMsg, L"TouchCalibrate() OK", 96);
            }
        }
        else
        {
            CopyWStr(g_actionMsg, L"TouchCalibrate() returned FALSE", 96);
        }
    }
    else
    {
        CopyWStr(g_actionMsg, L"TouchCalibrate API not available in image", 96);
    }

    if (hCore != NULL)
    {
        FreeLibrary(hCore);
    }
    InvalidateRect(hwnd, NULL, TRUE);
}

static void LaunchWordPad(HWND hwnd)
{
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));

    if (CreateProcessW(L"\\Windows\\pword.exe", NULL, NULL, NULL,
                       FALSE, 0, NULL, NULL, NULL, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CopyWStr(g_actionMsg, L"Launched \\Windows\\pword.exe", 96);
    }
    else
    {
        wsprintfW(g_actionMsg, L"Failed to launch pword.exe (err=%lu)", GetLastError());
    }
    InvalidateRect(hwnd, NULL, FALSE);
}

static BOOL RecordTouchPoint(int x, int y, RECT *pDirtyDot)
{
    g_touchX = x;
    g_touchY = y;
    if (x >= g_padRect.left + 2 && x <= g_padRect.right - 2 &&
        y >= g_padRect.top + 2 && y <= g_padRect.bottom - 2)
    {
        if (g_trailCount > 0 &&
            g_trail[g_trailCount - 1].x == x &&
            g_trail[g_trailCount - 1].y == y)
        {
            return FALSE;
        }
        if (g_trailCount < MAX_TRAIL_PTS)
        {
            g_trail[g_trailCount].x = x;
            g_trail[g_trailCount].y = y;
            g_trailCount++;
        }
        else
        {
            memmove(&g_trail[0], &g_trail[1], sizeof(POINT) * (MAX_TRAIL_PTS - 1));
            g_trail[MAX_TRAIL_PTS - 1].x = x;
            g_trail[MAX_TRAIL_PTS - 1].y = y;
        }
        if (pDirtyDot != NULL)
        {
            pDirtyDot->left   = x - 4;
            pDirtyDot->top    = y - 4;
            pDirtyDot->right  = x + 5;
            pDirtyDot->bottom = y + 5;
        }
        return TRUE;
    }
    return FALSE;
}

static void InvalidateTelemetry(HWND hwnd)
{
    RECT rcInfo;
    rcInfo.left = 0;
    rcInfo.top = 32;
    rcInfo.right = 740;
    rcInfo.bottom = 122;
    InvalidateRect(hwnd, &rcInfo, FALSE);
}

static void PaintWindow(HWND hwnd, HDC hdc, const RECT *prcPaint)
{
    RECT rcClient, rcHdr, rc, rcInfo;
    HFONT hOldFont;
    HPEN hOldPen;
    WCHAR line[160];
    int i;

    GetClientRect(hwnd, &rcClient);
    FillRect(hdc, prcPaint, g_hBrBg);

    rcHdr.left = 0;
    rcHdr.top = 0;
    rcHdr.right = rcClient.right;
    rcHdr.bottom = 32;
    SetBkMode(hdc, TRANSPARENT);
    hOldFont = (HFONT)SelectObject(hdc, g_hFontUi);

    if (prcPaint->top < rcHdr.bottom)
    {
        FillRect(hdc, &rcHdr, g_hBrHdr);
        SetTextColor(hdc, RGB(255, 255, 255));
        rc.left = 10; rc.top = 6; rc.right = rcClient.right - 10; rc.bottom = 30;
        DrawTextW(hdc, g_jpBanner, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    rcInfo.left = 0; rcInfo.top = 32; rcInfo.right = rcClient.right; rcInfo.bottom = 122;
    if (prcPaint->top < rcInfo.bottom && prcPaint->bottom > rcInfo.top)
    {
        SelectObject(hdc, g_hFontMono);
        SetTextColor(hdc, RGB(15, 30, 50));

        if (g_kbdStatsValid)
        {
            wsprintfW(line,
                      L"BKB1: ready=%lu i2c=%lu irqOk=%lu irqs=%lu keys=%lu sw=%lu err=%lu sym=%u raw=0x%02X vk=0x%02X",
                      g_kbdStats.ready, g_kbdStats.i2cOpenOk, g_kbdStats.irqBoundOk,
                      g_kbdStats.irqCount, g_kbdStats.keyEvents, g_kbdStats.switchEvents,
                      g_kbdStats.i2cErrors, (unsigned int)g_kbdStats.symbolHeld,
                      (unsigned int)g_kbdStats.lastRawByte, (unsigned int)g_kbdStats.lastVk);
        }
        else
        {
            CopyWStr(line, L"BKB1: not opened (driver not loaded or I2C2 unavailable)", 160);
        }
        ExtTextOutW(hdc, 10, 38, 0, NULL, line, lstrlenW(line), NULL);

        wsprintfW(line,
                  L"TOUCH: down=%d x=%d y=%d taps=%lu | WIN KEY: vk=0x%02lX ch=0x%04X",
                  g_touchDown ? 1 : 0, g_touchX, g_touchY, g_tapCount,
                  g_lastVk, (unsigned int)g_lastCh);
        ExtTextOutW(hdc, 10, 56, 0, NULL, line, lstrlenW(line), NULL);

        SetTextColor(hdc, RGB(40, 70, 110));
        ExtTextOutW(hdc, 10, 74, 0, NULL, g_actionMsg, lstrlenW(g_actionMsg), NULL);

        SelectObject(hdc, g_hFontUi);
        SetTextColor(hdc, RGB(60, 60, 70));
        CopyWStr(line, L"Memo/Sym+Fn: IME | HOME: Start | Ctrl+K: Calibrate | Ctrl+W: WordPad | Ctrl+L: Clear", 160);
        ExtTextOutW(hdc, 10, 96, 0, NULL, line, lstrlenW(line), NULL);
    }

    if (prcPaint->left < g_padRect.right && prcPaint->right > g_padRect.left &&
        prcPaint->top < g_padRect.bottom && prcPaint->bottom > g_padRect.top)
    {
        FillRect(hdc, &g_padRect, g_hBrWhite);

        hOldPen = (HPEN)SelectObject(hdc, g_hPenBorder);
        Rectangle(hdc, g_padRect.left, g_padRect.top, g_padRect.right, g_padRect.bottom);
        SelectObject(hdc, g_hPenCross);
        MoveToEx(hdc, (g_padRect.left + g_padRect.right) / 2, g_padRect.top + 1, NULL);
        LineTo(hdc, (g_padRect.left + g_padRect.right) / 2, g_padRect.bottom - 1);
        MoveToEx(hdc, g_padRect.left + 1, (g_padRect.top + g_padRect.bottom) / 2, NULL);
        LineTo(hdc, g_padRect.right - 1, (g_padRect.top + g_padRect.bottom) / 2);
        SelectObject(hdc, hOldPen);

        if (g_trailCount > 0)
        {
            for (i = 0; i < g_trailCount; ++i)
            {
                RECT dot;
                dot.left = g_trail[i].x - 2;
                dot.top = g_trail[i].y - 2;
                dot.right = g_trail[i].x + 3;
                dot.bottom = g_trail[i].y + 3;
                FillRect(hdc, &dot, g_hBrDot);
            }
        }
    }

    SelectObject(hdc, hOldFont);
}

static LRESULT CALLBACK EditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_KEYDOWN)
    {
        g_lastVk = (DWORD)wParam;
        if (g_hMainWnd != NULL)
        {
            InvalidateTelemetry(g_hMainWnd);
        }
    }
    else if (msg == WM_CHAR)
    {
        g_lastCh = (WCHAR)wParam;
        if (g_hMainWnd != NULL)
        {
            InvalidateTelemetry(g_hMainWnd);
        }
    }
    if (g_pfnOrigEditProc != NULL)
    {
        return CallWindowProcW(g_pfnOrigEditProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_CREATE:
        {
            LOGFONTW lf;

            memset(&lf, 0, sizeof(lf));
            lf.lfHeight = -15;
            lf.lfWeight = FW_NORMAL;
            lf.lfCharSet = SHIFTJIS_CHARSET;
            CopyWStr(lf.lfFaceName, L"MS UI Gothic", LF_FACESIZE);
            g_hFontUi = CreateFontIndirectW(&lf);

            memset(&lf, 0, sizeof(lf));
            lf.lfHeight = -13;
            lf.lfWeight = FW_NORMAL;
            lf.lfCharSet = SHIFTJIS_CHARSET;
            CopyWStr(lf.lfFaceName, L"MS Gothic", LF_FACESIZE);
            g_hFontMono = CreateFontIndirectW(&lf);

            g_hBrBg      = CreateSolidBrush(RGB(240, 244, 248));
            g_hBrHdr     = CreateSolidBrush(RGB(20, 68, 128));
            g_hBrWhite   = CreateSolidBrush(RGB(255, 255, 255));
            g_hBrDot     = CreateSolidBrush(RGB(210, 40, 40));
            g_hPenBorder = CreatePen(PS_SOLID, 1, RGB(60, 90, 130));
            g_hPenCross  = CreatePen(PS_SOLID, 1, RGB(210, 220, 230));

            g_hMainWnd = hwnd;
            g_hEdit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", g_jpPrompt,
                WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL,
                10, 128, 486, 212,
                hwnd, (HMENU)ID_EDIT_INPUT, NULL, NULL);
            if (g_hEdit != NULL)
            {
                if (g_hFontUi != NULL)
                {
                    SendMessageW(g_hEdit, WM_SETFONT, (WPARAM)g_hFontUi, TRUE);
                }
                g_pfnOrigEditProc = (WNDPROC)SetWindowLongW(g_hEdit, GWL_WNDPROC, (LONG)EditSubclassProc);
            }

            CreateWindowW(L"BUTTON", L"Calibrate Touch",
                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          10, 350, 150, 30,
                          hwnd, (HMENU)ID_BTN_CALIBRATE, NULL, NULL);
            CreateWindowW(L"BUTTON", L"Launch WordPad",
                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          170, 350, 150, 30,
                          hwnd, (HMENU)ID_BTN_WORDPAD, NULL, NULL);
            CreateWindowW(L"BUTTON", L"Clear Edit & Pad",
                          WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                          330, 350, 150, 30,
                          hwnd, (HMENU)ID_BTN_CLEAR, NULL, NULL);

            PollKbdStats();
            SetTimer(hwnd, ID_TIMER_POLL, 500, NULL);
            if (g_hEdit != NULL)
            {
                SetFocus(g_hEdit);
                SendMessageW(g_hEdit, EM_SETSEL, (WPARAM)lstrlenW(g_jpPrompt), (LPARAM)lstrlenW(g_jpPrompt));
            }
        }
        return 0;

    case WM_TIMER:
        if (wParam == ID_TIMER_POLL)
        {
            if (PollKbdStats())
            {
                InvalidateTelemetry(hwnd);
            }
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam))
        {
        case ID_BTN_CALIBRATE:
            RunTouchCalibration(hwnd);
            break;
        case ID_BTN_WORDPAD:
            LaunchWordPad(hwnd);
            break;
        case ID_BTN_CLEAR:
            if (g_hEdit != NULL)
            {
                SetWindowTextW(g_hEdit, L"");
                SetFocus(g_hEdit);
            }
            g_trailCount = 0;
            CopyWStr(g_actionMsg, L"Cleared edit box and touch trail.", 96);
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        default:
            break;
        }
        return 0;

    case WM_LBUTTONDOWN:
        {
            RECT rcDot;
            g_touchDown = TRUE;
            g_tapCount++;
            SetCapture(hwnd);
            if (RecordTouchPoint((int)(short)LOWORD(lParam), (int)(short)HIWORD(lParam), &rcDot))
            {
                InvalidateRect(hwnd, &rcDot, FALSE);
            }
            InvalidateTelemetry(hwnd);
        }
        return 0;

    case WM_MOUSEMOVE:
        if (g_touchDown)
        {
            RECT rcDot;
            if (RecordTouchPoint((int)(short)LOWORD(lParam), (int)(short)HIWORD(lParam), &rcDot))
            {
                InvalidateRect(hwnd, &rcDot, FALSE);
            }
        }
        return 0;

    case WM_LBUTTONUP:
        if (g_touchDown)
        {
            RECT rcDot;
            g_touchDown = FALSE;
            ReleaseCapture();
            if (RecordTouchPoint((int)(short)LOWORD(lParam), (int)(short)HIWORD(lParam), &rcDot))
            {
                InvalidateRect(hwnd, &rcDot, FALSE);
            }
            InvalidateTelemetry(hwnd);
        }
        return 0;

    case WM_KEYDOWN:
        g_lastVk = (DWORD)wParam;
        InvalidateTelemetry(hwnd);
        return 0;

    case WM_CHAR:
        g_lastCh = (WCHAR)wParam;
        InvalidateTelemetry(hwnd);
        return 0;

    case WM_PAINT:
        {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            if (hdc != NULL)
            {
                PaintWindow(hwnd, hdc, &ps.rcPaint);
            }
            EndPaint(hwnd, &ps);
        }
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER_POLL);
        if (g_hKbdDev != INVALID_HANDLE_VALUE)
        {
            CloseHandle(g_hKbdDev);
            g_hKbdDev = INVALID_HANDLE_VALUE;
        }
        if (g_hFontUi != NULL)    { DeleteObject(g_hFontUi);    g_hFontUi = NULL; }
        if (g_hFontMono != NULL)  { DeleteObject(g_hFontMono);  g_hFontMono = NULL; }
        if (g_hBrBg != NULL)      { DeleteObject(g_hBrBg);      g_hBrBg = NULL; }
        if (g_hBrHdr != NULL)     { DeleteObject(g_hBrHdr);     g_hBrHdr = NULL; }
        if (g_hBrWhite != NULL)   { DeleteObject(g_hBrWhite);   g_hBrWhite = NULL; }
        if (g_hBrDot != NULL)     { DeleteObject(g_hBrDot);     g_hBrDot = NULL; }
        if (g_hPenBorder != NULL) { DeleteObject(g_hPenBorder); g_hPenBorder = NULL; }
        if (g_hPenCross != NULL)  { DeleteObject(g_hPenCross);  g_hPenCross = NULL; }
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

    /* Signal HKLM\Init immediately so boot sequence continues cleanly */
    if (lpCmdLine != NULL && lpCmdLine[0] != L'\0')
    {
        SignalStarted((DWORD)_wtol(lpCmdLine));
    }

    memset(&wc, 0, sizeof(wc));
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"BrainM5InputTestWnd";

    if (!RegisterClassW(&wc))
    {
        return 1;
    }

    hwnd = CreateWindowW(
        L"BrainM5InputTestWnd",
        L"BRAINMX28 M5 Input & Japanese IME Verifier",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE | WS_CLIPCHILDREN,
        30, 14, 740, 418,
        NULL, NULL, hInst, NULL);
    if (hwnd == NULL)
    {
        return 2;
    }

    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    while (GetMessageW(&msg, NULL, 0, 0) > 0)
    {
        if (msg.message == WM_KEYDOWN && (GetKeyState(VK_CONTROL) & 0x8000) != 0)
        {
            if (msg.wParam == 'K')
            {
                SendMessageW(hwnd, WM_COMMAND, ID_BTN_CALIBRATE, 0);
                continue;
            }
            if (msg.wParam == 'W')
            {
                SendMessageW(hwnd, WM_COMMAND, ID_BTN_WORDPAD, 0);
                continue;
            }
            if (msg.wParam == 'L')
            {
                SendMessageW(hwnd, WM_COMMAND, ID_BTN_CLEAR, 0);
                continue;
            }
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    return (int)msg.wParam;
}
