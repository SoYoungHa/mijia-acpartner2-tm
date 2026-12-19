// DashboardDlg.h - 图表 + 空调控制面板（纯Win32，无RC文件）
#pragma once
#include "pch.h"
#include "resource.h"
#include "MijiaPowerPlugin.h"   // AcState / CMijiaPowerPlugin 完整定义
#include <functional>
#include <memory>
#include <mutex>
#include <string>

class CDashboardDlg {
public:
    // 显示/激活面板（单实例）。hParent 为 TrafficMonitor 传入的窗口句柄。
    static void Show(HWND hParent, CMijiaPowerPlugin* plugin);

private:
    struct Ctx {
        CMijiaPowerPlugin* plugin = nullptr;
        AcState             ac;
        int                 winSec = 3600;   // 当前图表时间窗（秒）
        std::wstring        month; // YYYYMM
        int                 hover = -1;
        bool                acEnabled = false;
        bool                busy = false;       // 有指令正在后台执行
        bool                stale = false;     // 最近一次读取失败，界面显示的是旧状态
        bool                error = false;     // 提示行当前显示的是错误
        bool                pendingRefresh = false;   // 进行中的是读取而非设置
        bool                pendingUser = false;      // 读取由用户点击“刷新”触发
        int                 ticks = 0;
        std::wstring        pendingText;      // 设置成功后显示的提示

        // 后台线程与界面线程之间交换结果；由线程共享持有，窗口先关闭也不会悬空
        struct Shared {
            std::mutex mutex;
            bool ok = false;
            AcState state;
        };
        std::shared_ptr<Shared> worker;       // 进行中的请求，为空表示空闲

        // 控件句柄
        HWND hAcStatus = nullptr;
        HWND hErr = nullptr;
        HWND hTemp = nullptr;
        HWND hPower = nullptr;
        HWND hMode = nullptr;
        HWND hFan = nullptr;
        HWND hSwing = nullptr;
    };

    static LRESULT CALLBACK DlgProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static void OnInitDialog(HWND hWnd, Ctx* ctx);
    static void OnTimer(HWND hWnd, Ctx* ctx);
    static void RefreshAc(Ctx* ctx, bool userInitiated);   // 后台读取设备状态
    static void RunAsync(HWND hWnd, Ctx* ctx,
                         const std::function<bool(AcState&)>& action);  // 后台执行指令，完成后发 WM_APP_AC_DONE
    static void OnAcDone(HWND hWnd, Ctx* ctx);             // 后台请求完成
    static void SetHint(Ctx* ctx, const std::wstring& text, bool isError);
    static void UpdateAcUi(Ctx* ctx);                // 根据 ctx->ac 刷新控件文字
    static void DrawCharts(HWND hWnd, Ctx* ctx);     // 重绘两张图
};
