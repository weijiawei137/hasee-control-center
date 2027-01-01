// control_center.cpp - 控制中心（Win32 原生，面向神舟 K610D / 广达 TWS 平台）
// 数据来源：EC 端口（ClevoEcInfo.dll InitIo + 0x62/0x66 + 双读验证）与系统 API。
// 功能：实时温度/占空比/电池/内存/运行时间、三种风扇策略、温控曲线编辑、系统信息、托盘常驻。
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <wchar.h>
#include "ec.h"

// ---------------- 常量 ----------------
#define APP_TITLE L"控制中心"
#define WND_CLASS L"ControlCenterWnd"
#define INFO_CLASS L"ControlCenterInfo"
#define WM_TRAYICON (WM_APP + 1)

#define CLIENT_W 640
#define CLIENT_H 700

enum {
    IDC_ED_DUTY = 200,              // 200..219: 两行 × 10 列
    IDC_ED_HYST = 301,
    IDC_ED_INTERVAL = 302,
    IDM_TRAY_SHOW = 601, IDM_TRAY_AUTO, IDM_TRAY_CURVE, IDM_TRAY_FULL, IDM_TRAY_EXIT
};

static const int TEMPS[10] = { 45, 50, 55, 60, 65, 70, 75, 80, 85, 90 };
static const int DEF_DUTY[10] = { 18, 18, 18, 25, 30, 35, 55, 70, 80, 95 };

static const COLORREF C_BG      = RGB(0xF3, 0xF5, 0xF9);
static const COLORREF C_CARD    = RGB(0xFF, 0xFF, 0xFF);
static const COLORREF C_LINE    = RGB(0xE2, 0xE6, 0xEE);
static const COLORREF C_TEXT    = RGB(0x1B, 0x22, 0x33);
static const COLORREF C_SUB     = RGB(0x7B, 0x84, 0x98);
static const COLORREF C_ACCENT  = RGB(0x2F, 0x6B, 0xFF);
static const COLORREF C_ACC_SOFT= RGB(0xE9, 0xEF, 0xFF);
static const COLORREF C_BAD     = RGB(0xE0, 0x3E, 0x45);
static const COLORREF C_OK      = RGB(0x18, 0xA0, 0x6B);
static const COLORREF C_TRACK   = RGB(0xE9, 0xED, 0xF4);
static const COLORREF C_NONE    = (COLORREF)-1;

struct Config {
    int mode;          // 0 原厂自动, 1 温控曲线, 2 满转
    int linear;        // 线性插值
    int hyst;          // 过渡温度
    int interval;      // 刷新间隔（秒）
    int duty[2][10];   // 每个温度点占空比 %
    int forceControl;
};

// ---------------- 全局 ----------------
static HINSTANCE g_hInst;
static HWND g_hWnd;
static UINT g_dpi = 96;
static HFONT g_fTitle, g_fH2, g_fSub, g_fSec, g_fUi, g_fSmall, g_fBig, g_fMid;
static HICON g_iconBig, g_iconSmall;
static Ec g_ec;
static Config g_cfg;
static bool g_ecOk = false, g_fanInfoOk = false, g_canControl = false, g_rpmOk = false;
static wchar_t g_ecErr[300] = { 0 };
static FanSensor g_info[2];
static int g_rpm[2] = { -1, -1 };
static int g_tempCpu = -1;
static int g_lastSent[2] = { -1, -1 };
static int g_level[2] = { 0, 0 };
static int g_eff[2] = { -1, -1 };
static bool g_takeover = false;
static DWORD g_lastSample = 0;
static bool g_sampledOnce = false;
static NOTIFYICONDATAW g_nid;
static bool g_trayAdded = false;
static wchar_t g_iniPath[MAX_PATH] = { 0 };
static RECT g_rMode[3], g_rChk, g_rSave, g_rReset, g_rInfo;

static int g_battPct = -1;
static bool g_hasBatt = false;
static int g_acLine = 0;
static DWORD g_battFlag = 0;
static ULONGLONG g_memTotal = 0, g_memAvail = 0;
static ULONGLONG g_diskFree = 0, g_diskTotal = 0;

// CPU 占用率（GetSystemTimes 两次采样差值）
static int g_cpuPct = -1;
static ULONGLONG g_prevIdle = 0, g_prevKernel = 0, g_prevUser = 0;
static bool g_prevCpuValid = false;
static DWORD g_prevCpuTick = 0;
static int ClampInt(int v, int lo, int hi);

static void UpdateCpuUsage() {
    FILETIME fi, fk, fu;
    if (!GetSystemTimes(&fi, &fk, &fu)) return;
    ULARGE_INTEGER i, k, u;
    i.HighPart = fi.dwHighDateTime; i.LowPart = fi.dwLowDateTime;
    k.HighPart = fk.dwHighDateTime; k.LowPart = fk.dwLowDateTime;
    u.HighPart = fu.dwHighDateTime; u.LowPart = fu.dwLowDateTime;
    if (g_prevCpuValid) {
        ULONGLONG di = i.QuadPart - g_prevIdle, dk = k.QuadPart - g_prevKernel, du = u.QuadPart - g_prevUser;
        ULONGLONG total = dk + du;
        if (total > 0) g_cpuPct = ClampInt((int)(100 - (di * 100 / total)), 0, 100);
    }
    g_prevIdle = i.QuadPart; g_prevKernel = k.QuadPart; g_prevUser = u.QuadPart;
    g_prevCpuValid = true;
    g_prevCpuTick = GetTickCount();
}

static HWND g_infoWnd = NULL;
static wchar_t g_infoLines[26][192];
static int g_infoCount = 0;

// ---------------- 小工具 ----------------
static int S(int v) { return MulDiv(v, (int)g_dpi, 96); }
static RECT Rc(int x, int y, int w, int h) { RECT r = { S(x), S(y), S(x + w), S(y + h) }; return r; }

static int ClampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static void Wfmt(wchar_t* buf, int n, const wchar_t* fmt, ...) {
    va_list ap; va_start(ap, fmt);
    _vsnwprintf(buf, n - 1, fmt, ap);
    buf[n - 1] = 0;
    va_end(ap);
}

static void FillR(HDC dc, RECT r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void RoundBox(HDC dc, RECT r, int rad, COLORREF fill, COLORREF border) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border == C_NONE ? fill : border);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, S(rad) * 2, S(rad) * 2);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
}

static void Txt(HDC dc, const wchar_t* s, RECT r, HFONT f, COLORREF c, UINT fl) {
    HGDIOBJ of = SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, s, -1, &r, fl);
    SelectObject(dc, of);
}

static BOOL PtIn(RECT r, LPARAM lp) {
    POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
    return PtInRect(&r, pt);
}

// ---------------- 图标（程序绘制一个小风扇） ----------------
static HICON MakeFanIcon(int size) {
    int w = size, h = size;
    BITMAPINFO bi; ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = NULL;
    HDC dc = GetDC(NULL);
    HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, dc);
    if (!color || !bits) return LoadIconW(NULL, IDI_APPLICATION);
    uint8_t* px = (uint8_t*)bits;
    const double PI = 3.14159265358979323846;
    double cx = (w - 1) / 2.0, cy = (h - 1) / 2.0, R = w / 2.0 - 0.6;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            double dx = x - cx, dy = y - cy;
            double r = sqrt(dx * dx + dy * dy) / R;
            double ang = atan2(dy, dx);
            bool inside = false; int kind = 0;
            if (r <= 0.99) {
                inside = true; kind = 1;
                if (r > 0.24 && r < 0.88) {
                    double a = ang * 4.0 - r * 3.2;
                    if (sin(a) > -0.15) kind = 2;
                }
                if (r <= 0.22) kind = 3;
            }
            uint8_t* p = px + (y * w + x) * 4;
            if (!inside) { p[0] = p[1] = p[2] = p[3] = 0; continue; }
            BYTE rr, gg, bb;
            if (kind == 1) { rr = 0x1F; gg = 0x3A; bb = 0x5F; }
            else if (kind == 2) { rr = 0xE8; gg = 0xC8; bb = 0x2A; }
            else { rr = 0xF5; gg = 0xF5; bb = 0xF5; }
            p[0] = bb; p[1] = gg; p[2] = rr; p[3] = 255;
        }
    }
    HBITMAP mask = CreateBitmap(w, h, 1, 1, NULL);
    ICONINFO ii; ZeroMemory(&ii, sizeof(ii));
    ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask;
    HICON ic = CreateIconIndirect(&ii);
    DeleteObject(color); DeleteObject(mask);
    return ic ? ic : LoadIconW(NULL, IDI_APPLICATION);
}

// ---------------- 配置 ----------------
static void DefaultConfig() {
    ZeroMemory(&g_cfg, sizeof(g_cfg));
    g_cfg.mode = 0; g_cfg.linear = 0; g_cfg.hyst = 3; g_cfg.interval = 2; g_cfg.forceControl = 0;
    for (int i = 0; i < 10; i++) { g_cfg.duty[0][i] = DEF_DUTY[i]; g_cfg.duty[1][i] = DEF_DUTY[i]; }
}

static void InitIniPath() {
    wchar_t dir[MAX_PATH] = { 0 };
    DWORD n = GetEnvironmentVariableW(L"APPDATA", dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH - 20) {
        GetModuleFileNameW(NULL, dir, MAX_PATH);
        wchar_t* s = wcsrchr(dir, L'\\'); if (s) *s = 0;
    } else {
        wcscat(dir, L"\\FanCtrl");
        CreateDirectoryW(dir, NULL);
    }
    _snwprintf(g_iniPath, MAX_PATH - 1, L"%s\\config.ini", dir);
    g_iniPath[MAX_PATH - 1] = 0;
}

static void LoadConfig() {
    DefaultConfig();
    if (!g_iniPath[0]) return;
    g_cfg.mode = ClampInt(GetPrivateProfileIntW(L"General", L"Mode", 0, g_iniPath), 0, 2);
    g_cfg.linear = ClampInt(GetPrivateProfileIntW(L"General", L"Linear", 0, g_iniPath), 0, 1);
    g_cfg.hyst = ClampInt(GetPrivateProfileIntW(L"General", L"Hyst", 3, g_iniPath), 0, 15);
    g_cfg.interval = ClampInt(GetPrivateProfileIntW(L"General", L"Interval", 2, g_iniPath), 1, 10);
    g_cfg.forceControl = ClampInt(GetPrivateProfileIntW(L"Advanced", L"ForceControl", 0, g_iniPath), 0, 1);
    const wchar_t* sec[2] = { L"CurveCPU", L"CurveGPU" };
    for (int f = 0; f < 2; f++) {
        for (int i = 0; i < 10; i++) {
            wchar_t key[8]; _snwprintf(key, 7, L"D%d", TEMPS[i]); key[7] = 0;
            g_cfg.duty[f][i] = ClampInt(GetPrivateProfileIntW(sec[f], key, DEF_DUTY[i], g_iniPath), 0, 100);
        }
    }
}

static void SaveConfig() {
    if (!g_iniPath[0]) return;
    wchar_t buf[32];
    _snwprintf(buf, 31, L"%d", g_cfg.mode);       WritePrivateProfileStringW(L"General", L"Mode", buf, g_iniPath);
    _snwprintf(buf, 31, L"%d", g_cfg.linear);     WritePrivateProfileStringW(L"General", L"Linear", buf, g_iniPath);
    _snwprintf(buf, 31, L"%d", g_cfg.hyst);       WritePrivateProfileStringW(L"General", L"Hyst", buf, g_iniPath);
    _snwprintf(buf, 31, L"%d", g_cfg.interval);   WritePrivateProfileStringW(L"General", L"Interval", buf, g_iniPath);
    const wchar_t* sec[2] = { L"CurveCPU", L"CurveGPU" };
    for (int f = 0; f < 2; f++) {
        for (int i = 0; i < 10; i++) {
            wchar_t key[8]; _snwprintf(key, 7, L"D%d", TEMPS[i]); key[7] = 0;
            _snwprintf(buf, 31, L"%d", g_cfg.duty[f][i]);
            WritePrivateProfileStringW(sec[f], key, buf, g_iniPath);
        }
    }
}

// ---------------- 曲线计算 ----------------
static int DutyAtLevel(int fan, int level) {
    if (level <= 0) return g_cfg.duty[fan][0];
    if (level >= 10) return g_cfg.duty[fan][9];
    return g_cfg.duty[fan][level - 1];
}

static int CalcStepDuty(int fan, int temp) {
    int level = 0;
    for (int k = 0; k < 10; k++) {
        if (temp >= TEMPS[k]) level = k + 1;
        else break;
    }
    if (level < g_level[fan]) {
        if (g_level[fan] > 0 && temp >= TEMPS[g_level[fan] - 1] - g_cfg.hyst) level = g_level[fan];
    }
    g_level[fan] = level;
    return DutyAtLevel(fan, level);
}

static int CalcLinearDuty(int fan, int temp) {
    if (g_eff[fan] < 0) g_eff[fan] = temp;
    if (temp > g_eff[fan]) g_eff[fan] = temp;
    if (temp + g_cfg.hyst < g_eff[fan]) g_eff[fan] = temp + g_cfg.hyst;
    int t = g_eff[fan];
    if (t <= TEMPS[0]) return g_cfg.duty[fan][0];
    if (t >= TEMPS[9]) return g_cfg.duty[fan][9];
    int idx = 0;
    for (int k = 0; k < 9; k++) { if (t >= TEMPS[k] && t < TEMPS[k + 1]) { idx = k; break; } }
    int t0 = TEMPS[idx], t1 = TEMPS[idx + 1];
    int d0 = g_cfg.duty[fan][idx], d1 = g_cfg.duty[fan][idx + 1];
    int d = d0 + (int)((double)(d1 - d0) * (t - t0) / (t1 - t0) + 0.5);
    return ClampInt(d, 0, 100);
}

static int PctToRaw(int pct) {
    if (pct <= 0) return 0;
    int raw = (pct * 255 + 50) / 100;
    if (raw < 1) raw = 1;
    if (raw > 255) raw = 255;
    return raw;
}

static void ResetCurveState() {
    for (int f = 0; f < 2; f++) { g_level[f] = 0; g_eff[f] = -1; g_lastSent[f] = -1; }
}

static void ReleaseIfTaken() {
    if (g_takeover && g_ecOk) {
        g_ec.fanSetAuto(1);
        g_ec.fanSetAuto(2);
        g_ec.fanSetAuto(3);
    }
    g_takeover = false;
    ResetCurveState();
}

// ---------------- 采样与控制 ----------------
static bool TempPlausible(int t) { return t >= 15 && t <= 115; }

static void SampleOnce() {
    if (g_ecOk) {
        uint8_t v = 0;
        if (g_ec.readByte(0x58, &v) && TempPlausible(v)) g_tempCpu = (int)v;
        else if (!TempPlausible(g_tempCpu)) g_tempCpu = -1;
        for (int f = 0; f < 2; f++) {
            FanSensor s; ZeroMemory(&s, sizeof(s));
            bool ok = g_ec.fanInfo(f + 1, &s) && s.valid;
            if (ok) g_info[f] = s; else g_info[f].valid = false;
            int rpm = -1;
            if (g_ec.fanRpm(f + 1, &rpm)) g_rpm[f] = rpm; else g_rpm[f] = -1;
        }
    }

    // 电池 / 电源
    SYSTEM_POWER_STATUS sp; ZeroMemory(&sp, sizeof(sp));
    if (GetSystemPowerStatus(&sp)) {
        g_acLine = sp.ACLineStatus;
        g_battFlag = sp.BatteryFlag;
        g_hasBatt = !(sp.BatteryFlag & 128) && sp.BatteryLifePercent <= 100;
        g_battPct = g_hasBatt ? (int)sp.BatteryLifePercent : -1;
    } else {
        g_hasBatt = false; g_battPct = -1;
    }
    // 内存
    MEMORYSTATUSEX ms; ZeroMemory(&ms, sizeof(ms)); ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) { g_memTotal = ms.ullTotalPhys; g_memAvail = ms.ullAvailPhys; }
    // 磁盘 C:
    ULARGE_INTEGER dFree, dTot;
    if (GetDiskFreeSpaceExW(L"C:\\", &dFree, &dTot, NULL)) {
        g_diskFree = dFree.QuadPart; g_diskTotal = dTot.QuadPart;
    }

    // 控制
    if (g_canControl && g_ecOk) {
        if (g_cfg.mode == 2) {
            for (int f = 0; f < 2; f++) {
                bool need = (g_lastSent[f] != 255) || (g_info[f].valid && g_info[f].dutyRaw < 250);
                if (need) { g_ec.fanSetDuty(f + 1, 255); g_lastSent[f] = 255; g_takeover = true; }
            }
        } else if (g_cfg.mode == 1) {
            for (int f = 0; f < 2; f++) {
                int temp = g_tempCpu;
                if (f == 1 && g_info[1].valid && TempPlausible(g_info[1].remoteTemp)) temp = g_info[1].remoteTemp;
                if (!TempPlausible(temp)) continue;
                int pct = g_cfg.linear ? CalcLinearDuty(f, temp) : CalcStepDuty(f, temp);
                int raw = PctToRaw(ClampInt(pct, 0, 100));
                bool need = (g_lastSent[f] != raw) || (g_info[f].valid && abs((int)g_info[f].dutyRaw - raw) > 2);
                if (need) { g_ec.fanSetDuty(f + 1, raw); g_lastSent[f] = raw; g_takeover = true; }
            }
        } else {
            if (g_takeover) ReleaseIfTaken();
        }
    }
}

static void ApplyMode(int mode, bool save) {
    if (mode < 0 || mode > 2) return;
    if (!g_canControl && mode != 0) return;
    int old = g_cfg.mode;
    if (mode == 0) {
        if (g_ecOk && (g_takeover || old != 0)) {
            g_ec.fanSetAuto(1); g_ec.fanSetAuto(2); g_ec.fanSetAuto(3);
            g_takeover = false;
        }
        ResetCurveState();
    } else if (mode != old || mode == 1) {
        ResetCurveState();
    }
    g_cfg.mode = mode;
    if (save) SaveConfig();
    SampleOnce();
    InvalidateRect(g_hWnd, NULL, FALSE);
}

// ---------------- 界面编辑读写 ----------------
static bool ReadEditsToConfig(bool showErr) {
    Config c = g_cfg;
    for (int f = 0; f < 2; f++) {
        for (int i = 0; i < 10; i++) {
            wchar_t buf[16] = { 0 };
            GetDlgItemTextW(g_hWnd, IDC_ED_DUTY + f * 10 + i, buf, 15);
            wchar_t* end = NULL;
            long v = wcstol(buf, &end, 10);
            if (buf[0] == 0 || (end && *end != 0) || v < 0 || v > 100) {
                if (showErr) {
                    wchar_t msg[160];
                    Wfmt(msg, 160, L"%s 在 %d°C 处的占空比无效，请输入 0-100 的整数。",
                         f == 0 ? L"CPU" : L"GPU", TEMPS[i]);
                    MessageBoxW(g_hWnd, msg, APP_TITLE, MB_ICONWARNING | MB_OK);
                    SetFocus(GetDlgItem(g_hWnd, IDC_ED_DUTY + f * 10 + i));
                    return false;
                }
                return false;
            }
            c.duty[f][i] = (int)v;
        }
    }
    wchar_t buf[16] = { 0 };
    GetDlgItemTextW(g_hWnd, IDC_ED_HYST, buf, 15);
    long h = wcstol(buf, NULL, 10);
    if (h < 0 || h > 15) {
        if (showErr) MessageBoxW(g_hWnd, L"过渡温度请输入 0-15 的整数。", APP_TITLE, MB_ICONWARNING);
        return false;
    }
    GetDlgItemTextW(g_hWnd, IDC_ED_INTERVAL, buf, 15);
    long iv = wcstol(buf, NULL, 10);
    if (iv < 1 || iv > 10) {
        if (showErr) MessageBoxW(g_hWnd, L"刷新间隔请输入 1-10 的整数（秒）。", APP_TITLE, MB_ICONWARNING);
        return false;
    }
    c.hyst = (int)h; c.interval = (int)iv;
    g_cfg = c;
    return true;
}

static void FillEditsFromConfig() {
    wchar_t buf[16];
    for (int f = 0; f < 2; f++)
        for (int i = 0; i < 10; i++) {
            Wfmt(buf, 16, L"%d", g_cfg.duty[f][i]);
            SetDlgItemTextW(g_hWnd, IDC_ED_DUTY + f * 10 + i, buf);
        }
    Wfmt(buf, 16, L"%d", g_cfg.hyst); SetDlgItemTextW(g_hWnd, IDC_ED_HYST, buf);
    Wfmt(buf, 16, L"%d", g_cfg.interval); SetDlgItemTextW(g_hWnd, IDC_ED_INTERVAL, buf);
}

// ---------------- 托盘 ----------------
static void AddTray() {
    if (g_trayAdded) return;
    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hWnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = g_iconSmall ? g_iconSmall : g_iconBig;
    wcscpy(g_nid.szTip, L"控制中心 · 风扇与温度");
    if (Shell_NotifyIconW(NIM_ADD, &g_nid)) g_trayAdded = true;
}

static void RemoveTray() {
    if (g_trayAdded) { Shell_NotifyIconW(NIM_DELETE, &g_nid); g_trayAdded = false; }
}

static void ShowMainWindow() {
    ShowWindow(g_hWnd, SW_SHOW);
    ShowWindow(g_hWnd, SW_RESTORE);
    SetForegroundWindow(g_hWnd);
}

static void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_TRAY_SHOW, L"显示控制中心");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (g_cfg.mode == 0 ? MF_CHECKED : 0), IDM_TRAY_AUTO, L"原厂自动");
    AppendMenuW(m, MF_STRING | (g_cfg.mode == 1 ? MF_CHECKED : 0) | (g_canControl ? 0 : MF_GRAYED), IDM_TRAY_CURVE, L"温控曲线");
    AppendMenuW(m, MF_STRING | (g_cfg.mode == 2 ? MF_CHECKED : 0) | (g_canControl ? 0 : MF_GRAYED), IDM_TRAY_FULL, L"满转 100%");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_TRAY_EXIT, L"退出（恢复原厂自动）");
    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(g_hWnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_hWnd, NULL);
    PostMessageW(g_hWnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

// ---------------- 绘制 ----------------
static void PaintCard(HDC dc, RECT r, const wchar_t* label, const wchar_t* value, COLORREF vcol, const wchar_t* sub) {
    RoundBox(dc, r, 10, C_CARD, C_LINE);
    int x = r.left + S(14), y = r.top;
    int w = (r.right - r.left) - S(28);
    RECT rl = { x, y + S(11), x + w, y + S(30) };
    Txt(dc, label, rl, g_fSmall, C_SUB, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT rv = { x, y + S(32), x + w, y + S(74) };
    Txt(dc, value, rv, g_fBig, vcol, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (sub && sub[0]) {
        RECT rs = { x, y + S(78), x + w, y + S(98) };
        Txt(dc, sub, rs, g_fSmall, C_SUB, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
}

static void PaintMidCard(HDC dc, RECT r, const wchar_t* label, const wchar_t* value, int barPct) {
    RoundBox(dc, r, 10, C_CARD, C_LINE);
    int x = r.left + S(14), y = r.top, w = (r.right - r.left) - S(28);
    RECT rl = { x, y + S(9), x + w, y + S(26) };
    Txt(dc, label, rl, g_fSmall, C_SUB, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT rv = { x, y + S(28), x + w, y + S(52) };
    Txt(dc, value, rv, g_fMid, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (barPct >= 0) {
        RECT bt = { x, y + S(58), x + w, y + S(64) };
        RoundBox(dc, bt, 3, C_TRACK, C_NONE);
        int p = ClampInt(barPct, 0, 100);
        if (p > 0) {
            RECT bf = bt;
            bf.right = bf.left + ((bt.right - bt.left) * p + 50) / 100;
            if (bf.right <= bf.left + S(4)) bf.right = bf.left + S(4);
            RoundBox(dc, bf, 3, C_ACCENT, C_NONE);
        }
    }
}

static void PaintBtn(HDC dc, RECT r, const wchar_t* text, bool primary, bool enabled) {
    if (primary && enabled) RoundBox(dc, r, 8, C_ACCENT, C_NONE);
    else RoundBox(dc, r, 8, C_CARD, C_LINE);
    COLORREF c = !enabled ? C_SUB : (primary ? RGB(255, 255, 255) : C_TEXT);
    Txt(dc, text, r, g_fUi, c, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void PaintAll(HDC dc, int W, int H) {
    RECT full = { 0, 0, W, H };
    FillR(dc, full, C_BG);

    // ---- 头部 ----
    Txt(dc, L"控制中心", Rc(22, 10, 300, 34), g_fTitle, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Txt(dc, L"战神 K610D · 广达 TWS 平台 · EC 直连", Rc(23, 46, 420, 18), g_fSmall, C_SUB,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT pill = Rc(516, 18, 104, 26);
    RoundBox(dc, pill, 13, g_ecOk ? C_ACC_SOFT : RGB(0xFD, 0xE7, 0xE8), C_NONE);
    Txt(dc, g_ecOk ? L"● EC 已连接" : L"● EC 未连接", pill, g_fSmall, g_ecOk ? C_ACCENT : C_BAD,
        DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // ---- 第一排卡片：CPU 温度 / CPU 占用 / CPU 风扇 / GPU 风扇 ----
    wchar_t v[40], s[48];
    if (g_tempCpu >= 0) Wfmt(v, 40, L"%d°C", g_tempCpu); else wcscpy(v, L"--");
    PaintCard(dc, Rc(20, 78, 141, 110), L"CPU 温度", v, g_tempCpu >= 85 ? C_BAD : C_TEXT,
              g_tempCpu >= 0 ? L"EC 0x58 · PECI" : L"传感器无读数");
    if (g_cpuPct >= 0) Wfmt(v, 40, L"%d%%", g_cpuPct); else wcscpy(v, L"--");
    PaintCard(dc, Rc(173, 78, 141, 110), L"CPU 占用", v, C_TEXT, L"全核平均");
    for (int f = 0; f < 2; f++) {
        if (g_cfg.mode == 2) wcscpy(v, L"100%");
        else if (g_cfg.mode == 1 && g_lastSent[f] >= 0) Wfmt(v, 40, L"%d%%", (g_lastSent[f] * 100 + 127) / 255);
        else if (g_cfg.mode == 1) wcscpy(v, L"--");
        else wcscpy(v, L"自动");
        bool hot = (g_cfg.mode == 2) || (g_cfg.mode == 1 && g_lastSent[f] >= 128);
        PaintCard(dc, Rc(326 + f * 153, 78, 141, 110), f == 0 ? L"CPU 风扇" : L"GPU 风扇", v,
                  hot ? C_ACCENT : C_TEXT, g_cfg.mode == 0 ? L"原厂 EC 策略" : L"EC 0x99 设定值");
    }

    // ---- 第二排卡片：内存 / 磁盘 C: / 运行时间 ----
    int memPct = -1; wchar_t mv[64];
    if (g_memTotal > 0) {
        double used = (double)(g_memTotal - g_memAvail) / 1073741824.0;
        double tot = (double)g_memTotal / 1073741824.0;
        Wfmt(mv, 64, L"%.1f / %.1f GB", used, tot);
        memPct = (int)((g_memTotal - g_memAvail) * 100 / g_memTotal);
    } else wcscpy(mv, L"--");
    PaintMidCard(dc, Rc(20, 200, 192, 78), L"内存", mv, memPct);
    int diskPct = -1;
    if (g_diskTotal > 0) {
        Wfmt(mv, 64, L"%.1f GB 可用", (double)g_diskFree / 1073741824.0);
        diskPct = (int)((g_diskTotal - g_diskFree) * 100 / g_diskTotal);
    } else wcscpy(mv, L"--");
    PaintMidCard(dc, Rc(224, 200, 192, 78), L"磁盘 C:（已用比例）", mv, diskPct);
    ULONGLONG up = GetTickCount64() / 1000;
    unsigned long ds = (unsigned long)(up % 60), dh = (unsigned long)((up / 60) % 60), dhh = (unsigned long)(up / 3600);
    if (dhh >= 24) Wfmt(v, 40, L"%lu 天 %02lu:%02lu", dhh / 24, dhh % 24, dh);
    else Wfmt(v, 40, L"%02lu:%02lu:%02lu", dhh, dh, ds);
    PaintMidCard(dc, Rc(428, 200, 192, 78), L"系统运行时间", v, -1);

    // ---- 风扇策略 ----
    Txt(dc, L"风扇策略", Rc(20, 294, 200, 20), g_fSec, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    static const wchar_t* MODE_TXT[3] = { L"原厂自动", L"温控曲线", L"满转 100%" };
    for (int i = 0; i < 3; i++) {
        bool act = (g_cfg.mode == i);
        bool en = (i == 0) || g_canControl;
        RoundBox(dc, g_rMode[i], 8, act ? C_ACCENT : C_CARD, act ? C_ACCENT : C_LINE);
        Txt(dc, MODE_TXT[i], g_rMode[i], g_fUi,
            !en ? C_SUB : (act ? RGB(255, 255, 255) : C_TEXT), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    wchar_t hint[220];
    if (g_cfg.mode == 2) wcscpy(hint, L"满转：两把风扇立即全速；切回原厂自动或退出程序时自动恢复 EC 默认控制。");
    else if (g_cfg.mode == 1) Wfmt(hint, 220, L"温控曲线：按下方表格温度→占空比调速（%s，过渡 %d°C，每 %d 秒刷新）。",
                                    g_cfg.linear ? L"线性" : L"阶梯", g_cfg.hyst, g_cfg.interval);
    else wcscpy(hint, L"原厂自动：完全由 EC 固件控制风扇，本程序不写入任何占空比。");
    Txt(dc, hint, Rc(20, 360, 600, 20), g_fSmall, C_SUB, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // ---- 温控曲线 ----
    Txt(dc, L"温控曲线（温度 °C → 占空比 %）", Rc(20, 390, 400, 20), g_fSec, C_TEXT,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    for (int i = 0; i < 10; i++) {
        wchar_t h[8]; Wfmt(h, 8, L"%d°", TEMPS[i]);
        Txt(dc, h, Rc(70 + i * 55, 416, 50, 16), g_fSmall, C_SUB, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    Txt(dc, L"CPU", Rc(20, 438, 44, 26), g_fUi, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Txt(dc, L"GPU", Rc(20, 472, 44, 26), g_fUi, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // 线性平滑复选框
    RoundBox(dc, g_rChk, 4, g_cfg.linear ? C_ACCENT : C_CARD, g_cfg.linear ? C_ACCENT : C_LINE);
    if (g_cfg.linear) {
        HPEN pen = CreatePen(PS_SOLID, S(2), RGB(255, 255, 255));
        HGDIOBJ op = SelectObject(dc, pen);
        POINT pts[3] = {
            { g_rChk.left + S(4),  g_rChk.top + S(8) },
            { g_rChk.left + S(7),  g_rChk.top + S(11) },
            { g_rChk.left + S(12), g_rChk.top + S(5) }
        };
        Polyline(dc, pts, 3);
        SelectObject(dc, op); DeleteObject(pen);
    }
    Txt(dc, L"线性平滑（温度间插值）", Rc(42, 512, 200, 24), g_fUi, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Txt(dc, L"过渡温度", Rc(256, 512, 56, 24), g_fUi, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Txt(dc, L"°C", Rc(360, 512, 22, 24), g_fSmall, C_SUB, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Txt(dc, L"刷新间隔", Rc(420, 512, 56, 24), g_fUi, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Txt(dc, L"秒", Rc(524, 512, 22, 24), g_fSmall, C_SUB, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    Txt(dc, L"修改数值后点「保存并应用」；低于 45°C 取首列值，高于 90°C 取末列值。",
        Rc(20, 548, 600, 16), g_fSmall, C_SUB, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Txt(dc, L"过渡温度使降温时延迟降速，避免占空比抖动；刷新间隔 1–10 秒。",
        Rc(20, 564, 600, 16), g_fSmall, C_SUB, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // ---- 按钮 ----
    PaintBtn(dc, g_rInfo, L"系统信息", false, true);
    PaintBtn(dc, g_rReset, L"恢复默认", false, true);
    PaintBtn(dc, g_rSave, L"保存并应用", true, true);

    // ---- 状态栏 ----
    FillR(dc, Rc(20, 640, 600, 1), C_LINE);
    wchar_t st1[300];
    if (!g_ecOk) {
        Wfmt(st1, 300, L"EC 未连接：%s", g_ecErr[0] ? g_ecErr : L"未知错误");
        Txt(dc, st1, Rc(20, 646, 600, 18), g_fSmall, C_BAD, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else if (g_fanInfoOk) {
        Wfmt(st1, 300, L"EC 已连接 · 调速%s · 0x9E 占空比查询可用 · 转速%s",
             g_canControl ? L"可用" : L"不可用", g_rpmOk ? L"可用" : L"不可用");
        Txt(dc, st1, Rc(20, 646, 600, 18), g_fSmall, g_canControl ? C_TEXT : C_BAD,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
        Wfmt(st1, 300, L"EC 已连接 · 调速%s · 本机 EC 固件不支持 0x9E 查询（无占空比/转速读数，不影响调速）",
             g_canControl ? L"可用" : L"不可用");
        Txt(dc, st1, Rc(20, 646, 600, 18), g_fSmall, g_canControl ? C_TEXT : C_BAD,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    wchar_t st2[300];
    if (!g_canControl) wcscpy(st2, L"当前不可调速：仅监控。");
    else if (g_cfg.mode == 2) wcscpy(st2, L"运行中：满转 100%（退出程序或切回原厂自动会自动恢复）。");
    else if (g_cfg.mode == 1) Wfmt(st2, 300, L"运行中：温控曲线（%s · 过渡 %d°C · 每 %d 秒刷新）",
                                   g_cfg.linear ? L"线性平滑" : L"阶梯", g_cfg.hyst, g_cfg.interval);
    else wcscpy(st2, L"运行中：原厂自动（EC 默认策略）");
    Txt(dc, st2, Rc(20, 664, 600, 18), g_fSmall, C_SUB, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    Txt(dc, L"配置：%APPDATA%\\FanCtrl\\config.ini", Rc(20, 681, 600, 17), g_fSmall, C_SUB,
        DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

// ---------------- 系统信息窗口 ----------------
static bool RegStr(HKEY root, const wchar_t* sub, const wchar_t* name, wchar_t* out, DWORD cch) {
    out[0] = 0;
    DWORD sz = cch * sizeof(wchar_t), type = 0;
    if (RegGetValueW(root, sub, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, &type, out, &sz) != ERROR_SUCCESS) { out[0] = 0; return false; }
    out[cch - 1] = 0;
    return out[0] != 0;
}

static bool RegNum(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD* out) {
    DWORD sz = sizeof(DWORD), type = 0;
    return RegGetValueW(root, sub, name, RRF_RT_REG_DWORD, &type, out, &sz) == ERROR_SUCCESS;
}

static void AddInfo(const wchar_t* fmt, ...) {
    if (g_infoCount >= 26) return;
    va_list ap; va_start(ap, fmt);
    _vsnwprintf(g_infoLines[g_infoCount], 191, fmt, ap);
    g_infoLines[g_infoCount][191] = 0;
    va_end(ap);
    g_infoCount++;
}

static void CollectGpus(wchar_t* out, int cch) {
    out[0] = 0;
    HKEY k;
    const wchar_t* cls = L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, cls, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    for (int i = 0; i < 16; i++) {
        wchar_t sub[32]; Wfmt(sub, 32, L"%04d", i);
        HKEY sk;
        if (RegOpenKeyExW(k, sub, 0, KEY_READ, &sk) != ERROR_SUCCESS) continue;
        wchar_t desc[128] = { 0 };
        DWORD sz = sizeof(desc), type = 0;
        if (RegQueryValueExW(sk, L"DriverDesc", NULL, &type, (LPBYTE)desc, &sz) == ERROR_SUCCESS && desc[0]) {
            bool virt = (wcsstr(desc, L"Oray") != NULL) || (wcsstr(desc, L"Virtual") != NULL) ||
                        (wcsstr(desc, L"Basic Display") != NULL) || (wcsstr(desc, L"Parsec") != NULL) ||
                        (wcsstr(desc, L"Idd") != NULL) || (wcsstr(desc, L"Indirect") != NULL);
            if (!virt && wcsstr(out, desc) == NULL) {
                if (out[0]) wcsncat(out, L" / ", cch - wcslen(out) - 1);
                wcsncat(out, desc, cch - wcslen(out) - 1);
            }
        }
        RegCloseKey(sk);
    }
    RegCloseKey(k);
}

static void BuildInfo() {
    g_infoCount = 0;
    wchar_t s1[256] = { 0 }, s2[128] = { 0 }, s3[64] = { 0 };

    wchar_t comp[128] = { 0 }; DWORD csz = 128;
    GetComputerNameW(comp, &csz);
    AddInfo(L"计算机名：%s", comp);

    wchar_t build[32] = { 0 }, disp[64] = { 0 };
    const wchar_t* cv = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    RegStr(HKEY_LOCAL_MACHINE, cv, L"CurrentBuild", build, 32);
    RegStr(HKEY_LOCAL_MACHINE, cv, L"DisplayVersion", disp, 64);
    DWORD ubr = 0; RegNum(HKEY_LOCAL_MACHINE, cv, L"UBR", &ubr);
    int bnum = _wtoi(build);
    AddInfo(L"操作系统：Windows %s%s%s · Build %s.%lu",
            bnum >= 22000 ? L"11" : L"10",
            disp[0] ? L" · 版本 " : L"", disp[0] ? disp : L"",
            build[0] ? build : L"?", (unsigned long)ubr);

    RegStr(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", s1, 256);
    AddInfo(L"处理器：%s", s1[0] ? s1 : L"未知");

    MEMORYSTATUSEX ms; ZeroMemory(&ms, sizeof(ms)); ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        AddInfo(L"内存：%.1f GB（可用 %.1f GB）",
                (double)ms.ullTotalPhys / 1073741824.0, (double)ms.ullAvailPhys / 1073741824.0);
    }

    CollectGpus(s1, 256);
    AddInfo(L"显示适配器：%s", s1[0] ? s1 : L"未知");

    wchar_t bv[64] = { 0 }, bver[64] = { 0 }, bdate[32] = { 0 };
    const wchar_t* bs = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
    RegStr(HKEY_LOCAL_MACHINE, bs, L"BIOSVendor", bv, 64);
    RegStr(HKEY_LOCAL_MACHINE, bs, L"BIOSVersion", bver, 64);
    RegStr(HKEY_LOCAL_MACHINE, bs, L"BIOSReleaseDate", bdate, 32);
    AddInfo(L"BIOS：%s %s（%s）", bv, bver, bdate);

    wchar_t sm[64] = { 0 }, sp[64] = { 0 };
    RegStr(HKEY_LOCAL_MACHINE, bs, L"SystemManufacturer", sm, 64);
    RegStr(HKEY_LOCAL_MACHINE, bs, L"SystemProductName", sp, 64);
    AddInfo(L"系统型号：%s %s", sm, sp);

    wchar_t bbm[64] = { 0 }, bbp[64] = { 0 };
    RegStr(HKEY_LOCAL_MACHINE, bs, L"BaseBoardManufacturer", bbm, 64);
    RegStr(HKEY_LOCAL_MACHINE, bs, L"BaseBoardProduct", bbp, 64);
    AddInfo(L"主板：%s %s", bbm, bbp);

    // 电池
    SYSTEM_POWER_STATUS pws; ZeroMemory(&pws, sizeof(pws));
    if (GetSystemPowerStatus(&pws)) {
        if (pws.BatteryFlag & 128) AddInfo(L"电池：未检测到电池");
        else AddInfo(L"电池：%d%% · %s", (int)pws.BatteryLifePercent,
                     pws.ACLineStatus == 1 ? ((pws.BatteryFlag & 8) ? L"已接电源，充电中" : L"已接电源") : L"使用电池");
    }

    (void)s2; (void)s3;

    // EC / 平台说明
    wchar_t ec[300];
    if (g_ecOk) {
        Wfmt(ec, 300, L"EC 接口：已连接（InitIo 成功）· 调速%s · 0x9E 占空比/转速查询%s · 风扇路数 %d",
             g_canControl ? L"可用" : L"不可用", g_fanInfoOk ? L"可用" : L"本机固件未提供", g_ec.fanCount());
    } else {
        Wfmt(ec, 300, L"EC 接口：未连接（%s）", g_ecErr[0] ? g_ecErr : L"未知错误");
    }
    AddInfo(L"%s", ec);
    AddInfo(L" ");
    AddInfo(L"说明：本机为广达 TWS 平台（SMBIOS QTK5，Insyde BIOS）。该固件未启用");
    AddInfo(L"CLEVO_GET WMI 接口，原厂 Control Center / COSMOS 均无法在此运行；");
    AddInfo(L"本程序通过 ClevoEcInfo.dll 直接访问 EC 端口实现监控与调速。");
}

static void PaintInfo(HDC dc, int W, int H) {
    RECT full = { 0, 0, W, H };
    FillR(dc, full, C_CARD);
    Txt(dc, L"系统信息", Rc(22, 16, 300, 32), g_fH2, C_TEXT, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    int y = 56;
    for (int i = 0; i < g_infoCount; i++) {
        const wchar_t* line = g_infoLines[i];
        bool note = (i >= g_infoCount - 3 && wcslen(line) > 0 && wcsncmp(line, L"说明", 4) == 0);
        RECT r = { S(22), S(y) + S(i), S(W - 22), S(y + 22) + S(i) };
        Txt(dc, line, r, note ? g_fUi : g_fUi, note ? C_SUB : C_TEXT,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        y += 22;
    }
}

static LRESULT CALLBACK InfoProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE:
        BuildInfo();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ ob = SelectObject(mem, bmp);
        PaintInfo(mem, rc.right, rc.bottom);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        g_infoWnd = NULL;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void ShowInfoWindow() {
    if (g_infoWnd && IsWindow(g_infoWnd)) {
        ShowWindow(g_infoWnd, SW_SHOW);
        SetForegroundWindow(g_infoWnd);
        BuildInfo();
        InvalidateRect(g_infoWnd, NULL, TRUE);
        return;
    }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT rc = { 0, 0, S(560), S(430) };
    AdjustWindowRect(&rc, style, FALSE);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    g_infoWnd = CreateWindowExW(0, INFO_CLASS, L"系统信息 · 控制中心", style,
                                (sw - w) / 2, (sh - h) / 2, w, h, g_hWnd, NULL, g_hInst, NULL);
    if (g_infoWnd) { ShowWindow(g_infoWnd, SW_SHOW); SetForegroundWindow(g_infoWnd); }
}

// ---------------- 创建界面 ----------------
static void Layout() {
    for (int i = 0; i < 3; i++)
        g_rMode[i] = Rc(20 + i * 202, 318, 196, 38);
    g_rChk = Rc(20, 516, 16, 16);
    g_rInfo = Rc(20, 592, 96, 36);
    g_rReset = Rc(124, 592, 96, 36);
    g_rSave = Rc(472, 592, 148, 36);
}

static HWND MakeEdit(int x, int y, int w, int h, int id) {
    HWND e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER |
                             ES_NUMBER | ES_CENTER | ES_AUTOHSCROLL,
                             S(x), S(y), S(w), S(h), g_hWnd, (HMENU)(INT_PTR)id, g_hInst, NULL);
    if (e) {
        SendMessageW(e, WM_SETFONT, (WPARAM)g_fUi, TRUE);
        SendMessageW(e, EM_SETLIMITTEXT, 3, 0);
    }
    return e;
}

static void CreateUi() {
    Layout();
    for (int f = 0; f < 2; f++)
        for (int i = 0; i < 10; i++)
            MakeEdit(70 + i * 55, 438 + f * 34, 50, 26, IDC_ED_DUTY + f * 10 + i);
    MakeEdit(316, 512, 40, 24, IDC_ED_HYST);
    MakeEdit(480, 512, 40, 24, IDC_ED_INTERVAL);
}

static void CreateFonts() {
    g_fTitle = CreateFontW(-S(22), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fH2 = CreateFontW(-S(17), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fSec = CreateFontW(-S(13), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fSub = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fUi = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fSmall = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_fBig = CreateFontW(-S(30), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Semibold");
    g_fMid = CreateFontW(-S(16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI Semibold");
}

// ---------------- EC 初始化 ----------------
static void InitHardware() {
    g_ecOk = g_ec.init(g_ecErr, 300);
    g_fanInfoOk = g_rpmOk = g_canControl = false;
    ZeroMemory(g_info, sizeof(g_info));
    g_rpm[0] = g_rpm[1] = -1;
    if (!g_ecOk) return;

    FanSensor s; ZeroMemory(&s, sizeof(s));
    g_fanInfoOk = g_ec.fanInfo(1, &s) && s.valid;
    int r = -1;
    bool r1 = g_ec.fanRpm(1, &r);
    bool r2 = g_ec.fanRpm(2, &r);
    g_rpmOk = r1 || r2;
    g_canControl = g_ecOk || g_cfg.forceControl != 0;
}

// ---------------- 主窗口过程 ----------------
static LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        g_hWnd = hWnd;
        CreateUi();
        InitHardware();
        FillEditsFromConfig();
        if (!g_canControl) g_cfg.mode = 0;
        AddTray();
        SetTimer(hWnd, 1, 250, NULL);
        SampleOnce();
        g_sampledOnce = true;
        g_lastSample = GetTickCount();
        return 0;

    case WM_TIMER:
        if (wParam == 1) {
            DWORD now = GetTickCount();
            DWORD due = (DWORD)g_cfg.interval * 1000;
            if (!g_sampledOnce || (DWORD)(now - g_lastSample) >= due) {
                g_lastSample = now; g_sampledOnce = true;
                SampleOnce();
            }
            if ((DWORD)(now - g_prevCpuTick) >= 500 || !g_prevCpuValid) UpdateCpuUsage();
            InvalidateRect(hWnd, NULL, FALSE);
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(hWnd, &ps);
        RECT rc; GetClientRect(hWnd, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ ob = SelectObject(mem, bmp);
        PaintAll(mem, rc.right, rc.bottom);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(hWnd, &ps);
        return 0;
    }

    case WM_LBUTTONUP: {
        for (int i = 0; i < 3; i++)
            if (PtIn(g_rMode[i], lParam)) { ApplyMode(i, true); return 0; }
        if (PtIn(g_rChk, lParam) ||
            PtIn(Rc(42, 510, 200, 28), lParam)) {
            g_cfg.linear ^= 1;
            SaveConfig();
            ResetCurveState();
            InvalidateRect(hWnd, NULL, FALSE);
            return 0;
        }
        if (PtIn(g_rSave, lParam)) {
            if (ReadEditsToConfig(true)) {
                SaveConfig();
                ResetCurveState();
                SampleOnce();
                InvalidateRect(hWnd, NULL, FALSE);
            }
            return 0;
        }
        if (PtIn(g_rReset, lParam)) {
            Config keep = g_cfg;
            DefaultConfig();
            g_cfg.mode = keep.mode; g_cfg.forceControl = keep.forceControl;
            FillEditsFromConfig();
            InvalidateRect(hWnd, NULL, FALSE);
            return 0;
        }
        if (PtIn(g_rInfo, lParam)) { ShowInfoWindow(); return 0; }
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == IDM_TRAY_SHOW) { ShowMainWindow(); return 0; }
        if (id == IDM_TRAY_AUTO) { ApplyMode(0, true); return 0; }
        if (id == IDM_TRAY_CURVE) { ApplyMode(1, true); return 0; }
        if (id == IDM_TRAY_FULL) { ApplyMode(2, true); return 0; }
        if (id == IDM_TRAY_EXIT) { PostMessageW(hWnd, WM_CLOSE, 0, 0); return 0; }
        return 0;
    }

    case WM_TRAYICON:
        if (lParam == WM_LBUTTONDBLCLK) { ShowMainWindow(); return 0; }
        if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) { ShowTrayMenu(); return 0; }
        return 0;

    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) ShowWindow(hWnd, SW_HIDE);
        return 0;

    case WM_CLOSE:
        ReleaseIfTaken();
        KillTimer(hWnd, 1);
        RemoveTray();
        DestroyWindow(hWnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ---------------- 入口 ----------------
static bool IsAdmin() {
    BOOL isAdmin = FALSE;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID grp = NULL;
    if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &grp)) {
        CheckTokenMembership(NULL, grp, &isAdmin);
        FreeSid(grp);
    }
    return isAdmin != FALSE;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    (void)nCmdShow;
    g_hInst = hInst;
    HANDLE mtx = CreateMutexW(NULL, TRUE, L"Local\\ControlCenter_SingleInstance");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND old = FindWindowW(WND_CLASS, NULL);
        if (old) { ShowWindow(old, SW_SHOW); ShowWindow(old, SW_RESTORE); SetForegroundWindow(old); }
        return 0;
    }
    if (!IsAdmin()) {
        int r = MessageBoxW(NULL, L"控制中心需要管理员权限才能访问 EC 端口。\n\n是否以管理员身份重新启动？",
                            APP_TITLE, MB_ICONQUESTION | MB_YESNO);
        if (r == IDYES) {
            wchar_t exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH);
            ShellExecuteW(NULL, L"runas", exe, NULL, NULL, SW_SHOWNORMAL);
        }
        return 0;
    }

    HDC screen = GetDC(NULL);
    g_dpi = (UINT)GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(NULL, screen);
    if (g_dpi < 96) g_dpi = 96;

    InitIniPath();
    LoadConfig();

    g_iconBig = MakeFanIcon(GetSystemMetrics(SM_CXICON));
    g_iconSmall = MakeFanIcon(GetSystemMetrics(SM_CXSMICON));
    CreateFonts();

    WNDCLASSEXW wc; ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = g_iconBig;
    wc.hIconSm = g_iconSmall;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = WND_CLASS;
    wc.style = CS_HREDRAW | CS_VREDRAW;
    if (!RegisterClassExW(&wc)) return 1;

    WNDCLASSEXW wi; ZeroMemory(&wi, sizeof(wi));
    wi.cbSize = sizeof(wi);
    wi.lpfnWndProc = InfoProc;
    wi.hInstance = hInst;
    wi.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wi.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wi.lpszClassName = INFO_CLASS;
    RegisterClassExW(&wi);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc = { 0, 0, S(CLIENT_W), S(CLIENT_H) };
    AdjustWindowRect(&rc, style, FALSE);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    HWND hWnd = CreateWindowExW(0, WND_CLASS, APP_TITLE, style, (sw - w) / 2, (sh - h) / 2, w, h,
                                NULL, NULL, hInst, NULL);
    if (!hWnd) return 1;
    ShowWindow(hWnd, SW_SHOW);
    UpdateWindow(hWnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(hWnd, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (mtx) CloseHandle(mtx);
    return 0;
}
