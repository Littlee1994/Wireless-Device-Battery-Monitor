#include "drivers.h"

#include <algorithm>
#include <cwchar>
#include <map>

namespace {

constexpr USHORT kVid = 0x36B0;
constexpr USHORT kDongle = 0x3002;

struct PmoBoard {
    USHORT pid;
    const wchar_t* name;
};
const PmoBoard kPmoBoards[] = {
    { 0x3009, L"WAVE 75" },
    { 0x3004, L"Aurora 80" },
    { 0x302B, L"PMO P75" },
    { 0x3012, L"PMO 80" },
};

const wchar_t* PmoName(USHORT pid) {
    for (const auto& b : kPmoBoards)
        if (b.pid == pid) return b.name;
    return nullptr;
}

bool IsRawHid(const HidColl& c) {
    return c.iface == 1 && c.page() == 0xFF60 && c.usage() == 0x0061 && c.inLen() == c.outLen() &&
           (c.outLen() == 33 || c.outLen() == 65);
}

std::vector<BYTE> Ask(HidDev& d, const std::vector<BYTE>& req, std::initializer_list<BYTE> echo, int ms) {
    d.Flush();
    if (!d.Write(req)) return {};
    ULONGLONG end = GetTickCount64() + ms;
    for (;;) {
        int left = (int)((LONGLONG)end - (LONGLONG)GetTickCount64());
        if (left <= 0) return {};
        std::vector<BYTE> r;
        int n = d.Read(r, left);
        if (n < 0) return {};
        // Modified here to fix EVO80 parsing
        if (n < (int)echo.size() || !std::equal(echo.begin(), echo.end(), r.begin())) continue;
        r.resize(n);
        return r;
    }
}

// --- PMO Hub ---------------------------------------------------------------------------------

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
    std::vector<BYTE> start = Ask(d, PmoFrame(payload, 0x10, len), { 0xAA, 0x10, 0x00, 0x00 }, 600);
    if (start.empty()) start = Ask(d, PmoFrame(payload, 0x10, len), { 0xAA, 0x10, 0x00, 0x00 }, 600);
    if (!PmoOk(start)) {
        if (start.empty()) d.Write(PmoFrame(payload, 0x11, len));
        else Ask(d, PmoFrame(payload, 0x11, len), { 0xAA, 0x11, 0x00, 0x00 }, 300);
        return -1;
    }
    if (paired && start.size() > 12 && (start[9] | start[10] << 8) == kVid) *paired = (USHORT)(start[11] | start[12] << 8);

    std::vector<BYTE> bat = Ask(d, PmoFrame(payload, 0x30, 0x18), { 0xAA, 0x30, 0x00, 0x00 }, 600);
    int level = (PmoOk(bat) && bat[8] <= 100) ? bat[8] : -1;

    Ask(d, PmoFrame(payload, 0x11, len), { 0xAA, 0x11, 0x00, 0x00 }, 600);
    return level;
}

// --- VIA -------------------------------------------------------------------------------------

int ViaQuery(HidDev& d) {
    std::vector<BYTE> req(d.coll().outLen(), 0);
    req[1] = 0x08;
    req[2] = 0x00;
    req[3] = 0x07;
    for (int attempt = 0; attempt < 2; ++attempt) {
        std::vector<BYTE> r = Ask(d, req, { 0x08, 0x00, 0x07 }, 600);
        // Modified here to fix EVO80 parsing
        if (r.size() >= 4) return (r[3] >= 1 && r[3] <= 100) ? r[3] : -1;
    }
    return -1;
}

std::wstring ViaName(const HidColl& c) {
    std::wstring name = HidProduct(c);
    if (name.find(L"Dongle") != std::wstring::npos) return L"Wireless keyboard";
    for (const wchar_t* suffix : { L" 2.4G", L" Wireless" }) {
        size_t n = wcslen(suffix);
        if (name.size() > n && name.compare(name.size() - n, n, suffix) == 0) name.resize(name.size() - n);
    }
    return name.empty() ? L"Wireless keyboard" : name;
}

// --- per-product state across polls ---------------------------------------------------------

enum class Proto { Unknown, Pmo, Via };

struct State {
    Proto proto = Proto::Unknown;
    int misses = 0;
    ULONGLONG nextTry = 0;
    USHORT paired = 0;
};
std::map<USHORT, State> g_state;

void Missed(State& st) {
    ++st.misses;
    if (st.misses >= 6) st.proto = Proto::Unknown;
    int sec = st.proto != Proto::Unknown ? 20 : std::min(300, 30 << std::min(st.misses - 1, 4));
    st.nextTry = GetTickCount64() + sec * 1000ULL;
}

void Answered(State& st, Proto p) {
    st.proto = p;
    st.misses = 0;
    st.nextTry = 0;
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

bool PollCable(PollContext& ctx, USHORT pid) {
    if (ctx.IsClaimed(kVid, pid)) return false;
    auto colls = ctx.Find(kVid, pid, IsRawHid);
    if (colls.empty()) {
        g_state.erase(pid);
        return false;
    }
    State& st = g_state[pid];
    if (GetTickCount64() < st.nextTry) return false;
    for (const HidColl* c : colls) {
        HidDev d;
        if (!d.Open(*c)) continue;
        int level = PmoQuery(d, nullptr);
        if (level < 0) continue;
        Answered(st, Proto::Pmo);
        ctx.Add(Make(pid, PmoName(pid), L"USB cable", level), kVid, pid);
        return true;
    }
    Missed(st);
    return false;
}

void PollDongle(PollContext& ctx, bool cableAnswered) {
    if (ctx.IsClaimed(kVid, kDongle)) return;
    auto colls = ctx.Find(kVid, kDongle, [](const HidColl& c) { return IsRawHid(c) && c.outLen() == 33; });
    if (colls.empty()) {
        g_state.erase(kDongle);
        return;
    }
    State& st = g_state[kDongle];
    if (cableAnswered && st.proto != Proto::Via) {
        ctx.Claim(kVid, kDongle);
        return;
    }
    if (GetTickCount64() < st.nextTry) return;
    const HidColl& c = *colls.front();
    HidDev d;
    if (!d.Open(c)) return;
    Proto order[2] = { Proto::Pmo, Proto::Via };
    
    // Modified here to prioritize VIA for EVO80
    if (st.proto == Proto::Via || (st.proto == Proto::Unknown && (HidProduct(c).find(L"URX") != std::wstring::npos || HidProduct(c).find(L"EVO80") != std::wstring::npos)))
        std::swap(order[0], order[1]);
        
    int tries = st.proto == Proto::Unknown ? 2 : 1;
    for (int i = 0; i < tries; ++i) {
        if (order[i] == Proto::Pmo) {
            USHORT paired = 0;
            int level = PmoQuery(d, &paired);
            if (level < 0) continue;
            if (paired) st.paired = paired;
            Answered(st, Proto::Pmo);
            USHORT keyPid = st.paired ? st.paired : kDongle;
            const wchar_t* name = PmoName(keyPid);
            ctx.Add(Make(keyPid, name ? name : L"Wireless keyboard", L"2.4 GHz receiver", level), kVid, kDongle);
            return;
        }
        int level = ViaQuery(d);
        if (level < 0) continue;
        Answered(st, Proto::Via);
        ctx.Add(Make(kDongle, ViaName(c), L"2.4 GHz receiver", level), kVid, kDongle);
        return;
    }
    Missed(st);
}

}  // namespace

void PollViaDongle(PollContext& ctx) {
    bool cable = false;
    for (const auto& b : kPmoBoards) cable |= PollCable(ctx, b.pid);
    PollDongle(ctx, cable);
}
