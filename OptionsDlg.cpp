// OptionsDlg.cpp - 设置对话框实现（纯Win32 + GDI+，无RC文件）
// 布局沿用标准控件；窗口背景自绘圆角卡片，控件通过 WM_CTLCOLOR 统一配色。
#include "pch.h"
#include "OptionsDlg.h"
#include "PluginConfig.h"
#include "MiioDevice.h"
#include "MijiaPowerPlugin.h"
#include <commctrl.h>
#include <ole2.h>          // GDI+ 依赖 COM 类型，WIN32_LEAN_AND_MEAN 会排除，需显式引入
#include <gdiplus.h>
#include <uxtheme.h>       // SetWindowTheme
#include <string>
#include <vector>
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "uxtheme.lib")
using namespace Gdiplus;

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

// 四张卡片的标题（无 ID 的静态文本无法区分颜色，故单独编号）
#define IDC_TITLE_DEVICE      1030
#define IDC_TITLE_PLUGIN      1031
#define IDC_TITLE_HISTORY     1032
#define IDC_TITLE_AC          1033

// 卡片位置（逻辑坐标，96 DPI 基准）
struct Card { int x, y, w, h; };
// 统一规则：卡片内边距 16，标题高 20，标题下留 8，卡片之间间隔 12
static const Card CARDS[4] = {
    { 15,  16, 474, 188 },
    { 15, 216, 474, 150 },
    { 15, 378, 474,  80 },
    { 15, 470, 474,  86 },
};

struct Palette {
    bool dark;
    COLORREF bg, card, border, field, fieldBorder;
    COLORREF text, sub, accent, danger, btnPressed;
};
static Palette g_pal;

static bool IsSystemDark() {
    HKEY k; DWORD val = 1, sz = sizeof(val);
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        0, KEY_READ, &k) == ERROR_SUCCESS) {
        RegQueryValueExW(k, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&val, &sz);
        RegCloseKey(k);
    }
    return val == 0;   // 0 = 深色
}

static void InitPalette() {
    g_pal.dark = IsSystemDark();
    if (g_pal.dark) {
        g_pal.bg = RGB(30,30,36);      g_pal.card = RGB(46,46,54);
        g_pal.border = RGB(60,60,70);  g_pal.field = g_pal.card;
        g_pal.fieldBorder = RGB(84,84,98);
        g_pal.text = RGB(232,234,240); g_pal.sub = RGB(150,154,166);
        g_pal.accent = RGB(38,194,188); g_pal.danger = RGB(240,110,100);
        g_pal.btnPressed = RGB(72,72,84);
    } else {
        g_pal.bg = RGB(244,245,247);   g_pal.card = RGB(255,255,255);
        g_pal.border = RGB(216,222,230); g_pal.field = g_pal.card;
        g_pal.fieldBorder = RGB(196,203,214);
        g_pal.text = RGB(28,30,36);    g_pal.sub = RGB(108,114,128);
        g_pal.accent = RGB(0,121,117); g_pal.danger = RGB(196,60,50);
        g_pal.btnPressed = RGB(232,236,242);
    }
}

static Color C(COLORREF c) {
    return Color(255, GetRValue(c), GetGValue(c), GetBValue(c));
}

// ─── 对话框状态（每次 Show 调用使用局部结构体传递） ───
struct DlgState {
    bool result = false;
    bool closed = false;
    HWND hDlg = nullptr;
    HWND hEditIp = nullptr, hEditToken = nullptr, hEditName = nullptr, hEditInterval = nullptr;
    HWND hCheckRecord = nullptr, hCheckLabel = nullptr, hCheckUnit = nullptr;
    HWND hComboDecimal = nullptr, hStaticStatus = nullptr;
    HWND hBtnTest = nullptr, hBtnClearHistory = nullptr;
    HFONT hFont = nullptr, hFontTitle = nullptr;
    HBRUSH hbrBg = nullptr, hbrCard = nullptr, hbrField = nullptr;
    UINT dpi = 96;
    int statusTone = 0;   // 状态行：0 普通 / 1 成功 / 2 失败
    // 控件的逻辑坐标，屏幕缩放比例变化时据此重新排布
    struct Item { HWND hwnd; int x, y, w, h; bool title; };
    std::vector<Item> items;
    struct Rect { int x, y, w, h; };
    std::vector<Rect> fields;   // 输入区域（含内边距），边框和底色由窗口自绘
};

static void ApplyLayout(HWND hWnd, DlgState* st, UINT dpi);

static void DeleteGdi(DlgState* st) {
    if (st->hFont) DeleteObject(st->hFont);
    if (st->hFontTitle) DeleteObject(st->hFontTitle);
    if (st->hbrBg) DeleteObject(st->hbrBg);
    if (st->hbrCard) DeleteObject(st->hbrCard);
    if (st->hbrField) DeleteObject(st->hbrField);
    st->hFont = st->hFontTitle = nullptr;
    st->hbrBg = st->hbrCard = st->hbrField = nullptr;
}

static void CreateGdi(DlgState* st, UINT dpi) {
    DeleteGdi(st);
    LOGFONTW lf = {};
    lf.lfHeight = -MulDiv(14, dpi, 96);
    lf.lfWeight = FW_NORMAL;
    wcscpy_s(lf.lfFaceName, L"Microsoft YaHei UI");
    st->hFont = CreateFontIndirectW(&lf);
    lf.lfHeight = -MulDiv(15, dpi, 96);
    lf.lfWeight = FW_SEMIBOLD;
    st->hFontTitle = CreateFontIndirectW(&lf);
    if (!st->hFont) st->hFont = st->hFontTitle = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    st->hbrBg = CreateSolidBrush(g_pal.bg);
    st->hbrCard = CreateSolidBrush(g_pal.card);
    st->hbrField = CreateSolidBrush(g_pal.field);
    st->dpi = dpi;
}

// 按当前 DPI 重新排布全部控件并更新字体
static void ApplyLayout(HWND hWnd, DlgState* st, UINT dpi) {
    CreateGdi(st, dpi);
    auto S = [dpi](int v) { return MulDiv(v, dpi, 96); };
    for (const auto& it : st->items) {
        if (!IsWindow(it.hwnd)) continue;
        SendMessageW(it.hwnd, WM_SETFONT, (WPARAM)(it.title ? st->hFontTitle : st->hFont), FALSE);
        SetWindowPos(it.hwnd, nullptr, S(it.x), S(it.y), S(it.w), S(it.h),
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    }
}

// 深色模式下让标准控件（输入框、复选框、下拉框）使用系统自带的深色样式
static void ThemeChildren(HWND hWnd, bool dark) {
    EnumChildWindows(hWnd, [](HWND h, LPARAM p) -> BOOL {
        if (!p) { SetWindowTheme(h, nullptr, nullptr); return TRUE; }
        wchar_t cls[16] = {};
        GetClassNameW(h, cls, 16);
        if (wcscmp(cls, L"Button") == 0) {
            // 自绘按钮与分组标题不走系统外观
            LONGLONG type = GetWindowLongPtrW(h, GWL_STYLE) & BS_TYPEMASK;
            if (type == BS_OWNERDRAW || type == BS_GROUPBOX) return TRUE;
        } else if (wcscmp(cls, L"Edit") != 0 && wcscmp(cls, L"ComboBox") != 0) {
            return TRUE;
        }
        SetWindowTheme(h, L"DarkMode_Explorer", nullptr);
        return TRUE;
    }, (LPARAM)dark);
}

// 取窗口 DPI（动态加载 GetDpiForWindow，老系统回退到 GetDeviceCaps）
static UINT GetWindowDpi(HWND hWnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 && hWnd) {
        typedef UINT(WINAPI* PFN_GetDpiForWindow)(HWND);
        auto pfn = (PFN_GetDpiForWindow)GetProcAddress(user32, "GetDpiForWindow");
        if (pfn) {
            UINT d = pfn(hWnd);
            if (d) return d;
        }
    }
    HDC dc = GetDC(hWnd);
    UINT d = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(hWnd, dc);
    return d ? d : 96;
}

static void SetStatus(DlgState* st, const wchar_t* text, int tone) {
    st->statusTone = tone;
    SetWindowTextW(st->hStaticStatus, text);
    InvalidateRect(st->hStaticStatus, nullptr, TRUE);
}

static void CreateControls(HWND hWnd, DlgState* st) {
    HINSTANCE hInst = (HINSTANCE)GetWindowLongPtrW(hWnd, GWLP_HINSTANCE);

    UINT dpi = GetWindowDpi(hWnd);
    auto S = [dpi](int v) { return MulDiv(v, dpi, 96); };
    CreateGdi(st, dpi);

    auto addCtrl = [&](LPCWSTR cls, LPCWSTR text, DWORD style,
                       int x, int y, int w, int h, int id, HFONT font = nullptr) -> HWND {
        HWND hw = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                                  S(x), S(y), S(w), S(h), hWnd, (HMENU)(intptr_t)id, hInst, nullptr);
        if (hw) {
            SendMessageW(hw, WM_SETFONT, (WPARAM)(font ? font : st->hFont), TRUE);
            st->items.push_back({ hw, x, y, w, h, font != nullptr });
        }
        return hw;
    };
    const DWORD edit = ES_AUTOHSCROLL;   // 边框和底色由窗口自绘
    const DWORD check = BS_AUTOCHECKBOX;
    const DWORD label = SS_CENTERIMAGE | SS_NOPREFIX;   // 标签文字与同行控件垂直居中
    const int ROW = 30;    // 行高
    const int PAD = 5;    // 输入区域的上下内边距
    const int INSET = 10; // 左右内边距
    // 单行编辑控件的文字总是贴着控件顶部，所以把控件做矮，放进更高的“输入区域”里居中
    auto addField = [&](int x, int y, int w, int id, DWORD extra = 0) {
        st->fields.push_back({ x, y, w, ROW });
        return addCtrl(L"EDIT", L"", edit | extra, x + INSET, y + PAD, w - 2 * INSET, ROW - 2 * PAD, id);
    };

    // ─── 设备设置 ───
    addCtrl(L"STATIC", L"设备设置", SS_LEFT | SS_NOPREFIX, 31, 28, 200, 20, IDC_TITLE_DEVICE, st->hFontTitle);
    addCtrl(L"STATIC", L"设备 IP", label, 31, 56, 78, ROW, 0);
    st->hEditIp = addField(115, 56, 358, IDC_EDIT_IP);

    addCtrl(L"STATIC", L"Token", label, 31, 92, 78, ROW, 0);
    st->hEditToken = addField(115, 92, 358, IDC_EDIT_TOKEN);

    addCtrl(L"STATIC", L"名称", label, 31, 128, 78, ROW, 0);
    st->hEditName = addField(115, 128, 220, IDC_EDIT_NAME);
    st->hBtnTest  = addCtrl(L"BUTTON", L"测试连接", BS_OWNERDRAW, 353, 125, 120, 36, IDC_BTN_TEST);

    st->hStaticStatus = addCtrl(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 31, 168, 442, 20, IDC_STATIC_STATUS);

    // ─── 插件选项 ───
    addCtrl(L"STATIC", L"插件选项", SS_LEFT | SS_NOPREFIX, 31, 228, 200, 20, IDC_TITLE_PLUGIN, st->hFontTitle);
    st->hCheckRecord = addCtrl(L"BUTTON", L"启用功率历史记录", check, 31, 256, 210, 24, IDC_CHECK_RECORD);
    st->hCheckLabel  = addCtrl(L"BUTTON", L"显示“功率”标签", check, 271, 256, 200, 24, IDC_CHECK_LABEL);
    st->hCheckUnit   = addCtrl(L"BUTTON", L"显示 W 单位",     check, 31, 288, 210, 24, IDC_CHECK_UNIT);

    addCtrl(L"STATIC", L"采集间隔（秒）", label | SS_RIGHT, 31, 320, 119, ROW, 0);
    st->hEditInterval = addField(160, 320, 70, IDC_EDIT_INTERVAL, ES_NUMBER);

    addCtrl(L"STATIC", L"小数位数", label | SS_RIGHT, 291, 320, 76, ROW, 0);
    st->hComboDecimal = addCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL,
                                375, 320, 98, ROW, IDC_COMBO_DECIMAL);
    SendMessageW(st->hComboDecimal, CB_ADDSTRING, 0, (LPARAM)L"0 位");
    SendMessageW(st->hComboDecimal, CB_ADDSTRING, 0, (LPARAM)L"1 位");
    SendMessageW(st->hComboDecimal, CB_ADDSTRING, 0, (LPARAM)L"2 位");

    // ─── 历史数据 ───
    addCtrl(L"STATIC", L"历史数据", SS_LEFT | SS_NOPREFIX, 31, 390, 200, 20, IDC_TITLE_HISTORY, st->hFontTitle);
    addCtrl(L"STATIC", L"保存在配置目录：MijiaPower_history.json",
            label | SS_LEFT | SS_WORDELLIPSIS, 31, 420, 310, 28, IDC_STATIC_HISTORY);
    st->hBtnClearHistory = addCtrl(L"BUTTON", L"清除历史", BS_OWNERDRAW, 353, 406, 120, 36, IDC_BTN_CLEARHISTORY);

    // ─── 空调控制 ───
    addCtrl(L"STATIC", L"空调控制", SS_LEFT | SS_NOPREFIX, 31, 482, 200, 20, IDC_TITLE_AC, st->hFontTitle);
    addCtrl(L"BUTTON", L"启用空调控制", check, 31, 510, 150, 24, IDC_CHECK_AC);
    addCtrl(L"STATIC", L"", label | SS_LEFT, 191, 508, 160, 28, IDC_STATIC_ACMODEL);
    addCtrl(L"BUTTON", L"打开控制面板", BS_OWNERDRAW, 353, 504, 120, 36, IDC_BTN_DASHBOARD);

    // ─── 底部按钮 ───
    addCtrl(L"BUTTON", L"保存", BS_DEFPUSHBUTTON | BS_OWNERDRAW, 279, 572, 100, 36, IDC_BTN_OK);
    addCtrl(L"BUTTON", L"取消", BS_OWNERDRAW,                     389, 572, 100, 36, IDC_BTN_CANCEL);

    ThemeChildren(hWnd, g_pal.dark);

    // ─── 填充现有配置 ───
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
    SendMessageW(GetDlgItem(hWnd, IDC_CHECK_AC), BM_SETCHECK,
                 cfg.enableAcControl ? BST_CHECKED : BST_UNCHECKED, 0);

    int dec = cfg.decimalPlaces;
    if (dec < 0) dec = 0;
    if (dec > 2) dec = 2;
    SendMessageW(st->hComboDecimal, CB_SETCURSEL, dec, 0);

    // INI 里可能留有早期探测写入的无效值，只认形如 lumi.xxx 的型号
    std::wstring model = cfg.acModel.rfind(L"lumi.", 0) == 0 ? cfg.acModel : L"米家空调伴侣";
    SetWindowTextW(GetDlgItem(hWnd, IDC_STATIC_ACMODEL), (L"设备：" + model).c_str());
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

    cfg.enableAcControl = (SendMessageW(GetDlgItem(st->hDlg, IDC_CHECK_AC), BM_GETCHECK, 0, 0) == BST_CHECKED);
    // siid / piid 配置项保持 INI 中的原值：本设备走旧协议，控制指令不使用它们

    ConfigManager::Instance().Save();
    return true;
}

// ─── 自绘 ───
static void AddRound(GraphicsPath& path, float x, float y, float w, float h, float radius) {
    float d = radius * 2;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
}

static void PaintDialog(HWND hWnd, DlgState* st) {
    PAINTSTRUCT ps;
    HDC dest = BeginPaint(hWnd, &ps);
    RECT rc;
    GetClientRect(hWnd, &rc);
    HDC dc = CreateCompatibleDC(dest);
    HBITMAP bitmap = CreateCompatibleBitmap(dest, rc.right, rc.bottom);
    auto old = SelectObject(dc, bitmap);
    UINT dpi = GetWindowDpi(hWnd);
    auto S = [dpi](int v) { return MulDiv(v, dpi, 96); };

    FillRect(dc, &rc, st->hbrBg);
    {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        SolidBrush card(C(g_pal.card));
        Pen border(C(g_pal.border));
        for (const auto& c : CARDS) {
            GraphicsPath path;
            AddRound(path, (float)S(c.x), (float)S(c.y), (float)S(c.w), (float)S(c.h), (float)S(12));
            g.FillPath(&card, &path);
            g.DrawPath(&border, &path);
        }
        // 输入区域：圆角底色加一圈细边框；编辑控件本身没有边框
        SolidBrush field(C(g_pal.field));
        Pen fieldPen(C(g_pal.fieldBorder));
        for (const auto& f : st->fields) {
            GraphicsPath path;
            AddRound(path, (float)S(f.x), (float)S(f.y), (float)S(f.w), (float)S(f.h), (float)S(7));
            g.FillPath(&field, &path);
            g.DrawPath(&fieldPen, &path);
        }
    }
    POINT vp{};
    GetViewportOrgEx(dest, &vp);
    BitBlt(dest, vp.x, vp.y, rc.right, rc.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(hWnd, &ps);
}

static void DrawButton(LPDRAWITEMSTRUCT dis, DlgState* st) {
    int id = dis->CtlID;
    bool primary = id == IDC_BTN_OK;
    bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    bool onCard = id == IDC_BTN_TEST || id == IDC_BTN_CLEARHISTORY || id == IDC_BTN_DASHBOARD;
    RECT r = dis->rcItem;
    float scale = r.bottom > 0 ? r.bottom / 36.f : 1.f;
    COLORREF back = onCard ? g_pal.card : g_pal.bg;
    COLORREF face = primary ? g_pal.accent : pressed ? g_pal.btnPressed : g_pal.card;
    COLORREF edge = pressed ? g_pal.accent : g_pal.border;
    if (disabled) { face = g_pal.bg; edge = g_pal.border; }

    {
        Graphics g(dis->hDC);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.Clear(C(back));
        GraphicsPath path;
        AddRound(path, 1, 1, (float)(r.right - 3), (float)(r.bottom - 3), 7 * scale);
        SolidBrush brush(C(face));
        g.FillPath(&brush, &path);
        if (!primary) { Pen pen(C(edge)); g.DrawPath(&pen, &path); }
    }
    wchar_t text[64];
    GetWindowTextW(dis->hwndItem, text, 64);
    auto old = SelectObject(dis->hDC, st->hFont);
    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, disabled ? g_pal.sub : primary ? RGB(255,255,255) : g_pal.text);
    DrawTextW(dis->hDC, text, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dis->hDC, old);
    if (dis->itemState & ODS_FOCUS) { RECT f = r; InflateRect(&f, -4, -4); DrawFocusRect(dis->hDC, &f); }
}

static void ApplyTitleBar(HWND hWnd) {
    HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
    if (!dwm) dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    typedef HRESULT(WINAPI* PFN_SetAttr)(HWND, DWORD, LPCVOID, DWORD);
    auto set = (PFN_SetAttr)GetProcAddress(dwm, "DwmSetWindowAttribute");
    if (!set) return;
    BOOL dark = g_pal.dark ? TRUE : FALSE;
    if (FAILED(set(hWnd, 20, &dark, sizeof(dark)))) set(hWnd, 19, &dark, sizeof(dark));
}

// ─── 窗口过程 ───
static LRESULT CALLBACK DlgWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // 从窗口用户数据取回 DlgState*
    DlgState* st = reinterpret_cast<DlgState*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));

    switch (msg) {
    case WM_CREATE: {
        CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        st = reinterpret_cast<DlgState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, (LONG_PTR)st);
        st->hDlg = hWnd;
        CreateControls(hWnd, st);
        ApplyTitleBar(hWnd);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;   // 背景统一在 WM_PAINT 里画

    case WM_PAINT:
        if (st) PaintDialog(hWnd, st);
        return 0;

    case WM_DRAWITEM:
        if (st) DrawButton((LPDRAWITEMSTRUCT)lParam, st);
        return TRUE;

    case WM_SIZE:
        // 窗口尺寸变化后整页重绘，避免残留旧画面
        if (st) RedrawWindow(hWnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
        break;

    case WM_DPICHANGED:
        // 跨到缩放比例不同的屏幕：按建议尺寸调整窗口，并按新的 DPI 重新排布控件
        if (st) {
            auto* r = (RECT*)lParam;
            SetWindowPos(hWnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            ApplyLayout(hWnd, st, LOWORD(wParam));
            RedrawWindow(hWnd, nullptr, nullptr,
                         RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
            return 0;
        }
        break;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        // 输入框、下拉列表
        SetTextColor((HDC)wParam, g_pal.text);
        SetBkColor((HDC)wParam, g_pal.field);
        return (LRESULT)(st ? st->hbrField : GetStockObject(WHITE_BRUSH));

    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wParam;
        HWND ctrl = (HWND)lParam;
        int id = GetDlgCtrlID(ctrl);
        if (id == IDC_STATIC_STATUS) {
            SetTextColor(dc, st && st->statusTone == 1 ? g_pal.accent
                          : st && st->statusTone == 2 ? g_pal.danger : g_pal.sub);
        } else {
            SetTextColor(dc, (id >= IDC_TITLE_DEVICE && id <= IDC_TITLE_AC) ? g_pal.text : g_pal.sub);
        }
        SetBkColor(dc, g_pal.card);
        return (LRESULT)(st ? st->hbrCard : GetStockObject(WHITE_BRUSH));
    }

    case WM_CTLCOLORBTN:
        // 复选框（自绘按钮不发送此消息）
        SetTextColor((HDC)wParam, g_pal.text);
        SetBkColor((HDC)wParam, g_pal.card);
        return (LRESULT)(st ? st->hbrCard : GetStockObject(WHITE_BRUSH));

    case WM_SETTINGCHANGE:
        if (lParam && wcscmp((const wchar_t*)lParam, L"ImmersiveColorSet") == 0 && st) {
            InitPalette();
            CreateGdi(st, GetWindowDpi(hWnd));
            ThemeChildren(hWnd, g_pal.dark);
            ApplyTitleBar(hWnd);
            RedrawWindow(hWnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        }
        break;

    case WM_COMMAND: {
        if (!st) break;
        int id = LOWORD(wParam);

        if (id == IDC_BTN_OK || id == IDOK) {
            SaveFromDialog(st);
            st->result = true;
            st->closed = true;
            DestroyWindow(hWnd);
        } else if (id == IDC_BTN_CANCEL || id == IDCANCEL) {   // 取消按钮或 Esc 键
            st->result = false;
            st->closed = true;
            DestroyWindow(hWnd);
        } else if (id == IDC_BTN_TEST) {
            wchar_t ipBuf[256], tokenBuf[256];
            GetWindowTextW(st->hEditIp,    ipBuf,    256);
            GetWindowTextW(st->hEditToken, tokenBuf, 256);

            if (wcslen(ipBuf) == 0 || wcslen(tokenBuf) == 0) {
                SetStatus(st, L"请填写 IP 和 Token", 2);
                break;
            }
            SetStatus(st, L"正在连接…", 0);
            UpdateWindow(st->hStaticStatus);

            char ip[256], token[256];
            WideCharToMultiByte(CP_UTF8, 0, ipBuf,    -1, ip,    256, NULL, NULL);
            WideCharToMultiByte(CP_UTF8, 0, tokenBuf, -1, token, 256, NULL, NULL);

            try {
                MiioDevice dev(ip, token, 5000);
                double watts = 0;
                if (dev.GetPower(watts)) {
                    wchar_t msg[128];
                    swprintf_s(msg, L"连接成功，当前功率 %.1f W", watts);
                    SetStatus(st, msg, 1);
                } else {
                    SetStatus(st, L"连接失败，请检查 IP、Token 和网络", 2);
                }
            } catch (...) {
                SetStatus(st, L"连接异常，请检查 IP、Token", 2);
            }
        } else if (id == IDC_BTN_CLEARHISTORY) {
            if (MessageBoxW(hWnd, L"确定要清除所有功率历史记录吗？此操作不可撤销。",
                            L"确认", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
                if (auto* p = MijiaPluginInstance()) p->ClearHistory();
                else DeleteFileW(ConfigManager::Instance().GetHistoryFilePath().c_str());
                SetStatus(st, L"历史记录已清除", 1);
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
        // 关键：绝对不能调用 PostQuitMessage！这里什么都不做
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ─── 窗口类注册（线程安全，只注册一次）───
static ATOM RegisterDlgClass(HINSTANCE hInst) {
    static ATOM atom = 0;
    if (atom == 0) {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = DlgWndProc;
        wc.hInstance     = hInst;
        wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = nullptr;                 // 背景自绘
        wc.lpszClassName = L"MijiaPowerOptDlg";
        wc.hIcon         = LoadIconW(NULL, IDI_APPLICATION);
        atom = RegisterClassExW(&wc);
    }
    return atom;
}

// ─── 显示对话框（模态，不破坏主消息循环）───
bool COptionsDlg::Show(HWND hParent) {
    HINSTANCE hInst = hParent
        ? (HINSTANCE)GetWindowLongPtrW(hParent, GWLP_HINSTANCE)
        : GetModuleHandleW(nullptr);

    RegisterDlgClass(hInst);
    InitPalette();

    DlgState state;

    // 尺寸按 DPI 缩放，位置在父窗口所在显示器的工作区内居中
    UINT dpi = GetWindowDpi(hParent ? hParent : nullptr);
    int W = MulDiv(520, dpi, 96);
    int H = MulDiv(652, dpi, 96);
    int px = CW_USEDEFAULT, py = CW_USEDEFAULT;
    MONITORINFO mi{ sizeof(mi) };
    if (GetMonitorInfoW(MonitorFromWindow(hParent, MONITOR_DEFAULTTOPRIMARY), &mi)) {
        px = mi.rcWork.left + (mi.rcWork.right  - mi.rcWork.left - W) / 2;
        py = mi.rcWork.top  + (mi.rcWork.bottom - mi.rcWork.top  - H) / 2;
    }

    ULONG_PTR gdiToken = 0;
    GdiplusStartupInput gdiInput;
    GdiplusStartup(&gdiToken, &gdiInput, nullptr);

    HWND hDlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME | WS_EX_TOPMOST,
        L"MijiaPowerOptDlg",
        L"米家空调伴侣 - 设置",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        px, py, W, H,
        hParent, nullptr, hInst,
        &state   // 传给 WM_CREATE 的 CREATESTRUCT::lpCreateParams
    );

    if (!hDlg) { GdiplusShutdown(gdiToken); return false; }

    // 禁用父窗口（实现模态效果）
    if (hParent) EnableWindow(hParent, FALSE);
    ShowWindow(hDlg, SW_SHOW);
    UpdateWindow(hDlg);

    // 消息循环：只处理此对话框的消息，不 PostQuitMessage
    MSG msg{};
    while (!state.closed && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsWindow(hDlg)) break;
        if (!IsDialogMessageW(hDlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    // 如果窗口还活着（用户关闭了消息循环之外），强制销毁
    if (IsWindow(hDlg)) DestroyWindow(hDlg);
    DeleteGdi(&state);
    GdiplusShutdown(gdiToken);

    // 恢复父窗口
    if (hParent) {
        EnableWindow(hParent, TRUE);
        SetForegroundWindow(hParent);
    }

    return state.result;
}
