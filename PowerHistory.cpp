// PowerHistory.cpp - 功率历史记录实现
#include "pch.h"
#include "PowerHistory.h"
#include <chrono>
#include <sstream>
#include <fstream>

double PowerHistory::Now() {
    auto tp = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration<double>(tp).count();
}

PowerHistory::PowerHistory() = default;

void PowerHistory::AddSample(double watts) {
    std::lock_guard<std::mutex> lock(m_mutex);
    double ts = Now();

    PowerSample s{ ts, watts };
    m_realtime.push_back(s);
    while (m_realtime.size() > MAX_REALTIME || m_realtime.front().timestamp < ts - 600)
        m_realtime.pop_front();

    // 按分钟聚合长期记录
    double curMin = std::floor(ts / 60.0);
    if (curMin > m_lastMinTs) {
        m_lastMinTs = curMin;
        m_longterm.push_back(s);
        while (m_longterm.size() > MAX_LONG)
            m_longterm.pop_front();
    }
}

double PowerHistory::GetCurrentWatts() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_realtime.empty()) return 0.0;
    return m_realtime.back().watts;
}

bool PowerHistory::HasData() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_realtime.empty();
}

void PowerHistory::Clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_realtime.clear();
    m_longterm.clear();
    m_lastMinTs = 0.0;
    m_savedMinute = 0.0;
    m_savedRecent = 0.0;
}

std::vector<PowerSample> PowerHistory::GetRecentSamples(int seconds) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    double cutoff = Now() - seconds;
    std::vector<PowerSample> result;
    for (const auto& s : m_realtime)
        if (s.timestamp >= cutoff) result.push_back(s);
    return result;
}

std::vector<PowerSample> PowerHistory::GetLongSamples(int hours) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    double cutoff = Now() - hours * 3600.0;
    std::vector<PowerSample> result;
    for (const auto& s : m_longterm)
        if (s.timestamp >= cutoff) result.push_back(s);
    return result;
}

PowerStats PowerHistory::CalcStats(const std::vector<PowerSample>& pts) const {
    PowerStats st;
    if (pts.empty()) return st;
    st.valid = true;
    st.count = pts.size();
    st.maxW  = pts[0].watts;
    st.minW  = pts[0].watts;
    double sum = 0;
    for (const auto& p : pts) {
        if (p.watts > st.maxW) st.maxW = p.watts;
        if (p.watts < st.minW) st.minW = p.watts;
        sum += p.watts;
    }
    st.avgW  = sum / pts.size();
    st.lastW = pts.back().watts;
    return st;
}

PowerStats PowerHistory::GetStats(int seconds) const {
    return CalcStats(GetRecentSamples(seconds));
}

PowerStats PowerHistory::GetLongStats(int hours) const {
    return CalcStats(GetLongSamples(hours));
}

namespace {
// 先关闭临时文件，再原子替换。写入中断时保留上一次完整的快照。
bool WriteSamples(const std::wstring& path, const std::deque<PowerSample>& samples) {
    if (samples.empty()) return false;
    const auto tmp = path + L".tmp";
    std::ofstream out(tmp.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.imbue(std::locale::classic());
    out << '[' << std::fixed;
    bool first = true;
    for (const auto& s : samples) {
        if (!first) out << ',';
        out << "{\"t\":" << std::setprecision(3) << s.timestamp
            << ",\"w\":" << std::setprecision(2) << s.watts << '}';
        first = false;
    }
    out << ']';
    out.close();
    if (out && MoveFileExW(tmp.c_str(), path.c_str(),
                           MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}

// 兼容原版的 [{"t":时间戳,"w":功率}]，顺序读取，避免为每个点复制剩余文件。
std::deque<PowerSample> ReadSamples(const std::wstring& path, double now,
                                    double age, size_t limit) {
    std::ifstream in(path.c_str(), std::ios::binary);
    std::deque<PowerSample> samples;
    if (!in) return samples;
    in.imbue(std::locale::classic());
    auto match = [&](const char* text) {
        char c;
        while (*text) {
            if (!(in >> c) || c != *text++) return false;
        }
        return true;
    };
    if (!match("[")) return samples;
    do {
        PowerSample s{};
        if (!match("{\"t\":") || !(in >> s.timestamp) || !match(",\"w\":")
            || !(in >> s.watts) || !match("}")) break;
        if (s.timestamp < now-age || s.timestamp > now+0.5 ||
            !std::isfinite(s.watts) || s.watts < 0 ||
            (!samples.empty() && s.timestamp <= samples.back().timestamp)) continue;
        samples.push_back(s);
        if (samples.size() > limit) samples.pop_front();
    } while (match(","));
    return samples;
}
}

void PowerHistory::SaveToFile(const std::wstring& filePath, bool force) {
    // 采样线程是唯一写入者。复制后释放锁，磁盘写入不会阻塞图表读取。
    std::deque<PowerSample> minutes, recent;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (force || m_lastMinTs != m_savedMinute) minutes = m_longterm;
        if (!m_realtime.empty() && (force || !minutes.empty() ||
            m_realtime.back().timestamp - m_savedRecent >= 15))
            recent = m_realtime;
    }
    if (!minutes.empty() && WriteSamples(filePath, minutes))
        m_savedMinute = std::floor(minutes.back().timestamp / 60.0);
    if (!recent.empty() && WriteSamples(filePath + L".recent", recent))
        m_savedRecent = recent.back().timestamp;
}

void PowerHistory::LoadFromFile(const std::wstring& filePath) {
    const double now = Now();
    auto minutes = ReadSamples(filePath, now, 7*86400, MAX_LONG);
    auto recent = ReadSamples(filePath + L".recent", now, 600, MAX_REALTIME);
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_longterm.empty() || !m_realtime.empty()) return;
    m_longterm.swap(minutes);
    m_realtime.swap(recent);
    if (!m_longterm.empty())
        m_lastMinTs = std::floor(m_longterm.back().timestamp / 60.0);
}
