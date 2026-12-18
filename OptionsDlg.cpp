// OptionsDlg.cpp - 设置对话框实现（现代卡片式，纯Win32 + GDI+，无RC文件）
#include "pch.h"
#include "OptionsDlg.h"
#include "PluginConfig.h"
#include "MiioDevice.h"
#include "MijiaPowerPlugin.h"
#include "DashboardDlg.h"
#include <commctrl.h>
#include <string>
#include <sstream>

// 需要 GDI+（在包含 <gdiplus.h> 前必须先包含 <ole2.h>，因 WIN32_LEAN_AND_MEAN 排除了 COM 类型）
#include <ole2.h>
#include <gdiplus.h>
using namespace Gdiplus;

#pragma comment(lib, "gdiplus.lib")

// 控件 ID（不与 Windows SDK 宏冲突）
#define IDC_EDIT_IP           1001
#define IDC_EDIT_TOKEN        1002
#define IDC_EDIT_NAME         1003
#define IDC_EDIT_INTERVAL     1004
#define IDC_CHECK_RECORD      1005
#define IDC_CHECK_LABEL       1006
#define IDC_CHECK_UNIT        1007
#define IDC_COMBO_DECIMAL     1008
#define IDC_STATIC_STATUS     1009
#define IDC_BTN_TEST          1010
#define IDC_STATIC_HISTORY    1011
#define IDC_BTN_CLEARHISTORY  1012
#define IDC_BTN_OK            1013
#define IDC_BTN_CANCEL        1014

// 空调控制相关
#define IDC_CHECK_AC          1020
#define IDC_STATIC_ACMODEL    1021
#define IDC_BTN_DASHBOARD     1022
#define IDC_BTN_ADVANCED      1023   // 高级设置折叠按钮

// 高级 siid/piid（折叠区内，仅保留兼容）
#define IDC_EDIT_MODE_S       1030
#define IDC_EDIT_MODE_P       1031
#define IDC_EDIT_TEMP_S       1032
#define IDC_EDIT_TEMP_P       1033
#define IDC_EDIT_FAN_S        1034
#define IDC_EDIT_FAN_P        1035
#define IDC_EDIT_SWING_S      1036
#define IDC_EDIT_SWING_P      1037

// ─── 主题（与控制面板同一套色板）───
struct OptTheme {
    bool dark;
    COLORREF bg, card, text, sub, border, input;
    COLORREF accent, accentHover, danger;
    COLORREF btnFace, btnHover;
};
static OptTheme g_th;
static HFONT  g_font = nullptr;         // 正文
static HFONT  g_fontTitle = nullptr;    // 卡片标题
static HFONT  g_fontSection = nullptr;  // 区块标题（较小）

static bool IsSystemDark() {
    HKEY k; DWORD val = 1, sz = sizeof(val);
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        0, KEY_READ, &k) == ERROR_SUCCESS) {
        RegQueryValueExW(k, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&val, &sz);
        RegCloseKey(k);
    }
    return val == 0;
}

static void InitTheme() {
    g_th.dark = IsSystemDark();
    if (g_th.dark) {
        g_th.bg = RGB(24, 25, 30);
        g_th.card = RGB(36, 37, 44);
        g_th.text = RGB(232, 234, 240);
        g_th.sub = RGB(150, 154, 166);
        g_th.border = RGB(58, 60, 70);
        g_th.input = RGB(46, 48, 56);
        g_th.accent = RGB(0, 165, 160);
        g_th.accentHover = RGB(0, 185, 178);
        g_th.danger = RGB(210, 82, 82);
        g_th.btnFace = RGB(52, 54, 62);
        g_th.btnHover = RGB(64, 66, 76);
    } else {
        g_th.bg = RGB(243, 244, 247);
        g_th.card = RGB(255, 255, 255);
        g_th.text = RGB(28, 30, 36);
        g_th.sub = RGB(108, 114, 128);
        g_th.border = RGB(226, 229, 235);
        g_th.input = RGB(255, 255, 255);
        g_th.accent = RGB(0, 121, 117);
        g_th.accentHover = RGB(0, 140, 135);
        g_th.danger = RGB(200, 74, 74);
        g_th.btnFace = RGB(250, 250, 252);
        g_th.btnHover = RGB(238, 240, 244);
    }
}

static Color C(COLORREF c, int a = 255) {
    return Color((BYTE)a, GetRValue(c), GetGValue(c), GetBValue(c));
}

// 圆角矩形路径
static GraphicsPath MakeRoundRect(const RectF& r, float radius) {
    GraphicsPath path;
    float d = radius * 2;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
    return path;
}

// ─── 取窗口 DPI ───
static UINT GetWindowDpi(HWND hWnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 && hWnd) {
        typedef UINT(WINAPI* PFN_GetDpiForWindow)(HWND);
        auto pfn = (PFN_GetDpiForWindow)GetProcAddress(user32, "GetDpiForWindow");
        if (pfn) { UINT d = pfn(hWnd); if (d) return d; }
    }
    HDC dc = GetDC(hWnd);
    UINT d = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(hWnd, dc);
    return d ? d : 96;
}

// ─── 对话框状态 ───
struct DlgState {
    bool result = false;
    bool closed = false;
    HWND hDlg = nullptr;
    int  dpi = 96;
    bool advancedOpen = false;   // 高级设置是否展开

    HWND hEditIp = nullptr, hEditToken = nullptr, hEditName = nullptr, hEditInterval = nullptr;
    HWND hCheckRecord = nullptr, hCheckLabel = nullptr, hCheckUnit = nullptr;
    HWND hComboDecimal = nullptr, hStaticStatus = nullptr;
    HWND hBtnTest = nullptr, hBtnClearHistory = nullptr;
    HWND hCheckAc = nullptr, hStaticAcModel = nullptr, hBtnDashboard = nullptr, hBtnAdvanced = nullptr;
    HWND hAdv[8] = {};  // 8 个 siid/piid 编辑框
    HWND hAdvLabels[4] = {};  // 模式/风速/温度/摆风 标签
    HWND hAdvNote = nullptr;  // 高级区说明
    HWND hBtnOk = nullptr, hBtnCancel = nullptr;

    // 热区（用于自绘按钮悬停跟踪）
    HWND hoverBtn = nullptr;
};

// 卡片区域布局（逻辑坐标，DPU 缩放前）
struct CardRect { int x, y, w, h; };
static CardRect g_cardDevice, g_cardOptions, g_cardHistory, g_cardAc;

static int S(DlgState* st, int v) { return MulDiv(v, st->dpi, 96); }

// ─── 自绘按钮（圆角 + 悬停）───
static void DrawButton(Graphics& g, HWND btn, DlgState* st, LPCWSTR text,
                       bool primary, bool danger) {
    RECT rc; GetClientRect(btn, &rc);
    int w = rc.right, h = rc.bottom;
    bool hover = (st->hoverBtn == btn);
    bool enabled = IsWindowEnabled(btn);

    COLORREF face;
    if (!enabled)      face = g_th.btnFace;
    else if (primary)  face = hover ? g_th.accentHover : g_th.accent;
    else if (danger)   face = hover ? g_th.danger : g_th.btnFace;
    else               face = hover ? g_th.btnHover : g_th.btnFace;

    GraphicsPath p = MakeRoundRect(RectF(0.5f, 0.5f, (float)w - 1, (float)h - 1), S(st, 8));
    SolidBrush br(C(face));
    g.FillPath(&br, &p);

    // 描边
    if (!primary && !danger) {
        Pen pen(C(g_th.border), 1);
        g.DrawPath(&pen, &p);
    }

    // 文字
    COLORREF txt = enabled ? (primary ? RGB(255, 255, 255) : g_th.text) : g_th.sub;
    SolidBrush tb(C(txt));
    FontFamily ff(L"Microsoft YaHei UI");
    float fs = S(st, 13);
    Font font(&ff, fs, FontStyleRegular, UnitPixel);
    StringFormat sf; sf.SetAlignment(StringAlignmentCenter); sf.SetLineAlignment(StringAlignmentCenter);
    RectF rf(0, 0, (float)w, (float)h);
    g.DrawString(text, -1, &font, rf, &sf, &tb);
}

// 卡片背景（GDI+ 圆角）
static void DrawCard(Graphics& g, DlgState* st, CardRect c) {
    GraphicsPath p = MakeRoundRect(RectF((float)S(st, c.x), (float)S(st, c.y),
                                         (float)S(st, c.w), (float)S(st, c.h)), S(st, 12));
    SolidBrush br(C(g_th.card));
    g.FillPath(&br, &p);
    Pen pen(C(g_th.border), 1);
    g.DrawPath(&pen, &p);
}

static void DrawSectionTitle(Graphics& g, DlgState* st, int x, int y, LPCWSTR text) {
    SolidBrush br(C(g_th.text));
    FontFamily ff(L"Microsoft YaHei UI");
    Font font(&ff, S(st, 14), FontStyleBold, UnitPixel);
    g.DrawString(text, -1, &font, PointF((float)S(st, x), (float)S(st, y)), &br);
}

// 前置声明
static void TrackMouseEventLeave(HWND hWnd);

// 自绘按钮窗口过程
static LRESULT CALLBACK BtnProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                UINT_PTR id, DWORD_PTR) {
    DlgState* st = nullptr;
    switch (msg) {
    case WM_MOUSEMOVE:
        st = (DlgState*)GetWindowLongPtrW(GetParent(hWnd), GWLP_USERDATA);
        if (st && st->hoverBtn != hWnd) { st->hoverBtn = hWnd; InvalidateRect(hWnd, nullptr, FALSE); }
        TrackMouseEventLeave(hWnd);
        break;
    case WM_MOUSELEAVE:
        st = (DlgState*)GetWindowLongPtrW(GetParent(hWnd), GWLP_USERDATA);
        if (st && st->hoverBtn == hWnd) { st->hoverBtn = nullptr; InvalidateRect(hWnd, nullptr, FALSE); }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(hWnd, &ps);
        st = (DlgState*)GetWindowLongPtrW(GetParent(hWnd), GWLP_USERDATA);
        RECT rc; GetClientRect(hWnd, &rc);
        // 内存 DC 双缓冲
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        // 背景（按钮位于卡片内，用卡片色）
        SolidBrush bg(C(g_th.card));
        g.FillRectangle(&bg, 0, 0, rc.right, rc.bottom);
        // 按钮类型
        int cid = GetDlgCtrlID(hWnd);
        bool primary = (cid == IDC_BTN_OK);
        bool danger = (cid == IDC_BTN_CLEARHISTORY);
        wchar_t txt[64]; GetWindowTextW(hWnd, txt, 64);
        if (st) DrawButton(g, hWnd, st, txt, primary, danger);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    }
    return DefSubclassProc(hWnd, msg, wParam, lParam);
}

static void TrackMouseEventLeave(HWND hWnd) {
    TRACKMOUSEEVENT tme = { sizeof(tme) };
    tme.dwFlags = TME_LEAVE;
    tme.hwndTrack = hWnd;
    TrackMouseEvent(&tme);
}

// 子类化按钮以支持自绘
static void SubclassButton(HWND hWnd) {
    SetWindowSubclass(hWnd, BtnProc, 1, 0);
}

// 主窗口绘制
static void PaintDlg(HWND hWnd, DlgState* st) {
    PAINTSTRUCT ps; HDC dc = BeginPaint(hWnd, &ps);
    RECT rc; GetClientRect(hWnd, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
    Graphics g(mem);
    g.SetSmoothingMode(SmoothingModeAntiAlias);

    // 背景
    SolidBrush bg(C(g_th.bg));
    g.FillRectangle(&bg, 0, 0, rc.right, rc.bottom);

    // 卡片
    DrawCard(g, st, g_cardDevice);
    DrawCard(g, st, g_cardOptions);
    DrawCard(g, st, g_cardHistory);
    DrawCard(g, st, g_cardAc);

    // 卡片标题
    DrawSectionTitle(g, st, g_cardDevice.x + 18, g_cardDevice.y + 14, L"设备");
    DrawSectionTitle(g, st, g_cardOptions.x + 18, g_cardOptions.y + 14, L"显示");
    DrawSectionTitle(g, st, g_cardHistory.x + 18, g_cardHistory.y + 14, L"历史数据");
    DrawSectionTitle(g, st, g_cardAc.x + 18, g_cardAc.y + 14, L"空调控制");

    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
    EndPaint(hWnd, &ps);
}

// ─── 创建控件 ───
static HWND AddCtrl(HWND parent, LPCWSTR cls, LPCWSTR text, DWORD style,
                    int x, int y, int w, int h, int id) {
    HWND hw = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                              x, y, w, h, parent, (HMENU)(intptr_t)id,
                              (HINSTANCE)GetWindowLongPtrW(parent, GWLP_HINSTANCE), NULL);
    if (hw && g_font) SendMessageW(hw, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hw;
}

// 带 DPI 缩放的控件添加
static HWND AddCtrlS(HWND parent, DlgState* st, LPCWSTR cls, LPCWSTR text, DWORD style,
                     int x, int y, int w, int h, int id) {
    return AddCtrl(parent, cls, text, style, S(st, x), S(st, y), S(st, w), S(st, h), id);
}

static void CreateControls(HWND hWnd, DlgState* st) {
    st->dpi = GetWindowDpi(hWnd);

    // 字体
    if (g_font) { DeleteObject(g_font); g_font = nullptr; }
    LOGFONTW lf = {};
    lf.lfHeight = -MulDiv(14, st->dpi, 96);
    wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
    g_font = CreateFontIndirectW(&lf);
    if (!g_font) g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    // ── 布局常量（逻辑坐标，基于 460px 宽卡片）──
    int margin = 16;
    int cardW = 460;
    int cardX = 16;
    int innerL = 34;   // 卡片内左起
    int labelW = 64;
    int editL = innerL + labelW + 6;   // 输入框左起
    int editW = cardW - (editL - innerL) - 34;  // 输入框宽

    int cy = 0;

    // 设备卡片
    g_cardDevice = { cardX, cy += 12, cardW, 150 };
    AddCtrlS(hWnd, st, L"STATIC", L"设备 IP", SS_LEFT, innerL, cy + 44, labelW, 24, 0);
    st->hEditIp = AddCtrlS(hWnd, st, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, editL, cy + 40, editW, 30, IDC_EDIT_IP);

    AddCtrlS(hWnd, st, L"STATIC", L"Token", SS_LEFT, innerL, cy + 80, labelW, 24, 0);
    st->hEditToken = AddCtrlS(hWnd, st, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, editL, cy + 76, editW, 30, IDC_EDIT_TOKEN);

    AddCtrlS(hWnd, st, L"STATIC", L"名称", SS_LEFT, innerL, cy + 116, labelW, 24, 0);
    st->hEditName = AddCtrlS(hWnd, st, L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, editL, cy + 112, editW - 130, 30, IDC_EDIT_NAME);
    st->hBtnTest = AddCtrlS(hWnd, st, L"BUTTON", L"测试连接", BS_PUSHBUTTON, editL + (editW - 130) + 10, cy + 112, 120, 30, IDC_BTN_TEST);
    SubclassButton(st->hBtnTest);

    // 状态行（放在设备卡片底部）
    st->hStaticStatus = AddCtrlS(hWnd, st, L"STATIC", L"", SS_LEFT, innerL, cy + 148, cardW - 68, 22, IDC_STATIC_STATUS);

    // 显示卡片
    g_cardOptions = { cardX, cy += 162, cardW, 140 };
    st->hCheckRecord = AddCtrlS(hWnd, st, L"BUTTON", L"启用功率历史记录", BS_AUTOCHECKBOX, innerL, cy + 40, 190, 26, IDC_CHECK_RECORD);
    st->hCheckLabel  = AddCtrlS(hWnd, st, L"BUTTON", L"显示“功率”标签", BS_AUTOCHECKBOX, innerL + 210, cy + 40, 180, 26, IDC_CHECK_LABEL);
    st->hCheckUnit   = AddCtrlS(hWnd, st, L"BUTTON", L"显示 W 单位", BS_AUTOCHECKBOX, innerL, cy + 74, 180, 26, IDC_CHECK_UNIT);

    AddCtrlS(hWnd, st, L"STATIC", L"采集间隔(秒)", SS_LEFT, innerL, cy + 106, 110, 24, 0);
    st->hEditInterval = AddCtrlS(hWnd, st, L"EDIT", L"3", WS_BORDER | ES_NUMBER | ES_AUTOHSCROLL, innerL + 118, cy + 102, 70, 30, IDC_EDIT_INTERVAL);

    AddCtrlS(hWnd, st, L"STATIC", L"小数位数", SS_LEFT, innerL + 220, cy + 106, 70, 24, 0);
    st->hComboDecimal = AddCtrlS(hWnd, st, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, innerL + 296, cy + 102, 100, 200, IDC_COMBO_DECIMAL);
    SendMessageW(st->hComboDecimal, CB_ADDSTRING, 0, (LPARAM)L"0 位");
    SendMessageW(st->hComboDecimal, CB_ADDSTRING, 0, (LPARAM)L"1 位");
    SendMessageW(st->hComboDecimal, CB_ADDSTRING, 0, (LPARAM)L"2 位");

    // 历史数据卡片
    g_cardHistory = { cardX, cy += 152, cardW, 88 };
    AddCtrlS(hWnd, st, L"STATIC", L"功率历史保存在配置目录 MijiaPower_history.json 中",
             SS_LEFT | SS_WORDELLIPSIS, innerL, cy + 38, 250, 40, IDC_STATIC_HISTORY);
    st->hBtnClearHistory = AddCtrlS(hWnd, st, L"BUTTON", L"清除历史", BS_PUSHBUTTON, innerL + 300, cy + 40, 120, 34, IDC_BTN_CLEARHISTORY);
    SubclassButton(st->hBtnClearHistory);

    // 空调控制卡片
    g_cardAc = { cardX, cy += 100, cardW, 96 };
    st->hCheckAc = AddCtrlS(hWnd, st, L"BUTTON", L"启用空调控制", BS_AUTOCHECKBOX, innerL, cy + 40, 150, 26, IDC_CHECK_AC);
    st->hStaticAcModel = AddCtrlS(hWnd, st, L"STATIC", L"型号：未知", SS_LEFT, innerL + 160, cy + 43, 120, 22, IDC_STATIC_ACMODEL);
    st->hBtnDashboard = AddCtrlS(hWnd, st, L"BUTTON", L"打开控制面板", BS_PUSHBUTTON, innerL + 300, cy + 38, 120, 32, IDC_BTN_DASHBOARD);
    SubclassButton(st->hBtnDashboard);

    // 高级设置折叠按钮（空调卡片内）
    st->hBtnAdvanced = AddCtrlS(hWnd, st, L"BUTTON", L"▸ 高级设置 (siid/piid)", BS_PUSHBUTTON | BS_LEFT, innerL, cy + 70, 260, 24, IDC_BTN_ADVANCED);

    // 高级区控件（固定位置，位于空调卡片下方；初始隐藏）
    int ay = cy + 104;
    auto addAdv = [&](int idx, LPCWSTR lbl, int x, int idS, int idP) {
        AddCtrlS(hWnd, st, L"STATIC", lbl, SS_LEFT, innerL + x, ay, 40, 22, 0);
        st->hAdv[idS] = AddCtrlS(hWnd, st, L"EDIT", L"", WS_BORDER | ES_NUMBER, innerL + x + 46, ay, 40, 26, idS);
        st->hAdv[idP] = AddCtrlS(hWnd, st, L"EDIT", L"", WS_BORDER | ES_NUMBER, innerL + x + 92, ay, 40, 26, idP);
    };
    addAdv(0, L"模式", 0,   IDC_EDIT_MODE_S,  IDC_EDIT_MODE_P);
    addAdv(1, L"风速", 210, IDC_EDIT_FAN_S,   IDC_EDIT_FAN_P);
    addAdv(2, L"温度", 0,   IDC_EDIT_TEMP_S,  IDC_EDIT_TEMP_P);
    addAdv(3, L"摆风", 210, IDC_EDIT_SWING_S, IDC_EDIT_SWING_P);
    st->hAdvNote = AddCtrlS(hWnd, st, L"STATIC", L"仅 MIoT 协议设备需要；本设备(mcn02)使用旧协议，无需修改",
                            SS_LEFT, innerL, ay + 34, cardW - 68, 20, 0);
    // 先隐藏
    for (int i = 0; i < 8; i++) ShowWindow(st->hAdv[i], SW_HIDE);
    ShowWindow(st->hAdvNote, SW_HIDE);

    // 底部按钮（固定位置，不随高级区展开移动）
    int by = cy + 184;
    st->hBtnCancel = AddCtrlS(hWnd, st, L"BUTTON", L"取消", BS_PUSHBUTTON, cardX + cardW - 220, by, 100, 36, IDC_BTN_CANCEL);
    SubclassButton(st->hBtnCancel);
    st->hBtnOk = AddCtrlS(hWnd, st, L"BUTTON", L"保存", BS_PUSHBUTTON, cardX + cardW - 110, by, 100, 36, IDC_BTN_OK);
    SubclassButton(st->hBtnOk);

    // ── 填充空调控制配置 ──
    auto& acfg = ConfigManager::Instance().Get();
    SendMessageW(GetDlgItem(hWnd, IDC_CHECK_AC), BM_SETCHECK,
                 acfg.enableAcControl ? BST_CHECKED : BST_UNCHECKED, 0);
    std::wstring mdl = acfg.acModel.empty() ? L"未知" : acfg.acModel;
    SetWindowTextW(GetDlgItem(hWnd, IDC_STATIC_ACMODEL), (L"型号：" + mdl).c_str());
    auto setInt = [&](int id, int v) {
        wchar_t b[16]; _itow_s(v, b, 16); SetWindowTextW(GetDlgItem(hWnd, id), b);
    };
    setInt(IDC_EDIT_MODE_S,  acfg.acModeSiid);  setInt(IDC_EDIT_MODE_P,  acfg.acModePiid);
    setInt(IDC_EDIT_TEMP_S,  acfg.acTempSiid);  setInt(IDC_EDIT_TEMP_P,  acfg.acTempPiid);
    setInt(IDC_EDIT_FAN_S,   acfg.acFanSiid);   setInt(IDC_EDIT_FAN_P,   acfg.acFanPiid);
    setInt(IDC_EDIT_SWING_S, acfg.acSwingSiid); setInt(IDC_EDIT_SWING_P, acfg.acSwingPiid);

    // ── 填充现有配置 ──
    auto& cfg = ConfigManager::Instance().Get();
    SetWindowTextW(st->hEditIp,    cfg.deviceIp.c_str());
    SetWindowTextW(st->hEditToken, cfg.deviceToken.c_str());
    SetWindowTextW(st->hEditName,  cfg.deviceName.c_str());

    wchar_t buf[32];
    _itow_s(cfg.updateIntervalSec, buf, 10);
    SetWindowTextW(st->hEditInterval, buf);

    SendMessageW(st->hCheckRecord, BM_SETCHECK, cfg.enableRecording ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(st->hCheckLabel,  BM_SETCHECK, cfg.showLabel       ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(st->hCheckUnit,   BM_SETCHECK, cfg.showUnit        ? BST_CHECKED : BST_UNCHECKED, 0);

    int dec = cfg.decimalPlaces;
    if (dec < 0) dec = 0;
    if (dec > 2) dec = 2;
    SendMessageW(st->hComboDecimal, CB_SETCURSEL, dec, 0);
}

static bool SaveFromDialog(DlgState* st) {
    auto& cfg = ConfigManager::Instance().Get();
    wchar_t buf[512];

    GetWindowTextW(st->hEditIp,    buf, 512); cfg.deviceIp    = buf;
    GetWindowTextW(st->hEditToken, buf, 512); cfg.deviceToken = buf;
    GetWindowTextW(st->hEditName,  buf, 512); cfg.deviceName  = buf;
    GetWindowTextW(st->hEditInterval, buf, 32);
    try { cfg.updateIntervalSec = std::stoi(buf); } catch (...) { cfg.updateIntervalSec = 3; }
    if (cfg.updateIntervalSec < 1) cfg.updateIntervalSec = 1;
    if (cfg.updateIntervalSec > 60) cfg.updateIntervalSec = 60;

    cfg.enableRecording = (SendMessageW(st->hCheckRecord, BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.showLabel       = (SendMessageW(st->hCheckLabel,  BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.showUnit        = (SendMessageW(st->hCheckUnit,   BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.decimalPlaces   = (int)SendMessageW(st->hComboDecimal, CB_GETCURSEL, 0, 0);
    if (cfg.decimalPlaces < 0) cfg.decimalPlaces = 1;

    // 空调控制配置
    cfg.enableAcControl = (SendMessageW(GetDlgItem(st->hDlg, IDC_CHECK_AC), BM_GETCHECK, 0, 0) == BST_CHECKED);
    auto getInt = [&](int id, int def) {
        wchar_t b[32]; GetWindowTextW(GetDlgItem(st->hDlg, id), b, 32);
        try { return std::stoi(b); } catch (...) { return def; }
    };
    cfg.acModeSiid  = getInt(IDC_EDIT_MODE_S,  2); cfg.acModePiid  = getInt(IDC_EDIT_MODE_P,  2);
    cfg.acTempSiid  = getInt(IDC_EDIT_TEMP_S,  2); cfg.acTempPiid  = getInt(IDC_EDIT_TEMP_P,  3);
    cfg.acFanSiid   = getInt(IDC_EDIT_FAN_S,   3); cfg.acFanPiid   = getInt(IDC_EDIT_FAN_P,   1);
    cfg.acSwingSiid = getInt(IDC_EDIT_SWING_S, 3); cfg.acSwingPiid = getInt(IDC_EDIT_SWING_P, 2);

    ConfigManager::Instance().Save();
    return true;
}

// 前置声明
static void RelayoutForAdvanced(DlgState* st);

// 切换高级区展开/收起
static void ToggleAdvanced(DlgState* st) {
    st->advancedOpen = !st->advancedOpen;
    int show = st->advancedOpen ? SW_SHOW : SW_HIDE;
    for (int i = 0; i < 8; i++) ShowWindow(st->hAdv[i], show);
    ShowWindow(st->hAdvNote, show);
    SetWindowTextW(st->hBtnAdvanced, st->advancedOpen ? L"▾ 高级设置 (siid/piid)" : L"▸ 高级设置 (siid/piid)");
    // 动态调整窗口高度与底部按钮位置
    RelayoutForAdvanced(st);
    InvalidateRect(st->hDlg, nullptr, TRUE);
}

// 根据高级区展开状态，调整窗口高度并移动底部按钮
static void RelayoutForAdvanced(DlgState* st) {
    HWND h = st->hDlg;
    RECT r; GetWindowRect(h, &r);
    int w = r.right - r.left;
    int newH = S(st, st->advancedOpen ? 672 : 588);
    SetWindowPos(h, nullptr, 0, 0, w, newH, SWP_NOMOVE | SWP_NOZORDER);
    // 底部按钮
    RECT cr; GetClientRect(h, &cr);
    int by = cr.bottom - S(st, 56);
    int bw = S(st, 100), bh = S(st, 36);
    SetWindowPos(st->hBtnCancel, nullptr, cr.right - S(st, 16) - bw * 2 - S(st, 10), by, bw, bh, SWP_NOZORDER);
    SetWindowPos(st->hBtnOk, nullptr, cr.right - S(st, 16) - bw, by, bw, bh, SWP_NOZORDER);
}

// ─── 窗口过程 ───
static LRESULT CALLBACK DlgWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DlgState* st = reinterpret_cast<DlgState*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));

    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<DlgState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, (LONG_PTR)st);
        st->hDlg = hWnd;
        // GDI+ 启动
        GdiplusStartupInput si; ULONG_PTR tok = 0;
        GdiplusStartup(&tok, &si, NULL);
        SetPropW(hWnd, L"GTOK", (HANDLE)tok);
        InitTheme();
        CreateControls(hWnd, st);
        RelayoutForAdvanced(st);
        return 0;
    }

    case WM_ERASEBKGND: return 1;

    case WM_PAINT:
        if (st) PaintDlg(hWnd, st);
        return 0;

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN: {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, g_th.text);
        SetBkColor(dc, g_th.card);
        return (LRESULT)GetStockObject(NULL_BRUSH);
    }
    case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, g_th.text);
        SetBkColor(dc, g_th.card);
        return (LRESULT)GetStockObject(NULL_BRUSH);
    }

    case WM_SETTINGCHANGE:
        if (lParam && wcscmp((LPCWSTR)lParam, L"ImmersiveColorSet") == 0) {
            InitTheme();
            InvalidateRect(hWnd, nullptr, TRUE);
        }
        return 0;

    case WM_COMMAND: {
        if (!st) break;
        int id = LOWORD(wParam);

        if (id == IDC_BTN_OK) {
            if (SaveFromDialog(st)) {
                st->result = true;
                st->closed = true;
                DestroyWindow(hWnd);
            }
        } else if (id == IDC_BTN_CANCEL) {
            st->result = false;
            st->closed = true;
            DestroyWindow(hWnd);
        } else if (id == IDC_BTN_ADVANCED) {
            ToggleAdvanced(st);
        } else if (id == IDC_BTN_TEST) {
            wchar_t ipBuf[256], tokenBuf[256];
            GetWindowTextW(st->hEditIp,    ipBuf,    256);
            GetWindowTextW(st->hEditToken, tokenBuf, 256);

            if (wcslen(ipBuf) == 0 || wcslen(tokenBuf) == 0) {
                SetWindowTextW(st->hStaticStatus, L"请填写 IP 和 Token");
                break;
            }
            SetWindowTextW(st->hStaticStatus, L"正在连接...");
            UpdateWindow(hWnd);

            char ip[256], token[256];
            WideCharToMultiByte(CP_UTF8, 0, ipBuf,    -1, ip,    256, NULL, NULL);
            WideCharToMultiByte(CP_UTF8, 0, tokenBuf, -1, token, 256, NULL, NULL);

            try {
                MiioDevice dev(ip, token, 5000);
                double watts = 0;
                if (dev.GetPower(watts)) {
                    wchar_t msg2[128];
                    swprintf_s(msg2, L"✓ 连接成功 · 当前功率 %.1f W", watts);
                    SetWindowTextW(st->hStaticStatus, msg2);
                } else {
                    SetWindowTextW(st->hStaticStatus, L"✗ 连接失败，请检查 IP/Token 和网络");
                }
            } catch (...) {
                SetWindowTextW(st->hStaticStatus, L"✗ 连接异常，请检查 IP/Token");
            }
        } else if (id == IDC_BTN_CLEARHISTORY) {
            if (MessageBoxW(hWnd, L"确定要清除所有功率历史记录吗？此操作不可撤销。",
                            L"确认", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                auto path = ConfigManager::Instance().GetHistoryFilePath();
                DeleteFileW(path.c_str());
                SetWindowTextW(st->hStaticStatus, L"历史记录已清除");
            }
        } else if (id == IDC_BTN_DASHBOARD) {
            if (auto* p = MijiaPluginInstance()) p->OpenDashboard(NULL);
        }
        break;
    }

    case WM_CLOSE:
        if (st) { st->result = false; st->closed = true; }
        DestroyWindow(hWnd);
        return 0;

    case WM_DESTROY:
        // 清理 GDI+
        if (HANDLE tok = GetPropW(hWnd, L"GTOK")) { ULONG_PTR t = (ULONG_PTR)tok; GdiplusShutdown(t); }
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ─── 窗口类注册 ───
static ATOM RegisterDlgClass(HINSTANCE hInst) {
    static ATOM atom = 0;
    if (atom == 0) {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = DlgWndProc;
        wc.hInstance     = hInst;
        wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = L"MijiaPowerOptDlg";
        wc.hIcon         = LoadIconW(NULL, IDI_APPLICATION);
        atom = RegisterClassExW(&wc);
    }
    return atom;
}

// ─── 显示对话框（模态）───
bool COptionsDlg::Show(HWND hParent) {
    HINSTANCE hInst = hParent
        ? (HINSTANCE)GetWindowLongPtrW(hParent, GWLP_HINSTANCE)
        : GetModuleHandleW(NULL);

    RegisterDlgClass(hInst);

    DlgState state;

    UINT dpi = GetWindowDpi(hParent ? hParent : nullptr);
    int W = MulDiv(500, dpi, 96);
    int H = MulDiv(588, dpi, 96);   // 收起态高度（展开时动态增高）

    // 居中
    int px = CW_USEDEFAULT, py = CW_USEDEFAULT;
    if (hParent) {
        RECT rc{}; GetWindowRect(hParent, &rc);
        px = rc.left + (rc.right - rc.left - W) / 2;
        py = rc.top + (rc.bottom - rc.top - H) / 2;
        if (px < 0) px = 0;
        if (py < 0) py = 0;
    }

    HWND hDlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        L"MijiaPowerOptDlg",
        L"米家空调伴侣 · 设置",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        px, py, W, H,
        hParent, NULL, hInst,
        &state
    );

    if (!hDlg) return false;

    if (hParent) EnableWindow(hParent, FALSE);
    ShowWindow(hDlg, SW_SHOW);
    UpdateWindow(hDlg);

    MSG msg{};
    while (!state.closed && GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsWindow(hDlg)) break;
        if (!IsDialogMessageW(hDlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (IsWindow(hDlg)) DestroyWindow(hDlg);

    if (hParent) {
        EnableWindow(hParent, TRUE);
        SetForegroundWindow(hParent);
    }

    return state.result;
}
