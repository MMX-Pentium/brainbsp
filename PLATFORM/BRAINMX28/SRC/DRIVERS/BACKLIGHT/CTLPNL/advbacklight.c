/*
 * MIT License - SHARP Brain CE 6.0 BSP (BRAINMX28)
 *
 * Clean-room Control Panel Advanced Backlight dialog (AdvBacklight.dll).
 * Exports BacklightAdvApplet(HWND hParent) invoked by CE 6.0 Display CPL.
 * Pure Win32 controls (no resource DLL dependency; works in all locales).
 */

#pragma warning(push)
#pragma warning(disable: 4100 4115 4127 4201 4204 4214)
#include <windows.h>
#pragma warning(pop)

#define BKL_REG_PATH            L"ControlPanel\\Backlight"
#define BKL_CHANGE_EVENT_NAME   L"BackLightChangeEvent"

#define IDC_LBL_BATT            101
#define IDC_BTN_BATT_MINUS      102
#define IDC_BTN_BATT_PLUS       103
#define IDC_LBL_AC              104
#define IDC_BTN_AC_MINUS        105
#define IDC_BTN_AC_PLUS         106
#define IDC_BTN_PRESET_25       107
#define IDC_BTN_PRESET_50       108
#define IDC_BTN_PRESET_75       109
#define IDC_BTN_PRESET_100      110
#define IDC_BTN_OK              111
#define IDC_BTN_CANCEL          112

#define BKL_MIN_LEVEL           25U
#define BKL_MAX_LEVEL           255U
#define BKL_STEP                25U

typedef struct _BKL_DLG_STATE {
    DWORD origBatt;
    DWORD origAc;
    DWORD curBatt;
    DWORD curAc;
    BOOL  accepted;
    BOOL  done;
    HWND  hLblBatt;
    HWND  hLblAc;
} BKL_DLG_STATE;

static HINSTANCE s_hInst = NULL;

static VOID LoadLevels(DWORD *pBatt, DWORD *pAc)
{
    HKEY hKey = NULL;
    DWORD val = 0, cb = sizeof(DWORD), type = 0;

    *pBatt = 200U;
    *pAc   = 200U;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, BKL_REG_PATH, 0, 0, &hKey) != ERROR_SUCCESS)
    {
        return;
    }
    cb = sizeof(DWORD);
    if (RegQueryValueExW(hKey, L"BattBacklightLevel", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD)
    {
        if (val < BKL_MIN_LEVEL) val = BKL_MIN_LEVEL;
        if (val > BKL_MAX_LEVEL) val = BKL_MAX_LEVEL;
        *pBatt = val;
    }
    cb = sizeof(DWORD);
    if (RegQueryValueExW(hKey, L"ACBacklightLevel", NULL, &type, (LPBYTE)&val, &cb) == ERROR_SUCCESS &&
        type == REG_DWORD)
    {
        if (val < BKL_MIN_LEVEL) val = BKL_MIN_LEVEL;
        if (val > BKL_MAX_LEVEL) val = BKL_MAX_LEVEL;
        *pAc = val;
    }
    RegCloseKey(hKey);
}

static VOID SaveAndNotifyLevels(DWORD batt, DWORD ac)
{
    HKEY hKey = NULL;
    DWORD disp = 0;
    HANDLE hEv;

    if (RegCreateKeyExW(HKEY_CURRENT_USER, BKL_REG_PATH, 0, NULL, 0, 0, NULL, &hKey, &disp) == ERROR_SUCCESS)
    {
        RegSetValueExW(hKey, L"BattBacklightLevel", 0, REG_DWORD, (const BYTE *)&batt, sizeof(DWORD));
        RegSetValueExW(hKey, L"ACBacklightLevel", 0, REG_DWORD, (const BYTE *)&ac, sizeof(DWORD));
        RegFlushKey(hKey);
        RegCloseKey(hKey);
    }

    hEv = CreateEventW(NULL, FALSE, FALSE, BKL_CHANGE_EVENT_NAME);
    if (hEv != NULL)
    {
        SetEvent(hEv);
        CloseHandle(hEv);
    }
}

static VOID UpdateLabels(BKL_DLG_STATE *st)
{
    WCHAR buf[64];
    DWORD pctBatt = (st->curBatt * 100U) / BKL_MAX_LEVEL;
    DWORD pctAc   = (st->curAc   * 100U) / BKL_MAX_LEVEL;

    wsprintfW(buf, L"Battery Brightness: %lu%% (%lu/255)", pctBatt, st->curBatt);
    if (st->hLblBatt != NULL) SetWindowTextW(st->hLblBatt, buf);

    wsprintfW(buf, L"External Power Brightness: %lu%% (%lu/255)", pctAc, st->curAc);
    if (st->hLblAc != NULL) SetWindowTextW(st->hLblAc, buf);
}

static LRESULT CALLBACK BklDlgWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    BKL_DLG_STATE *st = (BKL_DLG_STATE *)GetWindowLong(hwnd, GWL_USERDATA);

    switch (msg)
    {
    case WM_CREATE:
        {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam;
            st = (BKL_DLG_STATE *)cs->lpCreateParams;
            SetWindowLong(hwnd, GWL_USERDATA, (LONG)st);

            st->hLblBatt = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                         16, 16, 280, 22, hwnd, (HMENU)IDC_LBL_BATT, s_hInst, NULL);
            CreateWindowW(L"BUTTON", L" - ", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          304, 12, 48, 28, hwnd, (HMENU)IDC_BTN_BATT_MINUS, s_hInst, NULL);
            CreateWindowW(L"BUTTON", L" + ", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          360, 12, 48, 28, hwnd, (HMENU)IDC_BTN_BATT_PLUS, s_hInst, NULL);

            st->hLblAc = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE,
                                       16, 56, 280, 22, hwnd, (HMENU)IDC_LBL_AC, s_hInst, NULL);
            CreateWindowW(L"BUTTON", L" - ", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          304, 52, 48, 28, hwnd, (HMENU)IDC_BTN_AC_MINUS, s_hInst, NULL);
            CreateWindowW(L"BUTTON", L" + ", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          360, 52, 48, 28, hwnd, (HMENU)IDC_BTN_AC_PLUS, s_hInst, NULL);

            CreateWindowW(L"BUTTON", L"25%", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          16, 98, 90, 28, hwnd, (HMENU)IDC_BTN_PRESET_25, s_hInst, NULL);
            CreateWindowW(L"BUTTON", L"50%", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          116, 98, 90, 28, hwnd, (HMENU)IDC_BTN_PRESET_50, s_hInst, NULL);
            CreateWindowW(L"BUTTON", L"75%", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          216, 98, 90, 28, hwnd, (HMENU)IDC_BTN_PRESET_75, s_hInst, NULL);
            CreateWindowW(L"BUTTON", L"100%", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          316, 98, 92, 28, hwnd, (HMENU)IDC_BTN_PRESET_100, s_hInst, NULL);

            CreateWindowW(L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                          216, 144, 90, 30, hwnd, (HMENU)IDC_BTN_OK, s_hInst, NULL);
            CreateWindowW(L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                          316, 144, 92, 30, hwnd, (HMENU)IDC_BTN_CANCEL, s_hInst, NULL);

            UpdateLabels(st);
            return 0;
        }

    case WM_COMMAND:
        if (st == NULL) break;
        switch (LOWORD(wParam))
        {
        case IDC_BTN_BATT_MINUS:
            st->curBatt = (st->curBatt > (BKL_MIN_LEVEL + BKL_STEP)) ? (st->curBatt - BKL_STEP) : BKL_MIN_LEVEL;
            UpdateLabels(st);
            SaveAndNotifyLevels(st->curBatt, st->curAc);
            return 0;

        case IDC_BTN_BATT_PLUS:
            st->curBatt = (st->curBatt + BKL_STEP < BKL_MAX_LEVEL) ? (st->curBatt + BKL_STEP) : BKL_MAX_LEVEL;
            UpdateLabels(st);
            SaveAndNotifyLevels(st->curBatt, st->curAc);
            return 0;

        case IDC_BTN_AC_MINUS:
            st->curAc = (st->curAc > (BKL_MIN_LEVEL + BKL_STEP)) ? (st->curAc - BKL_STEP) : BKL_MIN_LEVEL;
            UpdateLabels(st);
            SaveAndNotifyLevels(st->curBatt, st->curAc);
            return 0;

        case IDC_BTN_AC_PLUS:
            st->curAc = (st->curAc + BKL_STEP < BKL_MAX_LEVEL) ? (st->curAc + BKL_STEP) : BKL_MAX_LEVEL;
            UpdateLabels(st);
            SaveAndNotifyLevels(st->curBatt, st->curAc);
            return 0;

        case IDC_BTN_PRESET_25:
            st->curBatt = 64U; st->curAc = 64U;
            UpdateLabels(st);
            SaveAndNotifyLevels(st->curBatt, st->curAc);
            return 0;

        case IDC_BTN_PRESET_50:
            st->curBatt = 128U; st->curAc = 128U;
            UpdateLabels(st);
            SaveAndNotifyLevels(st->curBatt, st->curAc);
            return 0;

        case IDC_BTN_PRESET_75:
            st->curBatt = 192U; st->curAc = 192U;
            UpdateLabels(st);
            SaveAndNotifyLevels(st->curBatt, st->curAc);
            return 0;

        case IDC_BTN_PRESET_100:
            st->curBatt = 255U; st->curAc = 255U;
            UpdateLabels(st);
            SaveAndNotifyLevels(st->curBatt, st->curAc);
            return 0;

        case IDC_BTN_OK:
        case IDOK:
            st->accepted = TRUE;
            st->done = TRUE;
            DestroyWindow(hwnd);
            return 0;

        case IDC_BTN_CANCEL:
        case IDCANCEL:
            st->accepted = FALSE;
            st->done = TRUE;
            SaveAndNotifyLevels(st->origBatt, st->origAc);
            DestroyWindow(hwnd);
            return 0;

        default:
            break;
        }
        break;

    case WM_CLOSE:
        if (st != NULL)
        {
            st->accepted = FALSE;
            st->done = TRUE;
            SaveAndNotifyLevels(st->origBatt, st->origAc);
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        if (st != NULL)
        {
            st->done = TRUE;
        }
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

BOOL BacklightAdvApplet(HWND hParent)
{
    WNDCLASSW wc;
    BKL_DLG_STATE st;
    HWND hwnd;
    MSG msg;
    int gm;
    const WCHAR *clsName = L"BrainAdvBacklightDlg";

    memset(&st, 0, sizeof(st));
    LoadLevels(&st.origBatt, &st.origAc);
    st.curBatt = st.origBatt;
    st.curAc   = st.origAc;

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc   = BklDlgWndProc;
    wc.hInstance     = s_hInst;
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = clsName;
    RegisterClassW(&wc);

    if (hParent != NULL)
    {
        EnableWindow(hParent, FALSE);
    }

    hwnd = CreateWindowExW(WS_EX_TOPMOST, clsName, L"PW-SH1 Backlight Brightness",
                           WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                           185, 130, 430, 215, hParent, NULL, s_hInst, &st);
    if (hwnd != NULL)
    {
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
        while (!st.done)
        {
            gm = GetMessageW(&msg, NULL, 0, 0);
            if (gm <= 0)
            {
                if (gm == 0)
                {
                    PostQuitMessage((int)msg.wParam);
                }
                break;
            }
            if (!IsDialogMessageW(hwnd, &msg))
            {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }

    if (hParent != NULL)
    {
        EnableWindow(hParent, TRUE);
        SetForegroundWindow(hParent);
    }

    UnregisterClassW(clsName, s_hInst);
    return st.accepted;
}

BOOL WINAPI DllMain(HANDLE hInst, DWORD dwReason, LPVOID lpReserved)
{
    UNREFERENCED_PARAMETER(lpReserved);
    if (dwReason == DLL_PROCESS_ATTACH)
    {
        s_hInst = (HINSTANCE)hInst;
        DisableThreadLibraryCalls((HMODULE)hInst);
    }
    return TRUE;
}
