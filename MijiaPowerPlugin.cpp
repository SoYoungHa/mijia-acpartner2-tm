// MijiaPowerPlugin.cpp - 插件主类实现
#include "pch.h"
#include "MijiaPowerPlugin.h"
#include "OptionsDlg.h"
#include "DashboardDlg.h"
#include <sstream>
#include <iomanip>

// ═══════════════════════════════════════════════
// DLL 导出入口
// ═══════════════════════════════════════════════
static CMijiaPowerPlugin* g_pluginInstance = nullptr;

extern "C" __declspec(dllexport)
ITMPlugin* TMPluginGetInstance() {
    if (!g_pluginInstance) {
        g_pluginInstance = new CMijiaPowerPlugin();
    }
    return g_pluginInstance;
}

CMijiaPowerPlugin* MijiaPluginInstance() {
    return g_pluginInstance;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    switch (reason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);
        break;
    case DLL_PROCESS_DETACH:
        // 注意：不要在这里 delete 插件实例。
        // DLL_PROCESS_DETACH 阶段调用 join() 会因 loader lock 导致死锁崩溃。
        if (g_pluginInstance) {
            g_pluginInstance->Shutdown();
            g_pluginInstance = nullptr;
        }
        break;
    }
    return TRUE;
}

// ═══════════════════════════════════════════════
// CPowerItem 实现
// ═══════════════════════════════════════════════
const wchar_t* CPowerItem::GetItemName() const {
    return L"米家插座功率";
}

const wchar_t* CPowerItem::GetItemLableText() const {
    auto& cfg = ConfigManager::Instance().Get();
    if (cfg.showLabel)
        m_labelText = L"功率:";
    else
        m_labelText = L"";
    return m_labelText.c_str();
}

const wchar_t* CPowerItem::GetItemValueText() const {
    if (!m_plugin) { m_valueText = L"--"; return m_valueText.c_str(); }

    if (!m_plugin->IsConnected()) {
        auto& cfg = ConfigManager::Instance().Get();
        if (cfg.deviceIp.empty())
            m_valueText = L"未配置";
        else
            m_valueText = L"连接中...";
        return m_valueText.c_str();
    }

    double watts = m_plugin->GetCurrentWatts();
    auto& cfg = ConfigManager::Instance().Get();

    std::wostringstream oss;
    oss << std::fixed << std::setprecision(cfg.decimalPlaces) << watts;
    if (cfg.showUnit) oss << L"W";
    m_valueText = oss.str();
    return m_valueText.c_str();
}

// 任务栏内联功率迷你图：将当前功率归一化到 0..1（按 0~3000W 量程）
float CPowerItem::GetResourceUsageGraphValue() const {
    if (!m_plugin) return 0.0f;
    double w = m_plugin->GetCurrentWatts();
    float v = (float)(w / 3000.0);
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    return v;
}

int CPowerItem::OnMouseEvent(MouseEventType type, int x, int y, void* hWnd, int flag) {
    if (type == MT_DBCLICKED && m_plugin) {
        m_plugin->OpenDashboard((HWND)hWnd);
        return 1;
    }
    return 0;
}

// ═══════════════════════════════════════════════
// CEnergyItem 实现（今日用电量，本地按功率积分估算）
// ═══════════════════════════════════════════════
const wchar_t* CEnergyItem::GetItemName() const {
    return L"今日用电";
}

const wchar_t* CEnergyItem::GetItemLableText() const {
    auto& cfg = ConfigManager::Instance().Get();
    m_labelText = cfg.showLabel ? L"用电:" : L"";
    return m_labelText.c_str();
}

const wchar_t* CEnergyItem::GetItemValueText() const {
    if (!m_plugin || (!m_plugin->IsConnected() && !m_plugin->HasCloudToday())) {
        m_valueText = L"--";
        return m_valueText.c_str();
    }
    std::wostringstream oss;
    oss << std::fixed << std::setprecision(2) << m_plugin->GetTodayKwh() << L"度";
    m_valueText = oss.str();
    return m_valueText.c_str();
}

// ═══════════════════════════════════════════════
// CMijiaPowerPlugin 实现
// ═══════════════════════════════════════════════
CMijiaPowerPlugin::CMijiaPowerPlugin() {
    m_powerItem.SetPlugin(this);
    m_energyItem.SetPlugin(this);
}

CMijiaPowerPlugin::~CMijiaPowerPlugin() {
    // 析构在普通线程上调用（不在 loader lock），join 是安全的
    m_stopFlag = true;
    if (m_sampleThread.joinable())
        m_sampleThread.join();
    // 等待控制面板发出的在途请求返回（最多约 6 秒，即一次网络超时）
    for (int i = 0; m_acCalls && i < 600; ++i) Sleep(10);
    // 保存今日用电量与历史记录
    auto& cfg = ConfigManager::Instance().Get();
    cfg.energyTodayWh = m_todayWh.load();
    cfg.energyDate = m_energyDate;
    ConfigManager::Instance().Save();
    if (cfg.enableRecording) {
        m_history.SaveToFile(ConfigManager::Instance().GetHistoryFilePath());
    }
}

// API v7：主程序在加载插件后调用此函数，传入 ITrafficMonitor*
void CMijiaPowerPlugin::OnInitialize(ITrafficMonitor* pApp) {
    m_pTM = pApp;
    // 注意：此时配置目录可能还未通过 OnExtenedInfo 传入。
    // 不在这里加载配置，等 OnExtenedInfo(EI_CONFIG_DIR) 时再初始化。
    // 但为了兼容老版本（未调用 OnInitialize），我们在 StartSampling 里做懒加载。
}

// 主程序通过此函数传入扩展信息，包括配置目录（EI_CONFIG_DIR）
void CMijiaPowerPlugin::OnExtenedInfo(ExtendedInfoIndex index, const wchar_t* data) {
    if (index == EI_CONFIG_DIR && data && data[0] != L'\0') {
        if (!m_initialized) {
            m_initialized = true;
            ConfigManager::Instance().SetConfigDir(data);
            ConfigManager::Instance().Load();
            MiioDevice::SetDebugLogPath(ConfigManager::Instance().GetConfigDir() + L"\\MijiaPower_debug.log");

            auto& cfg = ConfigManager::Instance().Get();
            if (cfg.enableRecording) {
                m_history.LoadFromFile(ConfigManager::Instance().GetHistoryFilePath());
            }

            InitEnergy();   // 从配置恢复今日用电（跨天则清零）

            // 启动采样线程
            StartSampling();
        }
    }
}

void CMijiaPowerPlugin::StartSampling() {
    if (!m_sampleThread.joinable()) {
        m_sampleThread = std::thread(&CMijiaPowerPlugin::SampleLoop, this);
    }
}

void CMijiaPowerPlugin::SampleLoop() {
    ReadCloud();
    LaunchCloud(false);
    auto nextSync = std::chrono::steady_clock::now() + std::chrono::minutes(15);
    // 首次连接
    ConnectDevice();

    int elapsed = 0;
    while (!m_stopFlag) {
        Sleep(1000);
        elapsed++;
        ReadCloud();
        if (std::chrono::steady_clock::now() >= nextSync) {
            LaunchCloud(false);
            nextSync = std::chrono::steady_clock::now() + std::chrono::minutes(15);
        }

        auto& cfg = ConfigManager::Instance().Get();
        int interval = cfg.updateIntervalSec;
        if (interval < 1) interval = 1;

        if (elapsed >= interval) {
            elapsed = 0;

            // 尝试读取功率
            std::unique_lock<std::mutex> lock(m_deviceMutex);
            bool sampled = false;
            if (!m_device) {
                // 尝试重连
                if (!cfg.deviceIp.empty() && !cfg.deviceToken.empty()) {
                    char ip[256], token[256];
                    WideCharToMultiByte(CP_ACP, 0, cfg.deviceIp.c_str(),    -1, ip,    256, NULL, NULL);
                    WideCharToMultiByte(CP_ACP, 0, cfg.deviceToken.c_str(), -1, token, 256, NULL, NULL);
                    try {
                        auto dev = std::make_unique<MiioDevice>(ip, token, 5000);
                        double w = 0;
                        if (dev->GetPower(w)) {
                            m_device   = std::move(dev);
                            m_connected = true;
                            m_currentWatts = w;
                            sampled = true;
                        }
                    } catch (...) {}
                }
            } else {
                // 已连接，读取数据
                double w = 0;
                if (m_device->GetPower(w)) {
                    m_connected    = true;
                    m_currentWatts = w;
                    sampled = true;
                    UpdateEnergy(w, interval);   // 今日用电量按功率积分
                } else {
                    // 连接失效，重置
                    m_device.reset();
                    m_connected = false;
                }
            }
            lock.unlock();
            if (sampled && cfg.enableRecording) {
                m_history.AddSample(m_currentWatts.load());
                // TrafficMonitor 退出时不会等待采样线程，运行中就要保存。
                m_history.SaveToFile(ConfigManager::Instance().GetHistoryFilePath(), false);
            }
        }
    }

    // 线程退出前保存历史
    auto& cfg = ConfigManager::Instance().Get();
    if (cfg.enableRecording) {
        m_history.SaveToFile(ConfigManager::Instance().GetHistoryFilePath());
    }
}

void CMijiaPowerPlugin::ConnectDevice() {
    auto& cfg = ConfigManager::Instance().Get();
    if (cfg.deviceIp.empty() || cfg.deviceToken.empty()) return;

    char ip[256], token[256];
    WideCharToMultiByte(CP_ACP, 0, cfg.deviceIp.c_str(),    -1, ip,    256, NULL, NULL);
    WideCharToMultiByte(CP_ACP, 0, cfg.deviceToken.c_str(), -1, token, 256, NULL, NULL);

    try {
        std::lock_guard<std::mutex> lock(m_deviceMutex);
        auto dev = std::make_unique<MiioDevice>(ip, token, 5000);
        double w = 0;
        if (dev->GetPower(w)) {
            m_device   = std::move(dev);
            m_connected = true;
            m_currentWatts = w;
        }
    } catch (...) {}
}

void CMijiaPowerPlugin::DisconnectDevice() {
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    m_device.reset();
    m_connected = false;
}

double CMijiaPowerPlugin::GetCurrentWatts() const {
    return m_currentWatts.load();
}

std::wstring CMijiaPowerPlugin::TodayStr() {
    std::time_t t = std::time(nullptr);
    std::tm lt{};
    localtime_s(&lt, &t);
    wchar_t buf[16];
    wcsftime(buf, 16, L"%Y%m%d", &lt);
    return buf;
}

namespace {
std::wstring CloudRoot() {
    wchar_t dir[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(dir) + L"\\MijiaPower\\" : L"";
}
}

bool CMijiaPowerPlugin::LaunchCloud(bool interactive) const {
    const auto root = CloudRoot();
    const auto ip = ConfigManager::Instance().Get().deviceIp;
    if (root.empty() || ip.empty() || ip.find_first_not_of(L"0123456789.") != std::wstring::npos)
        return false;
    if (!interactive && (GetFileAttributesW((root+L"account.dpapi").c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW((root+L"device.json").c_str()) == INVALID_FILE_ATTRIBUTES)) return false;
    auto exe = root + L"runtime\\Scripts\\pythonw.exe";
    auto script = root + L"sync.py";
    if (GetFileAttributesW(script.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    std::wstring cmd = L"\"" + exe + L"\" -I \"" + script +
                       (interactive ? L"\" --panel " : L"\" --sync ") + ip;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), &cmd[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, root.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool CMijiaPowerPlugin::HasCloudToday() const {
    const auto stamp = m_cloudTime.load();
    const auto now = std::time(nullptr);
    if (stamp <= 0 || stamp > now || now-stamp > 1800) return false;
    tm day{};
    localtime_s(&day, &stamp);
    wchar_t date[16]{};
    wcsftime(date,16,L"%Y%m%d",&day);
    return TodayStr()==date && m_cloudKwh.load() >= 0;
}

double CMijiaPowerPlugin::GetTodayKwh() const {
    const double cloud = m_cloudKwh.load();
    return cloud >= 0 && HasCloudToday() ? cloud : m_todayWh.load()/1000.;
}

void CMijiaPowerPlugin::ReadCloud() {
    const auto root = CloudRoot();
    const auto file = root + L"energy.ini";
    CloudHistory cloud;
    bool complete = true;
    const auto address = ConfigManager::Instance().Get().deviceIp;
    auto modified=[](const std::wstring& path) -> ULONGLONG {
        WIN32_FILE_ATTRIBUTE_DATA attr{};
        if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&attr)) return 0;
        return (static_cast<ULONGLONG>(attr.ftLastWriteTime.dwHighDateTime)<<32)
            | attr.ftLastWriteTime.dwLowDateTime;
    };
    auto revision=std::make_tuple(address,TodayStr(),modified(file),modified(root+L"rate.txt"));
    if(revision==m_cloudRevision) return;
    if (!root.empty() && !address.empty()) {
        std::ifstream input(file.c_str());
        std::string line;
        bool matched = false;
        while (std::getline(input,line)) {
            auto pos = line.find('=');
            if (pos == std::string::npos) continue;
            std::wstring key(line.begin(),line.begin()+pos);
            std::string raw = line.substr(pos+1);
            if (key==L"ip") {
                matched = address == std::wstring(raw.begin(),raw.end());
                continue;
            }
            std::istringstream value(raw);
            value.imbue(std::locale::classic());
            if (key==L"synced") value >> cloud.synced;
            else if (key.size()==8 && key.find_first_not_of(L"0123456789")==std::wstring::npos) {
                double n;
                if ((value>>n) && value.eof() && n>=0 && n<=150) cloud.days[key]=n;
            }
        }
        if (!input.eof() && std::get<2>(revision)) complete=false;
        if (!matched || cloud.synced<=0) cloud = {};
        std::ifstream price((root+L"rate.txt").c_str());
        price.imbue(std::locale::classic());
        double rate;
        if ((price>>rate) && rate>0 && rate<=100) cloud.rate=rate;
        if (!price && std::get<3>(revision)) complete=false;
    }
    if (complete) m_cloudRevision=revision;
    const auto it = cloud.days.find(TodayStr());
    m_cloudKwh = it==cloud.days.end() ? -1 : it->second;
    m_cloudTime = cloud.synced;
    std::lock_guard<std::mutex> guard(m_cloudLock);
    m_cloudHistory = std::move(cloud);
}

void CMijiaPowerPlugin::InitEnergy() {
    auto& cfg = ConfigManager::Instance().Get();
    std::wstring today = TodayStr();
    if (cfg.energyDate == today) {
        m_todayWh = cfg.energyTodayWh;
        m_energyDate = cfg.energyDate;
    } else {
        m_todayWh = 0.0;
        m_energyDate = today;
        cfg.energyDate = today;
        cfg.energyTodayWh = 0.0;
    }
}

void CMijiaPowerPlugin::UpdateEnergy(double watts, int intervalSec) {
    std::wstring today = TodayStr();
    if (today != m_energyDate) {     // 跨天清零
        m_energyDate = today;
        m_todayWh = 0.0;
    }
    double delta = watts * intervalSec / 3600.0;   // Wh = W * s / 3600
    // C++17 下 std::atomic<double> 无 fetch_add，用 compare_exchange 累加
    double cur = m_todayWh.load();
    while (!m_todayWh.compare_exchange_weak(cur, cur + delta)) {}
    if (++m_persistCnt >= 20) {      // 约每分钟落盘一次
        m_persistCnt = 0;
        auto& cfg = ConfigManager::Instance().Get();
        cfg.energyTodayWh = m_todayWh.load();
        cfg.energyDate = m_energyDate;
        ConfigManager::Instance().Save();
    }
}

// ─── ITMPlugin 接口 ───
IPluginItem* CMijiaPowerPlugin::GetItem(int index) {
    if (index == 0) return &m_powerItem;
    if (index == 1) return &m_energyItem;
    return nullptr;
}

void CMijiaPowerPlugin::DataRequired() {
    // TrafficMonitor 定期调用此函数刷新数据
    // 数据由后台线程持续更新，无需在此处理
    // 但如果配置目录还未通过 OnExtenedInfo 传来，尝试用当前目录初始化（兼容性）
    if (!m_initialized) {
        m_initialized = true;
        wchar_t buf[MAX_PATH];
        GetCurrentDirectoryW(MAX_PATH, buf);
        ConfigManager::Instance().SetConfigDir(buf);
        ConfigManager::Instance().Load();
        MiioDevice::SetDebugLogPath(ConfigManager::Instance().GetConfigDir() + L"\\MijiaPower_debug.log");
        auto& cfg = ConfigManager::Instance().Get();
        if (cfg.enableRecording) {
            m_history.LoadFromFile(ConfigManager::Instance().GetHistoryFilePath());
        }
        InitEnergy();
        StartSampling();
    }
}

const wchar_t* CMijiaPowerPlugin::GetInfo(PluginInfoIndex index) {
    switch (index) {
    case TMI_NAME:        return L"米家空调伴侣";
    case TMI_DESCRIPTION: return L"实时功率/用电，支持功率图与电量图，并可电脑控制空调（开关/温度/模式/风速/摆风，lumi空调伴侣旧协议）";
    case TMI_AUTHOR:      return L"MijiaPlug";
    case TMI_COPYRIGHT:   return L"2024 MijiaPlug";
    case TMI_URL:         return L"";
    case TMI_VERSION:     return L"1.7.0";
    default:              return L"";
    }
}

// 返回值改为 OptionReturn
ITMPlugin::OptionReturn CMijiaPowerPlugin::ShowOptionsDialog(void* hParent) {
    bool changed = COptionsDlg::Show((HWND)hParent);
    if (changed) {
        // 配置已更新，重新连接设备
        DisconnectDevice();
        // 重新加载历史（如果刚启用记录）
        auto& cfg = ConfigManager::Instance().Get();
        if (cfg.enableRecording && !m_history.HasData()) {
            m_history.LoadFromFile(ConfigManager::Instance().GetHistoryFilePath());
        }
        return OR_OPTION_CHANGED;
    }
    return OR_OPTION_UNCHANGED;
}

// ─── 空调控制辅助 ───
namespace {
    // ASCII std::string -> std::wstring（model 等均为 ASCII）
    std::wstring S2WS(const std::string& s) {
        std::wstring w; w.reserve(s.size());
        for (char c : s) w.push_back((wchar_t)(unsigned char)c);
        return w;
    }
    // 解析属性值（可能是数字、浮点、布尔或带引号的字符串）为整数
    bool ToIntVal(const std::string& v, int& out) {
        if (v.empty()) return false;
        std::string t = v;
        // 去掉首尾引号与空白
        size_t a = 0, b = t.size();
        while (a < b && (t[a] == '"' || t[a] == ' ' || t[a] == '\t')) a++;
        while (b > a && (t[b-1] == '"' || t[b-1] == ' ' || t[b-1] == '\t')) b--;
        if (a >= b) return false;
        std::string s = t.substr(a, b - a);
        if (s == "true")  { out = 1; return true; }   // bool 属性（如摆风）
        if (s == "false") { out = 0; return true; }
        try { out = (int)std::stod(s); return true; }
        catch (...) { return false; }
    }

    // ── lumi.acpartner.mcn02 协议辅助 ──
    // 模式字符串 <-> 下拉框索引 (0自动 1制冷 2除湿 3制热 4送风)
    const char* MODE_STR[5] = { "auto", "cool", "dry", "heat", "wind" };
    int ModeStrToIdx(const std::string& s) { for (int i = 0; i < 5; i++) if (s == MODE_STR[i]) return i; return -1; }
    // 风速字符串 <-> 下拉框索引 (0自动 1低 2中 3高)
    const char* FAN_STR[4] = { "auto_fan", "small_fan", "medium_fan", "large_fan" };
    int FanStrToIdx(const std::string& s) { for (int i = 0; i < 4; i++) if (s == FAN_STR[i]) return i; return -1; }
}

bool CMijiaPowerPlugin::AcEnsureConnectedLocked() {
    if (m_device) { m_connected = true; return true; }
    auto& cfg = ConfigManager::Instance().Get();
    if (cfg.deviceIp.empty() || cfg.deviceToken.empty()) return false;
    char ip[256], token[256];
    WideCharToMultiByte(CP_ACP, 0, cfg.deviceIp.c_str(),    -1, ip,    256, NULL, NULL);
    WideCharToMultiByte(CP_ACP, 0, cfg.deviceToken.c_str(), -1, token, 256, NULL, NULL);
    try {
        auto dev = std::make_unique<MiioDevice>(ip, token, 5000);
        double w = 0;
        if (dev->GetPower(w)) {
            m_device = std::move(dev);
            m_connected = true;
            m_currentWatts = w;
            return true;
        }
    } catch (...) {}
    return false;
}

bool CMijiaPowerPlugin::AcEnsureConnected() {
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    return AcEnsureConnectedLocked();
}

bool CMijiaPowerPlugin::DeviceGetProperties(const std::vector<MiioProperty>& props, std::string& outResult) {
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device) return false;
    return m_device->GetProperties(props, outResult);
}

bool CMijiaPowerPlugin::DeviceSetProperties(const std::vector<MiioPropValue>& vals, std::string& outResult) {
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device) return false;
    return m_device->SetProperties(vals, outResult);
}

int CMijiaPowerPlugin::ParseFirstCode(const std::string& result) {
    // 在 result 数组内找第一个 "code":
    auto p = result.find("\"result\"");
    std::string arr = (p == std::string::npos) ? result : result.substr(p + 8);
    auto c = arr.find("\"code\"");
    if (c == std::string::npos) return -1;
    try { return std::stoi(arr.substr(c + 6)); } catch (...) { return -1; }
}

bool CMijiaPowerPlugin::AcSetPower(bool on, AcState& out) {
    out.lastError.clear(); out.lastCode = 0;
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device && !AcEnsureConnectedLocked()) { out.lastError = L"设备未连接"; return false; }
    if (!m_device->SetPower(on)) { out.lastError = L"开关机指令发送失败"; return false; }
    out.power = on ? 1 : 0;
    return true;
}

bool CMijiaPowerPlugin::AcGetPowerState(int& out) {
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device && !AcEnsureConnectedLocked()) return false;
    std::string s;
    if (!m_device->GetPowerState(s)) return false;
    out = (s == "on") ? 1 : 0;
    return true;
}

bool CMijiaPowerPlugin::AcRefreshState(AcState& out) {
    out.lastError.clear(); out.lastCode = 0;
    auto& cfg = ConfigManager::Instance().Get();
    if (!cfg.enableAcControl) { out.lastError = L"空调控制未启用"; return false; }
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device && !AcEnsureConnectedLocked()) { out.lastError = L"读取失败：设备未连接"; return false; }
    // mcn02: get_prop ["power","mode","tar_temp","fan_level","ver_swing","load_power"]
    std::vector<std::string> v;
    if (!m_device->GetAcStatus(v)) { out.lastError = L"读取失败：通信错误"; return false; }
    out.power = (v[0] == "on") ? 1 : 0;
    out.mode  = ModeStrToIdx(v[1]);
    try { out.temp = std::stoi(v[2]); } catch (...) { out.temp = -1; }
    out.fan   = FanStrToIdx(v[3]);
    out.swing = (v[4] == "on") ? 1 : 0;
    return true;
}

bool CMijiaPowerPlugin::AcSetTemp(int t, AcState& out) {
    out.lastError.clear(); out.lastCode = 0;
    auto& cfg = ConfigManager::Instance().Get();
    if (!cfg.enableAcControl) { out.lastError = L"空调控制未启用"; return false; }
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device && !AcEnsureConnectedLocked()) { out.lastError = L"设置失败：设备未连接"; return false; }
    // mcn02: set_tar_temp [T]
    if (!m_device->SendAcSet("set_tar_temp", "[" + std::to_string(t) + "]")) {
        out.lastError = L"设置失败：设备未响应 ok"; out.lastCode = -1; return false;
    }
    out.temp = t; return true;
}

bool CMijiaPowerPlugin::AcSetMode(int m, AcState& out) {
    out.lastError.clear(); out.lastCode = 0;
    auto& cfg = ConfigManager::Instance().Get();
    if (!cfg.enableAcControl) { out.lastError = L"空调控制未启用"; return false; }
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device && !AcEnsureConnectedLocked()) { out.lastError = L"设置失败：设备未连接"; return false; }
    // mcn02: set_mode ["cool"/...]
    const char* ms = (m >= 0 && m < 5) ? MODE_STR[m] : "auto";
    if (!m_device->SendAcSet("set_mode", std::string("[\"") + ms + "\"]")) {
        out.lastError = L"设置失败：设备未响应 ok"; out.lastCode = -1; return false;
    }
    out.mode = m; return true;
}

bool CMijiaPowerPlugin::AcSetFan(int f, AcState& out) {
    out.lastError.clear(); out.lastCode = 0;
    auto& cfg = ConfigManager::Instance().Get();
    if (!cfg.enableAcControl) { out.lastError = L"空调控制未启用"; return false; }
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device && !AcEnsureConnectedLocked()) { out.lastError = L"设置失败：设备未连接"; return false; }
    // mcn02: set_fan_level ["small_fan"/...]
    const char* fs = (f >= 0 && f < 4) ? FAN_STR[f] : "auto_fan";
    if (!m_device->SendAcSet("set_fan_level", std::string("[\"") + fs + "\"]")) {
        out.lastError = L"设置失败：设备未响应 ok"; out.lastCode = -1; return false;
    }
    out.fan = f; return true;
}

bool CMijiaPowerPlugin::AcSetSwing(int s, AcState& out) {
    out.lastError.clear(); out.lastCode = 0;
    auto& cfg = ConfigManager::Instance().Get();
    if (!cfg.enableAcControl) { out.lastError = L"空调控制未启用"; return false; }
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device && !AcEnsureConnectedLocked()) { out.lastError = L"设置失败：设备未连接"; return false; }
    // mcn02: set_ver_swing ["on"/"off"]
    const char* ss = s ? "on" : "off";
    if (!m_device->SendAcSet("set_ver_swing", std::string("[\"") + ss + "\"]")) {
        out.lastError = L"设置失败：设备未响应 ok"; out.lastCode = -1; return false;
    }
    out.swing = s; return true;
}

bool CMijiaPowerPlugin::AcDetectModel(std::wstring& out) {
    std::lock_guard<std::mutex> lock(m_deviceMutex);
    if (!m_device && !AcEnsureConnectedLocked()) { out = L""; return false; }
    std::vector<std::string> v;
    if (!m_device->GetAcStatus(v)) { out = L""; return false; }
    out = L"power:" + S2WS(v[0]) + L" mode:" + S2WS(v[1]) + L" temp:" + S2WS(v[2])
        + L" fan:" + S2WS(v[3]) + L" swing:" + S2WS(v[4]);
    return true;
}

void CMijiaPowerPlugin::OpenDashboard(HWND hParent) {
    CDashboardDlg::Show(hParent, this);
}

void CMijiaPowerPlugin::ClearHistory() {
    // 只删文件是不够的：内存里的记录不清掉，图表要重启后才会变空
    m_history.Clear();
    auto path = ConfigManager::Instance().GetHistoryFilePath();
    DeleteFileW(path.c_str());
    DeleteFileW((path + L".recent").c_str());
}

// ─── 插件命令（右键菜单）───
int CMijiaPowerPlugin::GetCommandCount() { return 1; }

const wchar_t* CMijiaPowerPlugin::GetCommandName(int command_index) {
    if (command_index == 0) return L"打开控制面板";
    return nullptr;
}

void CMijiaPowerPlugin::OnPluginCommand(int command_index, void* hWnd, void* para) {
    (void)command_index; (void)para;
    OpenDashboard((HWND)hWnd);
}

const wchar_t* CMijiaPowerPlugin::GetTooltipInfo() {
    auto& cfg = ConfigManager::Instance().Get();

    std::wostringstream oss;
    oss << L"【" << cfg.deviceName << L"】";
    oss << L"\n今日用电：" << std::fixed << std::setprecision(2) << GetTodayKwh()
        << (HasCloudToday() ? L" 度（米家云端）" : L" 度（本地估算）");
    if (!m_connected) {
        oss << L"\n状态：未连接";
        if (!cfg.deviceIp.empty())
            oss << L"\nIP：" << cfg.deviceIp;
    } else {
        double w = m_currentWatts.load();
        oss << std::fixed << std::setprecision(1);
        oss << L"\n当前功率：" << w << L" W";


        if (cfg.enableRecording) {
            auto st10m = m_history.GetStats(600);
            if (st10m.valid) {
                oss << L"\n--- 最近10分钟 ---"
                    << L"\n  最大：" << st10m.maxW << L" W"
                    << L"\n  最小：" << st10m.minW << L" W"
                    << L"\n  平均：" << st10m.avgW << L" W";
            }
            auto st1h = m_history.GetLongStats(1);
            if (st1h.valid) {
                oss << L"\n--- 最近1小时 ---"
                    << L"\n  最大：" << st1h.maxW << L" W"
                    << L"\n  最小：" << st1h.minW << L" W"
                    << L"\n  平均：" << st1h.avgW << L" W";
            }
            auto st24h = m_history.GetLongStats(24);
            if (st24h.valid) {
                oss << L"\n--- 最近24小时 ---"
                    << L"\n  最大：" << st24h.maxW << L" W"
                    << L"\n  最小：" << st24h.minW << L" W"
                    << L"\n  平均：" << st24h.avgW << L" W";
            }
        }
    }

    m_tooltipText = oss.str();
    return m_tooltipText.c_str();
}
