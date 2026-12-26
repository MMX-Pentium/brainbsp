/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * M4 GUI verification window launched over the CE 6.0 Standard Shell desktop.
 * Displays true RGB/White/Black color bars, screen metrics, and a live 500 ms
 * counter + moving bar to prove continuous GWES/GPE 8080-MPU redraws without
 * requiring keyboard or touch input yet.
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4201 4204 4214)
#include <windows.h>
#pragma warning(pop)

#define TIMER_ID_HEARTBEAT  1U
#define TIMER_PERIOD_MS     500U

static DWORD s_tickCount = 0;

static VOID FillSolid(HDC hdc, int l, int t, int r, int b, COLORREF col)
{
    RECT rc;
    HBRUSH hbr = CreateSolidBrush(col);
    if (hbr != NULL)
    {
        rc.left = l;
        rc.top = t;
        rc.right = r;
        rc.bottom = b;
        FillRect(hdc, &rc, hbr);
        DeleteObject(hbr);
    }
}

static LRESULT CALLBACK M4WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
    case WM_CREATE:
        SetTimer(hwnd, TIMER_ID_HEARTBEAT, TIMER_PERIOD_MS, NULL);
        return 0;

    case WM_TIMER:
        if (wParam == TIMER_ID_HEARTBEAT)
        {
            s_tickCount++;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        WCHAR buf[128];
        int w, barW, pos;

        GetClientRect(hwnd, &rc);
        w = rc.right - rc.left;
        FillSolid(hdc, rc.left, rc.top, rc.right, rc.bottom, RGB(24, 30, 40));

        /* Color verification swatches (R, G, B, White, Black) */
        barW = (w - 24) / 5;
        FillSolid(hdc, 12 + barW * 0, 12, 12 + barW * 1 - 4, 60, RGB(255, 0, 0));
        FillSolid(hdc, 12 + barW * 1, 12, 12 + barW * 2 - 4, 60, RGB(0, 255, 0));
        FillSolid(hdc, 12 + barW * 2, 12, 12 + barW * 3 - 4, 60, RGB(0, 0, 255));
        FillSolid(hdc, 12 + barW * 3, 12, 12 + barW * 4 - 4, 60, RGB(255, 255, 255));
        FillSolid(hdc, 12 + barW * 4, 12, 12 + barW * 5 - 4, 60, RGB(0, 0, 0));

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(230, 240, 255));

        wsprintf(buf, L"BRAINMX28 M4 GWES+GPE Display Test  [%dx%d]",
                 GetSystemMetrics(SM_CXSCREEN),
                 GetSystemMetrics(SM_CYSCREEN));
        ExtTextOut(hdc, 12, 74, 0, NULL, buf, lstrlen(buf), NULL);

        wsprintf(buf, L"Swatches: RED | GREEN | BLUE | WHITE | BLACK");
        ExtTextOut(hdc, 12, 98, 0, NULL, buf, lstrlen(buf), NULL);

        wsprintf(buf, L"Live Redraw #%lu   GetTickCount=%lu ms",
                 s_tickCount, GetTickCount());
        ExtTextOut(hdc, 12, 124, 0, NULL, buf, lstrlen(buf), NULL);

        /* Moving bar proving continuous non-tearing 8080-MPU redraw */
        if (w > 84)
        {
            FillSolid(hdc, 12, 154, w - 12, 178, RGB(48, 56, 70));
            pos = (int)((s_tickCount * 24U) % (UINT32)(w - 84));
            FillSolid(hdc, 12 + pos, 156, 12 + pos + 60, 176, RGB(0, 220, 140));
        }

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_ID_HEARTBEAT);
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProc(hwnd, msg, wParam, lParam);
    }
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPTSTR lpCmdLine, int nCmdShow)
{
    WNDCLASS wc;
    HWND hwnd;
    MSG msg;

    UNREFERENCED_PARAMETER(hPrev);

    if (lpCmdLine != NULL && lpCmdLine[0] != L'\0')
    {
        SignalStarted((DWORD)_wtol(lpCmdLine));
    }

    /* Wait briefly for explorer.exe desktop shell to finish initial paint */
    Sleep(500);

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc   = M4WndProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = L"BrainM4DispTest";
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    if (!RegisterClass(&wc))
    {
        return 1;
    }

    hwnd = CreateWindow(
        L"BrainM4DispTest",
        L"BRAINMX28 M4 Display Verification",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        180, 90, 460, 230,
        NULL, NULL, hInst, NULL);
    if (hwnd == NULL)
    {
        return 2;
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    while (GetMessage(&msg, NULL, 0, 0))
    {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return 0;
}
