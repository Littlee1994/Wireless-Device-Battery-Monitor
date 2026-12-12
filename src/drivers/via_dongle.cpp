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

std::wstring g_debugLog = L"";

std::vector<BYTE> Ask(HidDev& d, const std::vector<BYTE>& req, std::initializer_list<BYTE> echo, int ms) {
    d.Flush();
    if (!d.Write(req)) {
        g_debugLog += L"WF;"; 
        return {};
    }
    ULONGLONG end = GetTickCount64() + ms;
    for (;;) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        if (left <= 0) {
            g_debugLog += L"TO;"; 
            return {};
        }
        std::vector<BYTE> r;
        int n = d.Read(r, left);
        
        // 捕捉底层读取错误码
        if (n < 0) {
            g_debugLog += L"E" + std::to_wstring(n) + L";"; 
            return {};
        }
        
        if (n > 0) {
            // 收到数据，打印出来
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
    f[1] = 0xAA; f[2] = cmd; f[3] = 0x00; f[4] = 0x00; f[5] = len;
    return f;
}

bool PmoOk(const std::vector<BYTE>& r) { return r.size() > 8 && r[7] == 0x55; }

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
    if (!d.Open(c)) {
        ctx.Add(Make(kDongle, L"EVO80 [OpenFail]", L"2.4 GHz receiver", -1), kVid, kDongle);
        return;
    }
    
    g_debugLog = L""; 
    const size_t payload = c.outLen() - 1;
    
    // 1. 先发一条 PMO 的 START_COMM 唤醒接口，如果有回复就记下来
    g_debugLog += L"|Wake:";
    Ask(d, PmoFrame(payload, 0x10, 0x18), { 0xAA, 0x10, 0x00, 0x00 }, 300);
    
    // 2. 测试 VIA 协议
    g_debugLog += L"|Via:";
    std::vector<BYTE> viaReq(c.outLen(), 0);
    viaReq[1] = 0x08; viaReq[2] = 0x00; viaReq[3] = 0x07;
    Ask(d, viaReq, { 0x08, 0x00, 0x07 }, 500);
    
    // 3. 测试 PMO 获取电量
    g_debugLog += L"|PmoBat:";
    Ask(d, PmoFrame(payload, 0x30, 0x18), { 0xAA, 0x30, 0x00, 0x00 }, 500);
    
    // 4. 强制收尾
    d.Write(PmoFrame(payload, 0x11, 0x18));
    
    std::wstring debugName = L"EVO80 [" + g_debugLog + L"]";
    ctx.Add(Make(kDongle, debugName, L"2.4 GHz receiver", -1), kVid, kDongle);
}

}  // namespace

void PollViaDongle(PollContext& ctx) {
    PollDongle(ctx, false);
}
