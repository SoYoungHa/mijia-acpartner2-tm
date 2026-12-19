// DashboardDlg.cpp - 图表 + 空调控制面板实现（纯Win32 + GDI+，无RC文件）
#include "pch.h"
#include "DashboardDlg.h"
#include "MijiaPowerPlugin.h"
#include "MiioDevice.h"
#include <commctrl.h>
#include <ole2.h>          // GDI+ 依赖 COM 类型(interface/PROPID 等)，WIN32_LEAN_AND_MEAN 会排除，需显式引入
#include <gdiplus.h>
#include <string>
#include <vector>
#include <cmath>
#include <algorithm>
#pragma comment(lib, "gdiplus.lib")
using namespace Gdiplus;

// ─── 控件 ID ───
#define IDC_BTN_CLOUD    2035
#define IDC_BTN_10M      2010
#define IDC_BTN_1H       2011
#define IDC_BTN_24H      2012
#define IDC_BTN_7D       2013
#define IDC_CLOUD_WEEK   2014
#define IDC_CLOUD_30     2015
#define IDC_CLOUD_MONTH  2016
static constexpr int CLOUD_WEEK=-7, CLOUD_30=-30, CLOUD_MONTH=-1;

#define IDC_BTN_POWER    2020
#define IDC_BTN_TDN      2021
#define IDC_STATIC_TEMP  2022
#define IDC_BTN_TUP      2023
#define IDC_COMBO_MODE   2024
#define IDC_COMBO_FAN    2025
#define IDC_BTN_SWING    2026
#define IDC_BTN_REFRESH  2027
#define IDC_BTN_DETECT   2028
#define IDC_BTN_DIAG     2029
#define IDC_STATIC_AC    2030
#define IDC_STATIC_ERR   2031

// 用于居中重定位的无 ID 静态标签（用 ID 才能 GetDlgItem）
#define IDC_STATIC_MODE_LABEL 2033
#define IDC_STATIC_FAN_LABEL  2034

static const wchar_t* MODE_LABELS[] = { L"自动", L"制冷", L"除湿", L"制热", L"送风" };
static const wchar_t* FAN_LABELS[]  = { L"自动", L"低", L"中", L"高" };

// ─── 单实例句柄 / 全局字体 / 主题 ───
static HWND   g_hDashboard = nullptr;
static HFONT  g_hFont = nullptr;      // 正文
static HFONT  g_hFontBig = nullptr;   // 温度大字
static HFONT  g_hFontTitle = nullptr; // 标题

struct Theme {
    bool dark;
    COLORREF bg, text, sub, grid, cardBorder;
    COLORREF btnFace, btnActive, btnHover;
    COLORREF danger;                     // 错误提示
    COLORREF powerLine, energyLine;   // 蓝青 / 橙
};
static Theme g_theme;
static HBRUSH g_hbrBg = nullptr;   // 静态控件背景刷（= 窗口背景色）

// 后台请求完成时投递的私有消息
#define WM_APP_AC_DONE (WM_APP + 1)
static const wchar_t* const HINT_TEMP = L"设定温度范围 16–30 ℃";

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
static void InitTheme() {
    g_theme.dark = IsSystemDark();
    if (g_theme.dark) {
        g_theme.bg = RGB(30,30,36);     g_theme.text = RGB(232,234,240); g_theme.sub = RGB(150,154,166);
        g_theme.grid = RGB(54,54,62);   g_theme.cardBorder = RGB(60,60,70);
        g_theme.btnFace = RGB(50,50,58);
        g_theme.btnActive = RGB(0,123,123); g_theme.btnHover = RGB(64,64,74);
        g_theme.powerLine = RGB(38,194,188); g_theme.energyLine = RGB(240,150,60);
        g_theme.danger = RGB(240,110,100);
    } else {
        g_theme.bg = RGB(244,245,247);  g_theme.text = RGB(28,30,36);   g_theme.sub = RGB(108,114,128);
        g_theme.grid = RGB(228,232,238);g_theme.cardBorder = RGB(216,222,230);
        g_theme.btnFace = RGB(255,255,255);
        g_theme.btnActive = RGB(0,121,117);  g_theme.btnHover = RGB(238,240,244);
        g_theme.powerLine = RGB(0,125,117); g_theme.energyLine = RGB(196,87,18);
        g_theme.danger = RGB(196,60,50);
    }
    if (g_hbrBg) DeleteObject(g_hbrBg);
    g_hbrBg = CreateSolidBrush(g_theme.btnFace);
}
// 标题栏跟随深浅色（系统深色时不再是一圈白框）
static void ApplyTitleBar(HWND hWnd) {
    HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
    if (!dwm) dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;
    typedef HRESULT(WINAPI* PFN_SetAttr)(HWND, DWORD, LPCVOID, DWORD);
    auto set = (PFN_SetAttr)GetProcAddress(dwm, "DwmSetWindowAttribute");
    if (!set) return;
    BOOL dark = g_theme.dark ? TRUE : FALSE;
    // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE（旧版系统为 19）
    if (FAILED(set(hWnd, 20, &dark, sizeof(dark)))) set(hWnd, 19, &dark, sizeof(dark));
}
static Color C(COLORREF c, int a = 255) {
    return Color((BYTE)a, GetRValue(c), GetGValue(c), GetBValue(c));
}

// ─── DPI 辅助 ───
static UINT GetWindowDpi(HWND hWnd) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 && hWnd) {
        typedef UINT(WINAPI* PFN)(HWND);
        auto pfn = (PFN)GetProcAddress(user32, "GetDpiForWindow");
        if (pfn) { UINT d = pfn(hWnd); if (d) return d; }
    }
    HDC dc = GetDC(hWnd);
    UINT d = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(hWnd, dc);
    return d ? d : 96;
}


// All dimensions, including chart insets, are in the same logical units.
struct Layout {
    float scale;
    int x, w, h;
    int px(int n) const { return (int)std::lround(n * scale); }
    int chartHeight() const { return (h - 274) / 2; }
};
static Layout Measure(HWND window) {
    RECT r{};
    GetClientRect(window, &r);
    float scale = std::min({GetWindowDpi(window)/96.f, r.right/760.f, r.bottom/550.f});
    if (scale <= 0) scale = 1;
    int w = std::min(1260, (int)(r.right/scale));
    return {scale, (r.right-(int)(w*scale))/2, w, (int)(r.bottom/scale)};
}

static HFONT MakeFont(int px, int weight) {
    return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
}

static void LayoutControls(HWND window) {
    auto l = Measure(window);
    int w = l.w;
    HFONT old = g_hFont, big = g_hFontBig, title = g_hFontTitle;
    g_hFont = MakeFont(l.px(14), FW_NORMAL);
    g_hFontBig = MakeFont(l.px(23), FW_BOLD);
    g_hFontTitle = MakeFont(l.px(17), FW_BOLD);
    auto place = [&](int id, int x, int y, int width, int height) {
        HWND child = GetDlgItem(window,id);
        SendMessageW(child, WM_SETFONT, (WPARAM)(id == IDC_STATIC_TEMP ? g_hFontBig : g_hFont), FALSE);
        // Do not copy pixels from siblings that temporarily overlap during resize.
        SetWindowPos(child,nullptr,l.x+l.px(x),l.px(y),l.px(x+width)-l.px(x),l.px(y+height)-l.px(y),
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS | SWP_NOREDRAW);
    };
    int step = (w-720)/4;
    place(IDC_BTN_POWER,38,119,100,36);
    place(IDC_BTN_TDN,150+step,119,36,36);
    place(IDC_STATIC_TEMP,186+step,119,80,36);
    place(IDC_BTN_TUP,266+step,119,36,36);
    place(IDC_STATIC_MODE_LABEL,314+2*step,119,38,36);
    place(IDC_COMBO_MODE,352+2*step,119,94,36);
    place(IDC_STATIC_FAN_LABEL,458+3*step,119,38,36);
    place(IDC_COMBO_FAN,496+3*step,119,90,36);
    place(IDC_BTN_SWING,w-138,119,100,36);
    place(IDC_STATIC_AC,142,76,w-480,30);
    place(IDC_BTN_CLOUD,w-322,76,94,30);
    place(IDC_BTN_REFRESH,w-216,76,72,30);
    place(IDC_BTN_DIAG,w-130,76,92,30);
    place(IDC_STATIC_ERR,38,163,w-76,24);
    for (int i=0;i<7;++i) place(IDC_BTN_10M+i,w-566+78*i,207,76,32);
    DeleteObject(old); DeleteObject(big); DeleteObject(title);
    // WS_CLIPCHILDREN excludes controls from the parent paint pass.
    RedrawWindow(window,nullptr,nullptr,RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

static void Panel(Graphics& g, int x, int y, int w, int h, int r, COLORREF fill, COLORREF edge) {
    GraphicsPath path;
    int d = 2*r;
    path.AddArc(x,y,d,d,180,90);
    path.AddArc(x+w-d,y,d,d,270,90);
    path.AddArc(x+w-d,y+h-d,d,d,0,90);
    path.AddArc(x,y+h-d,d,d,90,90);
    path.CloseFigure();
    SolidBrush brush(C(fill));
    Pen border(C(edge));
    g.FillPath(&brush,&path);
    g.DrawPath(&border,&path);
}

void CDashboardDlg::Show(HWND hParent, CMijiaPowerPlugin* plugin) {
    if (!plugin) return;
    if (g_hDashboard && IsWindow(g_hDashboard)) {
        if (IsIconic(g_hDashboard)) ShowWindow(g_hDashboard, SW_RESTORE);
        SetForegroundWindow(g_hDashboard);
        return;
    }
    InitTheme();
    HINSTANCE hInst = hParent ? (HINSTANCE)GetWindowLongPtrW(hParent, GWLP_HINSTANCE)
                              : GetModuleHandleW(NULL);

    static ATOM atom = 0;
    if (atom == 0) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DlgProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = nullptr;                 // 自绘背景
        wc.lpszClassName = L"MijiaDashboardWnd";
        wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
        atom = RegisterClassExW(&wc);
    }

    UINT dpi = GetWindowDpi(hParent ? hParent : nullptr);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hParent, MONITOR_DEFAULTTOPRIMARY), &mi);
    RECT work = mi.rcWork;
    int sw = work.right-work.left, sh = work.bottom-work.top;
    int W = std::min(sw, MulDiv(920,dpi,96));
    int H = std::min(sh, MulDiv(780,dpi,96));
    int px = work.left+(sw-W)/2, py = work.top+(sh-H)/2;

    Ctx* ctx = new Ctx();
    ctx->plugin = plugin;

    HWND hWnd = CreateWindowExW(WS_EX_APPWINDOW, L"MijiaDashboardWnd",
        L"米家空调伴侣 · 图表与控制",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        px, py, W, H, hParent, NULL, hInst, ctx);
    if (!hWnd) { delete ctx; return; }
    g_hDashboard = hWnd;
    ShowWindow(hWnd, SW_SHOW);
    SetForegroundWindow(hWnd);   // 确保激活，标题栏可正常拖动
    UpdateWindow(hWnd);
}

// ─── 初始化控件 ───
void CDashboardDlg::OnInitDialog(HWND hWnd, Ctx* ctx) {
    auto add = [&](int id, LPCWSTR text, LPCWSTR cls = L"BUTTON", DWORD style = BS_OWNERDRAW) {
        return CreateWindowExW(0,cls,text,WS_CHILD|WS_VISIBLE|WS_CLIPSIBLINGS|style,0,0,0,0,hWnd,
            (HMENU)(INT_PTR)id,(HINSTANCE)GetWindowLongPtrW(hWnd,GWLP_HINSTANCE),nullptr);
    };
    ctx->acEnabled = ConfigManager::Instance().Get().enableAcControl;
    ctx->hPower = add(IDC_BTN_POWER,L"开机");
    add(IDC_BTN_TDN,L"−");
    ctx->hTemp = add(IDC_STATIC_TEMP,L"--℃",L"STATIC",SS_CENTER|SS_CENTERIMAGE);
    add(IDC_BTN_TUP,L"+");
    add(IDC_STATIC_MODE_LABEL,L"模式",L"STATIC",SS_CENTERIMAGE);
    add(IDC_STATIC_FAN_LABEL,L"风速",L"STATIC",SS_CENTERIMAGE);
    ctx->hMode = add(IDC_COMBO_MODE,L"—");
    ctx->hFan = add(IDC_COMBO_FAN,L"—");
    ctx->hSwing = add(IDC_BTN_SWING,L"摆风 · 关");
    add(IDC_BTN_REFRESH,L"刷新");
    add(IDC_BTN_CLOUD,L"米家云同步");
    add(IDC_BTN_DIAG,L"测试通信");
    DWORD label = SS_LEFT|SS_CENTERIMAGE|SS_ENDELLIPSIS|SS_NOPREFIX;
    ctx->hAcStatus = add(IDC_STATIC_AC,L"",L"STATIC",label);
    ctx->hErr = add(IDC_STATIC_ERR,L"设定温度范围 16–30 ℃",L"STATIC",label);
    add(IDC_BTN_10M,L"10 分钟");
    add(IDC_BTN_1H,L"1 小时");
    add(IDC_BTN_24H,L"24 小时");
    add(IDC_BTN_7D,L"本地7天");
    add(IDC_CLOUD_WEEK,L"云端7天");
    add(IDC_CLOUD_30,L"云端30天");
    add(IDC_CLOUD_MONTH,L"按月 ▾");
    if (!ctx->acEnabled) {
        SetHint(ctx, L"提示：在插件“选项”中勾选“启用空调控制”后即可使用控制面板。", false);
    }

    LayoutControls(hWnd);
    UpdateAcUi(ctx);
    SetTimer(hWnd, 1, 2000, NULL);
}

// ─── 读取空调状态并更新 UI ───
void CDashboardDlg::RefreshAc(Ctx* ctx, bool userInitiated) {
    if (!ctx->acEnabled || ctx->busy) return;
    ctx->pendingRefresh = true;
    ctx->pendingUser = userInitiated;
    if (userInitiated) SetHint(ctx, L"正在读取设备状态…", false);
    auto plugin = ctx->plugin;
    RunAsync(GetParent(ctx->hTemp), ctx, [plugin](AcState& st) {
        return plugin->AcRefreshState(st);   // 返回值已包含开关状态
    });
}

// 网络请求放到后台线程，设备离线或响应慢时窗口不会被超时卡住
void CDashboardDlg::RunAsync(HWND hWnd, Ctx* ctx, const std::function<bool(AcState&)>& action) {
    if (ctx->busy) return;
    auto shared = std::make_shared<Ctx::Shared>();
    shared->state = ctx->ac;
    ctx->worker = shared;
    ctx->busy = true;
    UpdateAcUi(ctx);
    auto plugin = ctx->plugin;
    plugin->AcBeginCall();
    std::thread([hWnd, shared, plugin, action] {
        bool ok = false;
        try { ok = action(shared->state); } catch (...) {}
        std::lock_guard<std::mutex> lock(shared->mutex);
        shared->ok = ok;
        PostMessageW(hWnd, WM_APP_AC_DONE, 0, 0);
        plugin->AcEndCall();
    }).detach();
}

// 把设备状态拼成一行可读文字
static std::wstring FormatStatus(const AcState& ac) {
    std::wstring s = ac.power==1 ? L"开机" : ac.power==0 ? L"已关机" : L"未知";
    if (ac.mode >= 0) s += L" · " + std::wstring(MODE_LABELS[ac.mode]);
    if (ac.temp >= 0) s += L" · " + std::to_wstring(ac.temp) + L"℃";
    if (ac.fan  >= 0) s += L" · " + std::wstring(FAN_LABELS[ac.fan]) + L"风";
    if (ac.swing >= 0) s += ac.swing ? L" · 摆风开" : L" · 摆风关";
    return s;
}

void CDashboardDlg::SetHint(Ctx* ctx, const std::wstring& text, bool isError) {
    ctx->error = isError;
    SetWindowTextW(ctx->hErr, text.c_str());
    InvalidateRect(ctx->hErr, nullptr, TRUE);
}

void CDashboardDlg::OnAcDone(HWND hWnd, Ctx* ctx) {
    (void)hWnd;
    auto shared = ctx->worker;
    if (!shared) return;
    bool ok; AcState st;
    {
        std::lock_guard<std::mutex> lock(shared->mutex);
        ok = shared->ok;
        st = shared->state;
    }
    ctx->worker.reset();
    ctx->busy = false;
    ctx->ac = st;

    const bool wasRefresh = ctx->pendingRefresh;
    const bool byUser = ctx->pendingUser;
    if (wasRefresh) {
        const bool wasStale = ctx->stale;
        ctx->stale = !ok;
        if (ok) {
            if (byUser) SetHint(ctx, L"设备状态："+FormatStatus(ctx->ac), false);
            else if (wasStale) SetHint(ctx, HINT_TEMP, false);   // 恢复后撤掉过期提示
        } else {
            SetHint(ctx, byUser ? L"读取失败：设备未连接或通信错误"
                                : L"读取失败，显示的是上一次的状态", true);
        }
    } else {
        if (ok) SetHint(ctx, ctx->pendingText.empty() ? st.lastError : ctx->pendingText, false);
        else SetHint(ctx, st.lastError.empty() ? L"操作失败" : st.lastError, true);
    }
    UpdateAcUi(ctx);
    // 设置成功后再回读一次，界面以设备实际返回的状态为准
    if (!wasRefresh && ok) RefreshAc(ctx, false);
}

void CDashboardDlg::UpdateAcUi(Ctx* ctx) {
    if (ctx->ac.power == 1) SetWindowTextW(ctx->hPower, L"关机");
    else if (ctx->ac.power == 0) SetWindowTextW(ctx->hPower, L"开机");
    else SetWindowTextW(ctx->hPower, L"开机");

    if (ctx->ac.temp >= 0) {
        wchar_t buf[32]; swprintf_s(buf, L"%d℃", ctx->ac.temp);
        SetWindowTextW(ctx->hTemp, buf);
    } else SetWindowTextW(ctx->hTemp, L"--℃");

    SetWindowTextW(ctx->hMode,ctx->ac.mode>=0 && ctx->ac.mode<5 ? MODE_LABELS[ctx->ac.mode] : L"—");
    SetWindowTextW(ctx->hFan,ctx->ac.fan>=0 && ctx->ac.fan<4 ? FAN_LABELS[ctx->ac.fan] : L"—");

    if (ctx->ac.swing == 1) SetWindowTextW(ctx->hSwing, L"摆风 · 开");
    else if (ctx->ac.swing == 0) SetWindowTextW(ctx->hSwing, L"摆风 · 关");
    else SetWindowTextW(ctx->hSwing, L"摆风 · —");

    SetWindowTextW(ctx->hAcStatus,ctx->ac.power==1 ? L"已开机" : ctx->ac.power==0 ? L"已关机" : L"状态未知");
    HWND parent = GetParent(ctx->hTemp);
    // 指令执行期间暂时禁用控件，避免重复发送
    bool on = ctx->acEnabled && !ctx->busy;
    for (HWND h : { ctx->hPower, ctx->hMode, ctx->hFan, ctx->hSwing,
                    GetDlgItem(parent,IDC_BTN_TDN), GetDlgItem(parent,IDC_BTN_TUP),
                    GetDlgItem(parent,IDC_BTN_REFRESH), GetDlgItem(parent,IDC_BTN_DIAG) }) {
        if (h) EnableWindow(h,on);
    }
    if (on) {
        EnableWindow(GetDlgItem(parent,IDC_BTN_TDN),ctx->ac.temp<0 || ctx->ac.temp>16);
        EnableWindow(GetDlgItem(parent,IDC_BTN_TUP),ctx->ac.temp<30);
    }
}


static std::wstring Number(double value, int decimals) {
    wchar_t buf[64];
    swprintf_s(buf,L"%.*f",decimals,value);
    return buf;
}

static std::wstring Stamp(double ts, const wchar_t* fmt) {
    time_t t = (time_t)ts;
    tm local{};
    localtime_s(&local,&t);
    wchar_t buf[48]{};
    wcsftime(buf,48,fmt,&local);
    return buf;
}

// Calendar days are local midnights in the same China time zone as the cloud cache.
// A missing day is never counted as zero, and today's partial total stays visible.
template<class Label>
static void DrawDaily(HDC dc, const Layout& l, const CMijiaPowerPlugin::CloudHistory& cloud,
                      int range, const std::wstring& month, int hover, Label label) {
    const int w=l.w, left=84, right=w-48, top=413, bottom=l.h-57;
    auto& t=g_theme;
    auto now=std::time(nullptr);
    const auto today=Stamp((double)now,L"%Y%m%d");
    std::wstring selected=month.empty()?today.substr(0,6):month;
    std::wstring title=range==CLOUD_MONTH ? selected.substr(0,4)+L" 年 "+selected.substr(4)+L" 月" :
        range==CLOUD_WEEK ? L"最近 7 天" : L"最近 30 天";
    label(20,207,w-590,32,title,t.text,g_hFontTitle);
    if (cloud.days.empty()) {
        label(20,270,w-40,l.h-300,L"暂无米家记录，请点击上方「米家云同步」",t.sub,g_hFontTitle,DT_CENTER);
        return;
    }
    tm date{};
    localtime_s(&date,&now);
    date.tm_hour=12;
    date.tm_isdst=-1;
    if (range==CLOUD_MONTH) {
        date.tm_year=_wtoi(selected.substr(0,4).c_str())-1900;
        date.tm_mon=_wtoi(selected.substr(4).c_str())-1;
        date.tm_mday=1;
    } else date.tm_mday+=range+1;
    struct Day { std::wstring key, text; double value; };
    std::vector<Day> days;
    double sum=0, peak=0;
    int valid=0;
    for(int i=0;i<31;++i,++date.tm_mday) {
        auto ts=(double)std::mktime(&date);
        auto key=Stamp(ts,L"%Y%m%d");
        if(key>today || (range==CLOUD_MONTH && key.substr(0,6)!=selected)) break;
        auto it=cloud.days.find(key);
        double v=it==cloud.days.end()?-1:it->second;
        if(v>=0) { sum+=v; peak=std::max(peak,v); ++valid; }
        days.push_back({key,Stamp(ts,L"%m/%d"),v});
    }
    int n=(int)days.size();
    if(!n || !valid) {
        label(20,300,w-40,80,L"这个时段暂无云端用电记录",t.sub,g_hFontTitle,DT_CENTER);
        return;
    }
    auto valueFor=[&](const std::wstring& prefix) {
        double total=0;
        int count=0;
        for(const auto& kv:cloud.days)
            if(kv.first.compare(0,prefix.size(),prefix)==0) {total+=kv.second; ++count;}
        return count ? Number(total,2)+L" 度" : std::wstring(L"—");
    };
    tm prev{};
    localtime_s(&prev,&now);
    prev.tm_mday=0;
    auto lastMonth=Stamp((double)std::mktime(&prev),L"%Y%m");
    std::wstring names[]={L"今日",L"昨日",L"本月累计",L"上月合计"};
    std::wstring values[]={valueFor(today),valueFor(Stamp((double)now-86400,L"%Y%m%d")),
        valueFor(today.substr(0,6)),valueFor(lastMonth)};
    if(range==CLOUD_MONTH) {
        auto high=std::max_element(days.begin(),days.end(),
            [](const Day& a,const Day& b){ return a.value<b.value; });
        names[0]=L"已记录用电";
        names[1]=L"日均用电";
        names[2]=L"单日最高 · "+high->text;
        names[3]=cloud.rate>0?L"预估电费":L"有记录的天数";
        values[0]=Number(sum,2)+L" 度";
        values[1]=Number(sum/valid,2)+L" 度";
        values[2]=Number(peak,2)+L" 度";
        values[3]=cloud.rate>0?L"¥"+Number(sum*cloud.rate,2):std::to_wstring(valid)+L" 天";
    }
    int part=(w-40)/4;
    int step=(right-left)/n;
    auto mid=[&](int i){return left+(2*i+1)*(right-left)/(2*n);};
    int focus=hover<left || hover>right ? -1 : std::min(n-1,(hover-left)*n/(right-left));
    double interval=std::max(0.001,peak/4);
    double base=std::pow(10.,std::floor(std::log10(interval)));
    interval=std::ceil(interval/base)*base;
    int ticks=bottom-top<105 ? 2 : 4;
    {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.TranslateTransform((float)l.x,0);
        g.ScaleTransform(l.scale,l.scale);
        Panel(g,20,251,w-40,77,12,t.btnFace,t.cardBorder);
        Panel(g,20,340,w-40,l.h-356,12,t.btnFace,t.cardBorder);
        Pen grid(C(t.grid));
        for(int i=1;i<4;++i) g.DrawLine(&grid,20+i*part,266,20+i*part,313);
        for(int i=0;i<=ticks;++i) {
            int y=bottom-i*(bottom-top)/ticks;
            g.DrawLine(&grid,left,y,right,y);
        }
        int width=std::min(60,std::max(5,step*3/5));
        for(int i=0;i<n;++i) {
            int x=mid(i);
            auto v=days[i].value;
            if(i==focus) {
                SolidBrush shade(C(t.powerLine,22));
                g.FillRectangle(&shade,x-step/2,top,step,bottom-top);
            }
            COLORREF color=i==focus || days[i].key==today?t.energyLine:t.powerLine;
            if(v<0) {
                Pen missing(C(t.sub),1.5f);
                g.DrawLine(&missing,x-3,bottom-5,x+3,bottom-5);
                continue;
            }
            int height=std::max(2,(int)std::lround(v*(bottom-top)/(interval*4)));
            SolidBrush bar(C(color,i==focus?255:220));
            int x0=x-width/2, y0=bottom-height;
            int radius=std::min({6,width/3,height/2});
            if (radius<2) {
                g.FillRectangle(&bar,x0,y0,width,height);
            } else {
                GraphicsPath shape;
                int d=2*radius;
                shape.AddArc(x0,y0,d,d,180,90);
                shape.AddArc(x0+width-d,y0,d,d,270,90);
                shape.AddLine(x0+width,bottom,x0,bottom);
                shape.CloseFigure();
                g.FillPath(&bar,&shape);
            }
        }
    }
    for(int i=0;i<4;++i) {
        label(40+i*part,258,part-28,24,names[i],t.sub,g_hFont);
        label(40+i*part,281,part-25,39,values[i],i?t.text:t.energyLine,g_hFontBig);
    }
    auto amount=[&](double v) {
        if(v<0) return std::wstring(L"无记录");
        auto str=Number(v,3)+L" 度";
        if(cloud.rate>0) str+=L"   约 ¥"+Number(v*cloud.rate,2);
        return str;
    };
    label(38,345,195,29,L"米家每日用电 · 度",t.text,g_hFontTitle);
    std::wstring readout=focus<0?L"合计  "+amount(sum):days[focus].text+L"    "+amount(days[focus].value);
    label(239,345,w-279,29,readout,t.powerLine,g_hFontTitle,DT_RIGHT);
    auto info=std::to_wstring(valid)+L"/"+std::to_wstring(n)+L" 天有记录    日均 "+Number(sum/valid,3)+L" 度";
    if(cloud.rate>0) info+=L"    单价 ¥"+Number(cloud.rate,4)+L"/度";
    else info+=L"    可在米家云同步中设置电价";
    label(38,374,w-280,22,info,t.sub,g_hFont);
    label(w-250,374,210,22,L"同步于 "+Stamp((double)cloud.synced,L"%m/%d %H:%M"),t.sub,g_hFont,DT_RIGHT);
    int precision=std::max(0,-(int)std::floor(std::log10(interval)));
    for(int i=0;i<=ticks;++i)
        label(25,bottom-i*(bottom-top)/ticks-11,left-34,22,Number(interval*4*i/ticks,precision),t.sub,g_hFont,DT_RIGHT);
    int stride=std::max(1,(58+step-1)/step);
    for(int i=0;i<n;++i) {
        if(i==n-1 || (i%stride==0 && i+stride<=n-1))
            label(mid(i)-32,bottom+4,64,26,days[i].text,t.sub,g_hFont,DT_CENTER);
        if(n<=7 && days[i].value>=0 && bottom-top>125) {
            int y=bottom-(int)(days[i].value*(bottom-top)/(interval*4));
            bool inside=y-top<24;
            label(mid(i)-35,inside?y+2:y-24,70,22,Number(days[i].value,2),
                  inside?RGB(255,255,255):t.text,g_hFont,DT_CENTER);
        }
    }
}

void CDashboardDlg::DrawCharts(HWND window, Ctx* ctx) {
    PAINTSTRUCT ps;
    HDC dest = BeginPaint(window,&ps);
    RECT rc;
    GetClientRect(window,&rc);
    HDC dc = CreateCompatibleDC(dest);
    HBITMAP bitmap = CreateCompatibleBitmap(dest,rc.right,rc.bottom);
    auto old = SelectObject(dc,bitmap);
    auto l = Measure(window);
    int w = l.w, h = l.chartHeight();
    auto& t = g_theme;
    SetBkMode(dc,TRANSPARENT);
    auto label = [&](int x,int y,int width,int height,const std::wstring& str,
                     COLORREF color,HFONT font,UINT align=DT_LEFT) {
        RECT r{l.x+l.px(x),l.px(y),l.x+l.px(x+width),l.px(y+height)};
        SelectObject(dc,font);
        SetTextColor(dc,color);
        DrawTextW(dc,str.c_str(),-1,&r,align|DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX|DT_END_ELLIPSIS);
    };
    auto& cfg = ConfigManager::Instance().Get();
    bool online = ctx->plugin->IsConnected();
    COLORREF status = online ? t.powerLine : t.sub;
    {
        Graphics g(dc);
        g.Clear(C(t.bg));
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.TranslateTransform((float)l.x,0);
        g.ScaleTransform(l.scale,l.scale);
        Panel(g,20,64,w-40,130,14,t.btnFace,t.cardBorder);
        Panel(g,20,13,40,40,12,t.btnActive,t.btnActive);
        // Wall unit and airflow
        Pen white(Color::White,1.7f);
        g.DrawRectangle(&white,28,24,24,12);
        g.DrawLine(&white,31,32,49,32);
        for(int x : {34,40,46}) g.DrawLine(&white,x,39,x-2,43);
        SolidBrush dot(C(status));
        g.FillEllipse(&dot,73,42,7,7);
        Pen divider(C(t.cardBorder));
        g.DrawLine(&divider,w-176,16,w-176,51);
    }
    label(72,8,w-440,26,L"米家空调伴侣",t.text,g_hFontTitle);
    label(86,34,w-455,22,(online ? L"已连接   ·   " : L"未连接   ·   ")+cfg.deviceName,status,g_hFont);
    label(w-336,5,150,21,L"实时功率",t.sub,g_hFont);
    label(w-336,24,150,34,online ? Number(ctx->plugin->GetCurrentWatts(),1)+L" W" : L"—",t.powerLine,g_hFontBig);
    label(w-150,5,136,21,ctx->plugin->HasCloudToday()?L"今日 · 米家云端":L"今日 · 本地估算",t.sub,g_hFont);
    label(w-150,24,136,34,Number(ctx->plugin->GetTodayKwh(),2)+L" 度",t.energyLine,g_hFontBig);
    label(38,76,96,30,L"空调控制",t.text,g_hFontTitle);


    if (ctx->winSec<0) {
        DrawDaily(dc,l,ctx->plugin->CloudDays(),ctx->winSec,ctx->month,ctx->hover,label);
    } else {
        const auto& history = ctx->plugin->GetHistory();
        int win = ctx->winSec;
        auto data = win==600 ? history.GetRecentSamples(win) : history.GetLongSamples(win/3600);
        int left=94, right=w-64;
        std::vector<double> energy(data.size());
        double peak=0, duration=0;
        const double gap = std::max(win==600 ? 10. : 125.,3.*cfg.updateIntervalSec);
        for(size_t i=0;i<data.size();++i) {
            peak = std::max(peak,data[i].watts);
            if(!i) continue;
            double dt = data[i].timestamp-data[i-1].timestamp;
            energy[i]=energy[i-1];
            if(dt>0 && dt<=gap) {
                duration+=dt;
                energy[i]+=(data[i-1].watts+data[i].watts)*dt/7200000.;
            }
        }
        double start = data.empty()?0:data.front().timestamp;
        double span = data.empty()?0:data.back().timestamp-start;
        bool inspect = !data.empty() && ctx->hover>=left && ctx->hover<=right;
        size_t selected=0;
        if(inspect) {
            double target = start+span*(ctx->hover-left)/(right-left);
            for(size_t i=1;i<data.size();++i)
                if(std::abs(data[i].timestamp-target)<std::abs(data[selected].timestamp-target)) selected=i;
        }
        std::wstring hint = inspect ? Stamp(data[selected].timestamp,L"%m/%d  %H:%M:%S") :
            data.empty()? L"等待采样" : L"悬停查看读数";
        if (inspect || w<810) label(20,207,w-590,32,inspect?hint:L"用电趋势",t.text,inspect?g_hFont:g_hFontTitle);
        else {
            label(20,207,92,32,L"用电趋势",t.text,g_hFontTitle);
            label(115,207,w-690,32,hint,t.sub,g_hFont);
        }
        for(int row=0;row<2;++row) {
            int y=251+row*(h+10), top=y+54, bottom=y+h-32;
            COLORREF accent = row?t.energyLine:t.powerLine;
            double maxValue = row ? (energy.empty()?0:energy.back()) : peak;
            double step = std::max(row?.001:1.,maxValue/4);
            double base = pow(10.,floor(log10(step)));
            step = ceil(step/base)*base;
            int decimals = row ? std::max(0,-(int)floor(log10(step))) : 0;
            auto value = [&](size_t i){return row ? energy[i] : data[i].watts;};
            auto point = [&](size_t i){
                return PointF((float)(left+(right-left)*(data[i].timestamp-start)/std::max(1.,span)),
                    (float)(bottom-(bottom-top)*value(i)/(4*step)));
            };
            {
                Graphics g(dc);
                g.SetSmoothingMode(SmoothingModeAntiAlias);
                g.TranslateTransform((float)l.x,0);
                g.ScaleTransform(l.scale,l.scale);
                Panel(g,20,y,w-40,h,14,t.btnFace,t.cardBorder);
                SolidBrush ink(C(accent));
                g.FillEllipse(&ink,39,y+19,9,9);
                Pen grid(C(t.grid));
                for(int i=0;i<=4;++i) {
                    int gy=bottom-(bottom-top)*i/4;
                    g.DrawLine(&grid,left,gy,right,gy);
                }
                Pen line(C(accent),2.f);
                line.SetLineJoin(LineJoinRound);
                LinearGradientBrush fill(Point(left,top),Point(left,bottom+1),C(accent,78),C(accent,4));
                std::vector<PointF> pts;
                for(size_t i=0;i<data.size();++i) {
                    pts.push_back(point(i));
                    if(i+1<data.size() && data[i+1].timestamp-data[i].timestamp<=gap) continue;
                    int n=(int)pts.size();
                    if(n>1) {
                        pts.emplace_back(pts.back().X,(float)bottom);
                        pts.emplace_back(pts.front().X,(float)bottom);
                        g.FillPolygon(&fill,pts.data(),n+2);
                        g.DrawLines(&line,pts.data(),n);
                    } else g.FillEllipse(&ink,pts[0].X-2,pts[0].Y-2,4.f,4.f);
                    pts.clear();
                }
                if(!data.empty()) {
                    PointF p=point(inspect?selected:data.size()-1);
                    if(inspect) {
                        Pen guide(C(accent,175),1.f);
                        guide.SetDashStyle(DashStyleDash);
                        g.DrawLine(&guide,p.X,(float)top,p.X,(float)bottom);
                    }
                    SolidBrush halo(C(accent,45));
                    g.FillEllipse(&halo,p.X-7,p.Y-7,14.f,14.f);
                    g.FillEllipse(&ink,p.X-3,p.Y-3,6.f,6.f);
                }
            }
            label(57,y+7,140,32,row?L"本地累计 · 度":L"功率 · W",t.text,g_hFontTitle);
            if(data.empty()) {
                label(left,top-12,right-left,bottom-top+24,L"此时段暂无记录",t.sub,g_hFont,DT_CENTER);
                continue;
            }
            std::wstring summary;
            if(row) summary = L"有效采样 "+(duration>=3600 ? Number(duration/3600,1)+L" 小时" : Number(duration/60,1)+L" 分钟");
            else summary = L"采样峰值 "+Number(peak,1)+L" W";
            label(204,y+7,w-475,32,summary,t.sub,g_hFont);
            std::wstring reading = inspect ? L"" : row ? L"本地估算  " : L"末次采样  ";
            reading+=Number(value(inspect?selected:data.size()-1),row?3:1)+(row?L" 度":L" W");
            label(w-260,y+7,220,32,reading,accent,g_hFontTitle,DT_RIGHT);
            for(int i=0;i<=4;++i) {
                if(bottom-top<90 && i%2) continue;
                label(24,bottom-(bottom-top)*i/4-11,left-36,22,Number(i*step,decimals),t.sub,g_hFont,DT_RIGHT);
            }
            int ticks=std::min(6,(int)(span/((span<600)?1:60)));
            for(int i=0;i<=ticks;++i) {
                double u = ticks ? (double)i/ticks : 0;
                label(left+(int)((right-left)*u)-50,bottom+3,100,25,
                    Stamp(start+span*u,span>=86400?L"%m/%d %H:%M":span<600?L"%H:%M:%S":L"%H:%M"),t.sub,g_hFont,DT_CENTER);
            }
        }
    }
    BitBlt(dest,0,0,rc.right,rc.bottom,dc,0,0,SRCCOPY);
    SelectObject(dc,old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(window,&ps);
}

static const int ranges[]={600,3600,86400,604800,CLOUD_WEEK,CLOUD_30,CLOUD_MONTH};
static void DrawButton(LPDRAWITEMSTRUCT dis,int win) {
    int id=dis->CtlID;
    bool tab=id>=IDC_BTN_10M && id<=IDC_CLOUD_MONTH;
    bool active=tab ? ranges[id-IDC_BTN_10M]==win : id==IDC_BTN_POWER;
    bool disabled=dis->itemState&ODS_DISABLED;
    auto& t=g_theme;
    RECT r=dis->rcItem;
    HWND parent=GetParent(dis->hwndItem);
    auto l=Measure(parent);
    COLORREF bg=tab?t.bg:t.btnFace;
    COLORREF face=disabled?t.grid:active?t.btnActive:tab?t.bg:t.btnHover;
    if(dis->itemState&ODS_SELECTED) face=t.powerLine;
    {
        Graphics g(dis->hDC);
        g.Clear(C(bg));
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        Panel(g,1,1,r.right-3,r.bottom-3,l.px(8),face,face);
    }
    if(id==IDC_COMBO_MODE || id==IDC_COMBO_FAN) {
        Graphics g(dis->hDC);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        Pen arrow(C(t.sub),1.6f*l.scale);
        int x=r.right-l.px(17), y=r.bottom/2;
        g.DrawLine(&arrow,x-l.px(4),y-l.px(2),x,y+l.px(2));
        g.DrawLine(&arrow,x,y+l.px(2),x+l.px(4),y-l.px(2));
        r.right-=l.px(17);
    }
    wchar_t text[64];
    GetWindowTextW(dis->hwndItem,text,64);
    auto old=SelectObject(dis->hDC,(id==IDC_BTN_TUP || id==IDC_BTN_TDN)?g_hFontTitle:g_hFont);
    SetBkMode(dis->hDC,TRANSPARENT);
    SetTextColor(dis->hDC,disabled?t.sub:active?RGB(255,255,255):t.text);
    DrawTextW(dis->hDC,text,-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    SelectObject(dis->hDC,old);
    r=dis->rcItem;
    if(dis->itemState&ODS_FOCUS) { InflateRect(&r,-4,-4); DrawFocusRect(dis->hDC,&r); }
}

void CDashboardDlg::OnTimer(HWND hWnd, Ctx* ctx) {
    // 重绘图表区（跟随窗口宽度）
    RECT crc; GetClientRect(hWnd, &crc);
    InvalidateRect(hWnd, &crc, FALSE);
    // 每 10 秒回读一次设备状态：用遥控器或手机改了空调，面板也会跟上
    if (ctx->acEnabled && !ctx->busy && ++ctx->ticks % 5 == 0) RefreshAc(ctx, false);
}

// ─── 窗口过程 ───
LRESULT CALLBACK CDashboardDlg::DlgProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Ctx* ctx = nullptr;
    if (msg == WM_CREATE) {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lParam;
        ctx = (Ctx*)cs->lpCreateParams;
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, (LONG_PTR)ctx);
        // GDI+ 启动
        GdiplusStartupInput si; ULONG_PTR tok = 0;
        GdiplusStartup(&tok, &si, NULL);
        SetPropW(hWnd, L"GTOK", (HANDLE)tok);
        OnInitDialog(hWnd, ctx);
        ApplyTitleBar(hWnd);
        RefreshAc(ctx, false);
        return 0;
    }
    ctx = (Ctx*)GetWindowLongPtrW(hWnd, GWLP_USERDATA);

    switch (msg) {
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLORSTATIC: {
        HDC dc=(HDC)wParam;
        HWND ctrl=(HWND)lParam;
        SetTextColor(dc,(ctrl==ctx->hTemp?g_theme.text:ctrl==ctx->hErr && ctx->error?g_theme.danger:g_theme.sub));
        SetBkColor(dc,g_theme.btnFace);
        return (LRESULT)g_hbrBg;
    }
    case WM_DRAWITEM:
        if(ctx) DrawButton((LPDRAWITEMSTRUCT)lParam,ctx->winSec);
        return TRUE;
    case WM_COMMAND: {
        if (!ctx) break;
        int id = LOWORD(wParam);
        auto plugin = ctx->plugin;
        // 发送一条指令：先提示“正在发送”，完成后在 OnAcDone 里显示结果
        auto Send = [&](const wchar_t* waiting, const wchar_t* done,
                        const std::function<bool(AcState&)>& action) {
            ctx->pendingRefresh = false;
            ctx->pendingText = done;
            SetHint(ctx, waiting, false);
            RunAsync(hWnd, ctx, action);
        };
        if (id == IDC_BTN_CLOUD) {
            if (!plugin->LaunchCloud(true))
                SetHint(ctx,L"无法打开云同步，请检查设备 IP 和云同步组件",true);
            return 0;
        }
        if (id >= IDC_BTN_10M && id <= IDC_CLOUD_MONTH) {
            if (id==IDC_CLOUD_MONTH) {
                auto cloud=plugin->CloudDays();
                std::vector<std::wstring> months;
                for (auto it=cloud.days.rbegin(); it!=cloud.days.rend(); ++it) {
                    auto month=it->first.substr(0,6);
                    if (months.empty() || months.back()!=month) months.push_back(month);
                }
                if (!months.empty()) {
                    HMENU menu=CreatePopupMenu();
                    if (!menu) return 0;
                    for (size_t i=0;i<months.size();++i) {
                        const auto& m=months[i];
                        std::wstring name=m.substr(0,4)+L" 年 "+m.substr(4)+L" 月";
                        AppendMenuW(menu,MF_STRING|(m==ctx->month?MF_CHECKED:0),i+1,name.c_str());
                    }
                    RECT r;
                    GetWindowRect(GetDlgItem(hWnd,id),&r);
                    int n=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTALIGN,r.right,r.bottom,0,hWnd,nullptr);
                    DestroyMenu(menu);
                    if (!n || !IsWindow(hWnd)) return 0;
                    ctx->month=months[n-1];
                }
            }
            ctx->winSec=ranges[id-IDC_BTN_10M];
            ctx->hover=-1;
            RedrawWindow(hWnd,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN);
        } else if (ctx->busy) {
            // 有指令正在执行，忽略新的点击
        } else if (id == IDC_BTN_POWER) {
            bool on = (ctx->ac.power != 1);
            Send(L"正在发送指令…", on ? L"已发送开机指令" : L"已发送关机指令",
                 [plugin,on](AcState& st) { return plugin->AcSetPower(on, st); });
        } else if (id == IDC_BTN_TDN) {
            int t = ctx->ac.temp; if (t < 0) t = 26; if (t > 16) t--;
            Send(L"正在发送指令…", L"温度已设置",
                 [plugin,t](AcState& st) { return plugin->AcSetTemp(t, st); });
        } else if (id == IDC_BTN_TUP) {
            int t = ctx->ac.temp; if (t < 0) t = 26; if (t < 30) t++;
            Send(L"正在发送指令…", L"温度已设置",
                 [plugin,t](AcState& st) { return plugin->AcSetTemp(t, st); });
        } else if (id == IDC_BTN_SWING) {
            int s = (ctx->ac.swing == 1) ? 0 : 1;
            Send(L"正在发送指令…", L"摆风已设置",
                 [plugin,s](AcState& st) { return plugin->AcSetSwing(s, st); });
        } else if (id == IDC_COMBO_MODE || id == IDC_COMBO_FAN) {
            bool mode = id == IDC_COMBO_MODE;
            int current = mode ? ctx->ac.mode : ctx->ac.fan;
            HMENU menu = CreatePopupMenu();
            if (!menu) return 0;
            for (int i=0;i<(mode?5:4);++i)
                AppendMenuW(menu,MF_STRING | (i==current?MF_CHECKED:0),i+1,
                            mode ? MODE_LABELS[i] : FAN_LABELS[i]);
            RECT r;
            GetWindowRect(GetDlgItem(hWnd,id),&r);
            int choice = TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY,r.left,r.bottom,0,hWnd,nullptr);
            DestroyMenu(menu);
            if (!choice || choice-1==current || !IsWindow(hWnd) || ctx->busy) return 0;
            if (mode)
                Send(L"正在发送指令…", L"模式已设置",
                     [plugin,choice](AcState& st) { return plugin->AcSetMode(choice-1, st); });
            else
                Send(L"正在发送指令…", L"风速已设置",
                     [plugin,choice](AcState& st) { return plugin->AcSetFan(choice-1, st); });
        } else if (id == IDC_BTN_REFRESH) {
            RefreshAc(ctx, true);
        } else if (id == IDC_BTN_DIAG) {
            Send(L"正在测试通信…", L"",
                 [plugin](AcState& st) {
                     if (!plugin->AcRefreshState(st)) return false;
                     st.lastError = L"通信正常，状态读取成功";
                     return true;
                 });
        }
        break;
    }
    case WM_APP_AC_DONE:
        if (ctx) OnAcDone(hWnd, ctx);
        return 0;
    case WM_TIMER:
        if (ctx) OnTimer(hWnd, ctx);
        break;
    case WM_SETTINGCHANGE:
        // 运行中切换系统深浅色，面板立即跟随
        if (lParam && wcscmp((const wchar_t*)lParam,L"ImmersiveColorSet")==0 && ctx) {
            InitTheme();
            ApplyTitleBar(hWnd);
            LayoutControls(hWnd);
        }
        break;
    case WM_GETMINMAXINFO: {
        auto info=(MINMAXINFO*)lParam;
        // 最小尺寸随 DPI 缩放，高分屏上缩到最小时界面不会挤成一团
        UINT dpi=GetWindowDpi(hWnd);
        info->ptMinTrackSize={MulDiv(640,dpi,96),MulDiv(510,dpi,96)};
        return 0;
    }
    case WM_DPICHANGED: {
        auto r=(RECT*)lParam;
        SetWindowPos(hWnd,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);
        LayoutControls(hWnd);
        return 0;
    }
    case WM_SIZE:
        if(ctx && wParam!=SIZE_MINIMIZED) {
            ctx->hover=-1;
            LayoutControls(hWnd);
            InvalidateRect(hWnd,NULL,FALSE);
        }
        break;
    case WM_MOUSEMOVE:
    case WM_MOUSELEAVE:
        if(ctx) {
            auto l=Measure(hWnd);
            int x=(int)(((short)LOWORD(lParam)-l.x)/l.scale);
            int y=(int)((short)HIWORD(lParam)/l.scale);
            if (msg==WM_MOUSELEAVE || (ctx->winSec<0 ?
                (y<413 || y>l.h-57 || x<84 || x>l.w-48) :
                (y<251 || x<94 || x>l.w-64))) x=-1;
            if(ctx->hover!=x) {
                if(ctx->hover<0) {
                    TRACKMOUSEEVENT e{sizeof(e),TME_LEAVE,hWnd,0};
                    TrackMouseEvent(&e);
                }
                ctx->hover=x;
                InvalidateRect(hWnd,NULL,FALSE);
            }
        }
        break;
    case WM_PAINT:
        if (ctx) DrawCharts(hWnd, ctx);
        else { PAINTSTRUCT ps; BeginPaint(hWnd,&ps); EndPaint(hWnd,&ps); }
        break;
    case WM_CLOSE:
        DestroyWindow(hWnd);
        return 0;
    case WM_DESTROY: {
        KillTimer(hWnd, 1);
        ULONG_PTR tok = (ULONG_PTR)GetPropW(hWnd, L"GTOK");
        if (tok) GdiplusShutdown(tok);
        RemovePropW(hWnd, L"GTOK");
        g_hDashboard = nullptr;
        SetWindowLongPtrW(hWnd,GWLP_USERDATA,0);
        DeleteObject(g_hFont); DeleteObject(g_hFontBig); DeleteObject(g_hFontTitle);
        g_hFont=g_hFontBig=g_hFontTitle=nullptr;
        DeleteObject(g_hbrBg); g_hbrBg=nullptr;
        delete ctx;
        return 0;
    }
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}
