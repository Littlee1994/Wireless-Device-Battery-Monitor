#include "drivers.h"

#include <algorithm>
#include <cwchar>
#include <map>

namespace {

constexpr USHORT kVid = 0x36B0;
constexpr USHORT kDongle = 0x3002;

bool IsRawHid(const HidColl& c) {
    return c.iface == 1 && c.page() == 0xFF60 && c.usage() == 0x0061 && c.inLen() == c.outLen() &&
           (c.outLen() == 33 || c.outLen() == 65);
}

// 全局变量，用来在名字里显示调试日志
std::wstring g_debugLog = L"";

std::vector<BYTE> Ask(HidDev& d, const std::vector<BYTE>& req, std::initializer_list<BYTE> echo, int ms) {
    d.Flush();
    if (!d.Write(req)) {
        g_debugLog += L"WF;"; // Write Fail
        return {};
    }
    ULONGLONG end = GetTickCount64() + ms;
    for (;;) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        if (left <= 0) {
            g_debugLog += L"TO;"; // Time Out
            return {};
        }
        std::vector<BYTE> r;
        int n = d.Read(r, left);
        if (n < 0) return {};
        if (n > 0) {
            // 只要收到任何数据，不管是不是我们要的，全转成 Hex 记下来！
            wchar_t buf[10];
            for (int j = 0; j < n && j < 8; j++) {
                swprintf(buf, 10, L"%02X", r[j]);
                g_debugLog += buf;
            }
            g_debugLog += L";";
        }
        if (n < (int)echo.size() || !std::equal(echo.begin(), echo.end(), r.begin())) continue;
        r.resize(n);
        return r;
    }
}

std::vector<BYTE> PmoFrame(size_t payload, BYTE cmd, BYTE len) {
    std::vector<BYTE> f(1 + payload, 0);
    f[1] = 0xAA;
    f[2] = cmd;
    f[3] = 0x00;
    f[4] = 0x00;
    f[5] = len;
    return f;
}

bool PmoOk(const std::vector<BYTE>& r) { return r.size() > 8 && r[7] == 0x55; }

int PmoQuery(HidDev& d, USHORT* paired) {
    const size_t payload = d.coll().outLen() - 1;
    const BYTE len = (BYTE)(payload - 8);
    
    g_debugLog += L"|PmoST:";
    std::vector<BYTE> start = Ask(d, PmoFrame(payload, 0x10, len), { 0xAA, 0x10, 0x00, 0x00 }, 500);
    if (!PmoOk(start)) {
        if (start.empty()) d.Write(PmoFrame(payload, 0x11, len));
        else Ask(d, PmoFrame(payload, 0x11, len), { 0xAA, 0x11, 0x00, 0x00 }, 300);
        return -1;
    }
    if (paired && start.size() > 12 && (start[9] | start[10] << 8) == kVid) *paired = (USHORT)(start[11] | start[12] << 8);

    g_debugLog += L"|PmoBat:";
    std::vector<BYTE> bat = Ask(d, PmoFrame(payload, 0x30, 0x18), { 0xAA, 0x30, 0x00, 0x00 }, 500);
    int level = (PmoOk(bat) && bat[8] <= 100) ? bat[8] : -1;

    Ask(d, PmoFrame(payload, 0x11, len), { 0xAA, 0x11, 0x00, 0x00 }, 300);
    return level;
}

int ViaQuery(HidDev& d) {
    std::vector<BYTE> req(d.coll().outLen(), 0);
    req[1] = 0x08;
    req[2] = 0x00;
    req[3] = 0x07;
    
    g_debugLog += L"|Via:";
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::vector<BYTE> r = Ask(d, req, { 0x08, 0x00, 0x07 }, 500);
        if (r.size() >= 4) return (r[3] >= 1 && r[3] <= 100) ? r[3] : -1;
    }
    return -1;
}

DeviceStatus Make(USHORT keyPid, const std::wstring& name, const wchar_t* via, int level) {
    DeviceStatus s;
    s.key = L"via:" + Hex4(kVid) + L":" + Hex4(keyPid);
    s.name = name;
    s.kind = DeviceKind::Keyboard;
    s.via = via;
    s.percent = level;
    s.graceSec = 1800;
    return s;
}

void PollDongle(PollContext& ctx, bool cableAnswered) {
    if (ctx.IsClaimed(kVid, kDongle)) return;
    auto colls = ctx.Find(kVid, kDongle, [](const HidColl& c) { return IsRawHid(c) && c.outLen() == 33; });
    if (colls.empty()) return;
    
    const HidColl& c = *colls.front();
    HidDev d;
    if (!d.Open(c)) return;
    
    g_debugLog = L""; 
    
    // 同时测试两种协议
    int viaLvl = ViaQuery(d);
    int pmoLvl = PmoQuery(d, nullptr);
    
    // 把日志贴到名字上
    std::wstring debugName = L"EVO80 [" + g_debugLog + L"]";
    int finalLvl = viaLvl >= 0 ? viaLvl : pmoLvl;
    
    ctx.Add(Make(kDongle, debugName, L"2.4 GHz receiver", finalLvl), kVid, kDongle);
}

}  // namespace

void PollViaDongle(PollContext& ctx) {
    PollDongle(ctx, false);
}
