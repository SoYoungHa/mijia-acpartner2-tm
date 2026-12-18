// DashboardDlg.h - 图表 + 空调控制面板（纯Win32，无RC文件）
#pragma once
#include "pch.h"
#include "resource.h"
#include "MijiaPowerPlugin.h"   // AcState / CMijiaPowerPlugin 完整定义

class CDashboardDlg {
public:
    // 显示/激活面板（单实例）。hParent 为 TrafficMonitor 传入的窗口句柄。
    static void Show(HWND hParent, CMijiaPowerPlugin* plugin);

private:
    struct Ctx {
        CMijiaPowerPlugin* plugin = nullptr;
        AcState             ac;
        int                 winSec = 3600;   // 当前图表时间窗（秒）
        int                 hover = -1;
        bool                acEnabled = false;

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
    static void RefreshAc(Ctx* ctx);                 // 读取空调状态 -> 更新 UI
    static void UpdateAcUi(Ctx* ctx);                // 根据 m_ac 刷新控件文字
    static void DrawCharts(HWND hWnd, Ctx* ctx);     // 重绘两张图
};
