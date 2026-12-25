/***************************************************************
 * This source files comes from the xLights project
 * https://www.xlights.org
 * https://github.com/xLightsSequencer/xLights
 * See the github commit history for a record of contributing
 * developers.
 * Copyright claimed based on commit dates recorded in Github
 * License: https://github.com/xLightsSequencer/xLights/blob/master/License.txt
 **************************************************************/

#include "MediaServer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

#include <spdlog/spdlog.h>
#include <spdlog/fmt/fmt.h>

#include "../outputs/SocketAbstraction.h"
#include "../utils/ip_utils.h"

namespace MediaServer {

namespace {
constexpr uint16_t SACN_PORT = 5568;
constexpr uint16_t ARTNET_PORT = 0x1936;
constexpr size_t SACN_HEADER = 126; // first DMX slot after the start code
constexpr size_t ARTNET_HEADER = 18;

int ClampInt(int v, int lo, int hi) { return std::min(hi, std::max(lo, v)); }

const char* const STROBE_NAMES[] = { "Flash", "Random Pixels", "Pulse", "Ramp Up", "Ramp Down" };
} // namespace

std::string ParamMap::ValueFor(uint8_t dmx) const {
    double v = min + (max - min) * (dmx / 255.0);
    if (std::floor(min) == min && std::floor(max) == max) {
        return std::to_string((long)std::lround(v));
    }
    return fmt::format("{:.2f}", v);
}

bool Cell::UpdateTrigger(uint8_t value) {
    bool now = value >= trigLow && value <= trigHigh;
    bool fired = now && !inRange;
    inRange = now;
    return fired;
}

CellMember* Cell::FindMember(const std::string& model) {
    for (auto& m : members) {
        if (m.model == model) return &m;
    }
    return nullptr;
}

void Cell::SetMember(const std::string& model, int slot) {
    if (CellMember* m = FindMember(model); m != nullptr) m->slot = slot;
    else members.push_back({ model, slot });
}

const char* StrobeTypeName(StrobeType t) {
    return STROBE_NAMES[(int)t];
}

StrobeType StrobeTypeFromName(const std::string& n) {
    for (int i = 0; i < (int)std::size(STROBE_NAMES); ++i) {
        if (n == STROBE_NAMES[i]) return (StrobeType)i;
    }
    return StrobeType::Flash;
}

int ModelLibrary::FreeSlot() const {
    for (int s = 0; s < MAX_LIBRARY; ++s) {
        if (FindSlot(s) == nullptr) return s;
    }
    return -1;
}

const LibraryEntry* ModelLibrary::FindSlot(int slot) const {
    for (const auto& e : effects) {
        if (e.slot == slot) return &e;
    }
    return nullptr;
}

std::vector<StrobeDef> DefaultStrobes() {
    return { { "Flash", StrobeType::Flash, 1, 10 },
             { "Random Pixels", StrobeType::RandomPixels, 1, 10 },
             { "Pulse", StrobeType::Pulse, 0.5, 8 },
             { "Ramp Up", StrobeType::RampUp, 0.5, 8 },
             { "Ramp Down", StrobeType::RampDown, 0.5, 8 } };
}

const std::vector<std::pair<std::string, std::string>>& BasicEffects() {
    static const std::vector<std::pair<std::string, std::string>> basics = {
        { "Colour Wash", "Color Wash" }, { "Chase", "SingleStrand" }, { "Twinkle", "Twinkle" },
        { "Bars", "Bars" }, { "Shimmer", "Shimmer" }, { "Butterfly", "Butterfly" }, { "Spirals", "Spirals" }
    };
    return basics;
}

std::string BasicPalette() {
    static const char* const colours[] = { "#FF0000", "#00FF00", "#0000FF", "#FFFF00", "#FF00FF", "#00FFFF" };
    std::string p;
    for (int i = 0; i < (int)std::size(colours); ++i) {
        p += fmt::format("{}C_BUTTON_Palette{}={},C_CHECKBOX_Palette{}=1", i ? "," : "", i + 1, colours[i], i + 1);
    }
    return p;
}

ModelInput DecodeModelInput(const uint8_t* ch) {
    ModelInput in;
    in.dimmer = ((ch[0] << 8) | ch[1]) / 65535.0;
    in.r = ch[2];
    in.g = ch[3];
    in.b = ch[4];
    in.effect = ch[5];
    in.fade = ch[6];
    in.strobe = ch[7];
    return in;
}

int EffectBand(uint8_t value, int count) {
    if (value == 0 || count <= 0) return -1;
    return std::min(count - 1, (value - 1) * count / 255);
}

StrobeSelection StrobeBand(uint8_t value, const std::vector<StrobeDef>& strobes, double maxRateHz) {
    StrobeSelection sel;
    int n = (int)strobes.size();
    if (value == 0 || n == 0) return sel;
    sel.index = std::min(n - 1, (value - 1) * n / 255);
    double bandStart = sel.index * 255.0 / n;
    double pos = std::clamp(((value - 1) - bandStart) / std::max(1.0, 255.0 / n - 1), 0.0, 1.0);
    const StrobeDef& s = strobes[sel.index];
    sel.hz = std::min(maxRateHz, s.minHz + (s.maxHz - s.minHz) * pos);
    return sel;
}

double StrobeGate(StrobeType type, double hz, long timeMS, uint32_t node) {
    if (hz <= 0) return 1.0;
    double cycles = timeMS * hz / 1000.0;
    double phase = cycles - std::floor(cycles);
    switch (type) {
    case StrobeType::Flash:
        return phase < 0.5 ? 1.0 : 0.0;
    case StrobeType::RandomPixels: {
        uint32_t h = node * 2654435761u ^ (uint32_t)(long)std::floor(cycles) * 40503u;
        h ^= h >> 13;
        h *= 0x5bd1e995u;
        h ^= h >> 15;
        return (h & 1) ? 1.0 : 0.0;
    }
    case StrobeType::Pulse:
        return 0.5 - 0.5 * std::cos(phase * 6.283185307179586);
    case StrobeType::RampUp:
        return phase;
    case StrobeType::RampDown:
        return 1.0 - phase;
    }
    return 1.0;
}

xlColor ComposeColor(const xlColor& effect, const ModelInput& in, double gate) {
    double f = in.fade / 255.0;
    double k = in.dimmer * std::clamp(gate, 0.0, 1.0);
    auto mix = [f, k](uint8_t base, uint8_t eff) { return (uint8_t)std::lround(std::clamp((base + (eff - base) * f) * k, 0.0, 255.0)); };
    return xlColor(mix(in.r, effect.red), mix(in.g, effect.green), mix(in.b, effect.blue));
}

std::vector<std::pair<int, int>> SequentialPatch(int count, int universe, int address, int spacing) {
    spacing = std::clamp(spacing, MODEL_CHANNELS, 512);
    universe = std::max(1, universe);
    address = std::clamp(address, 1, 512);
    std::vector<std::pair<int, int>> res;
    for (int i = 0; i < count; ++i) {
        if (address + MODEL_CHANNELS - 1 > 512) {
            ++universe;
            address = 1;
        }
        res.emplace_back(universe, address);
        address += spacing;
    }
    return res;
}

int Config::SlotsUsed() const {
    int used = 0;
    for (const auto& [m, lib] : libraries) {
        for (const auto& e : lib.effects) used = std::max(used, e.slot + 1);
    }
    return used;
}

void Config::Load(const pugi::xml_node& node) {
    Clear();
    rows = ClampInt(node.attribute("rows").as_int(DEFAULT_ROWS), 1, 16);
    cols = ClampInt(node.attribute("cols").as_int(DEFAULT_COLS), 1, 16);
    inputEnabled = node.attribute("inputEnabled").as_bool(false);
    inputInterface = node.attribute("inputInterface").as_string("");
    sacnIn = node.attribute("sacnIn").as_bool(true);
    artnetIn = node.attribute("artnetIn").as_bool(true);
    for (auto c : node.children("Cell")) {
        int idx = c.attribute("index").as_int(-1);
        if (idx < 0 || idx >= CellCount()) continue;
        Cell& cell = cells[idx];
        cell.label = c.attribute("label").as_string("");
        auto addMember = [&cell](const pugi::xml_node& x) {
            std::string model = x.attribute("model").as_string("");
            int slot = x.attribute("slot").as_int(-1);
            if (model.empty() || slot < 0 || slot >= MAX_LIBRARY || cell.FindMember(model) != nullptr) return;
            cell.members.push_back({ model, slot });
        };
        addMember(c); // single-model cells written before cells had members
        for (auto m : c.children("Member")) addMember(m);
        cell.trigUniverse = std::max(0, c.attribute("trigUniverse").as_int(0));
        cell.trigChannel = ClampInt(c.attribute("trigChannel").as_int(1), 1, 512);
        cell.trigLow = ClampInt(c.attribute("trigLow").as_int(1), 0, 255);
        cell.trigHigh = ClampInt(c.attribute("trigHigh").as_int(255), 0, 255);
        for (auto p : c.children("Param")) {
            ParamMap pm;
            pm.universe = std::max(1, p.attribute("universe").as_int(1));
            pm.channel = ClampInt(p.attribute("channel").as_int(1), 1, 512);
            pm.key = p.attribute("key").as_string("");
            pm.min = p.attribute("min").as_double(0);
            pm.max = p.attribute("max").as_double(100);
            if (!pm.key.empty()) cell.params.push_back(pm);
        }
    }
    for (auto l : node.children("Library")) {
        std::string model = l.attribute("model").as_string("");
        if (model.empty()) continue;
        ModelLibrary& lib = libraries[model];
        std::set<int> used;
        for (auto e : l.children("Effect")) {
            int slot = e.attribute("slot").as_int(-1);
            if (slot < 0 || slot >= MAX_LIBRARY || !used.insert(slot).second) continue;
            lib.effects.push_back({ e.attribute("name").as_string(""), slot });
        }
        for (auto s : l.children("Strobe")) {
            StrobeDef d;
            d.name = s.attribute("name").as_string("");
            d.type = StrobeTypeFromName(s.attribute("type").as_string("Flash"));
            d.minHz = std::max(0.0, s.attribute("minHz").as_double(1));
            d.maxHz = std::max(d.minHz, s.attribute("maxHz").as_double(10));
            lib.strobes.push_back(d);
        }
    }
}

void Config::Save(pugi::xml_node& parent) const {
    auto n = parent.append_child("MediaServer");
    n.append_attribute("rows") = rows;
    n.append_attribute("cols") = cols;
    n.append_attribute("inputEnabled") = inputEnabled;
    if (!inputInterface.empty()) n.append_attribute("inputInterface") = inputInterface;
    n.append_attribute("sacnIn") = sacnIn;
    n.append_attribute("artnetIn") = artnetIn;
    for (const auto& [idx, cell] : cells) {
        auto c = n.append_child("Cell");
        c.append_attribute("index") = idx;
        c.append_attribute("label") = cell.label;
        c.append_attribute("trigUniverse") = cell.trigUniverse;
        c.append_attribute("trigChannel") = cell.trigChannel;
        c.append_attribute("trigLow") = cell.trigLow;
        c.append_attribute("trigHigh") = cell.trigHigh;
        for (const auto& m : cell.members) {
            auto x = c.append_child("Member");
            x.append_attribute("model") = m.model;
            x.append_attribute("slot") = m.slot;
        }
        for (const auto& pm : cell.params) {
            auto p = c.append_child("Param");
            p.append_attribute("universe") = pm.universe;
            p.append_attribute("channel") = pm.channel;
            p.append_attribute("key") = pm.key;
            p.append_attribute("min") = pm.min;
            p.append_attribute("max") = pm.max;
        }
    }
    for (const auto& [model, lib] : libraries) {
        auto l = n.append_child("Library");
        l.append_attribute("model") = model;
        for (const auto& e : lib.effects) {
            auto x = l.append_child("Effect");
            x.append_attribute("name") = e.name;
            x.append_attribute("slot") = e.slot;
        }
        for (const auto& s : lib.strobes) {
            auto x = l.append_child("Strobe");
            x.append_attribute("name") = s.name;
            x.append_attribute("type") = StrobeTypeName(s.type);
            x.append_attribute("minHz") = s.minHz;
            x.append_attribute("maxHz") = s.maxHz;
        }
    }
}

std::vector<int> Config::Universes() const {
    std::set<int> u;
    for (const auto& [idx, cell] : cells) {
        if (cell.HasTrigger()) u.insert(cell.trigUniverse);
        for (const auto& pm : cell.params) u.insert(pm.universe);
    }
    return { u.begin(), u.end() };
}

bool ParseDmxPacket(const uint8_t* pkt, size_t len, int& universe, const uint8_t*& data, int& count) {
    static const uint8_t acnId[12] = { 0x41, 0x53, 0x43, 0x2d, 0x45, 0x31, 0x2e, 0x31, 0x37, 0x00, 0x00, 0x00 };
    if (len > SACN_HEADER && std::memcmp(pkt + 4, acnId, sizeof(acnId)) == 0) {
        // root vector 4 = data, framing vector 2 = DMP; start code must be 0 (null start = dimmer data)
        if (pkt[21] != 0x04 || pkt[43] != 0x02 || pkt[117] != 0x02 || pkt[125] != 0x00) {
            return false;
        }
        int slots = ((pkt[123] << 8) | pkt[124]) - 1;
        universe = (pkt[113] << 8) | pkt[114];
        data = pkt + SACN_HEADER;
        count = std::max(0, std::min({ slots, 512, (int)(len - SACN_HEADER) }));
        return universe > 0 && count > 0;
    }
    if (len > ARTNET_HEADER && std::memcmp(pkt, "Art-Net\0", 8) == 0) {
        if (pkt[8] != 0x00 || pkt[9] != 0x50) { // OpDmx, little endian
            return false;
        }
        int slots = (pkt[16] << 8) | pkt[17];
        universe = pkt[14] | ((pkt[15] & 0x7F) << 8);
        data = pkt + ARTNET_HEADER;
        count = std::max(0, std::min({ slots, 512, (int)(len - ARTNET_HEADER) }));
        return count > 0;
    }
    return false;
}

struct DmxInputListener::Sockets {
    sockets::UDPSocket sacn;
    sockets::UDPSocket artnet;
    bool sacnOk = false;
    bool artnetOk = false;
};

DmxInputListener::DmxInputListener() = default;

DmxInputListener::~DmxInputListener() {
    Stop();
}

bool AcceptSender(const std::string& from, const std::string& localIp, const std::string& netmask) {
    return localIp.empty() || ip_utils::IsInSameSubnet(from, localIp, netmask.empty() ? "255.255.255.0" : netmask);
}

std::vector<std::string> MulticastInterfaces(const std::string& localIp, const std::list<std::string>& localIps) {
    if (!localIp.empty()) return { localIp };
    std::vector<std::string> res;
    for (const auto& ip : localIps) {
        if (ip.find(':') == std::string::npos) res.push_back(ip); // receive is IPv4 only
    }
    if (res.empty()) res.push_back(""); // let the system choose
    return res;
}

bool DmxInputListener::Start(const std::vector<int>& sacnUniverses, const std::string& localIp, bool sacn, bool artnet) {
    Stop();
    _localIp = localIp;
    _netmask = ip_utils::GetLocalIPv4Netmask(localIp);
    _sockets = std::make_unique<Sockets>();
    // bound to any address even with an interface chosen: a socket bound to a unicast
    // address does not receive multicast or broadcast on Linux/macOS
    _sockets->sacnOk = sacn && _sockets->sacn.Bind("", SACN_PORT, true);
    if (_sockets->sacnOk) {
        const auto interfaces = MulticastInterfaces(localIp, ip_utils::GetLocalIPs());
        for (int u : sacnUniverses) {
            if (u > 0 && u < 64000) {
                std::string mc = fmt::format("239.255.{}.{}", (u >> 8) & 0xFF, u & 0xFF);
                for (const auto& ip : interfaces) {
                    if (!_sockets->sacn.JoinMulticast(mc, ip)) {
                        spdlog::warn("DMX input: could not join sACN multicast {} on '{}': {}", mc, ip, _sockets->sacn.LastError());
                    }
                }
            }
        }
    } else if (sacn) {
        spdlog::warn("DMX input: could not bind sACN port {}: {}", SACN_PORT, _sockets->sacn.LastError());
    }
    _sockets->artnetOk = artnet && _sockets->artnet.Bind("", ARTNET_PORT, true);
    if (artnet && !_sockets->artnetOk) {
        spdlog::warn("DMX input: could not bind Art-Net port {}: {}", ARTNET_PORT, _sockets->artnet.LastError());
    }
    if (!_sockets->sacnOk && !_sockets->artnetOk) {
        _sockets.reset();
        return false;
    }
    _running = true;
    _thread = std::thread([this]() { Run(); });
    spdlog::info("DMX input listening (sACN {}, Art-Net {}, interface '{}').", _sockets->sacnOk, _sockets->artnetOk, localIp.empty() ? "all" : localIp);
    return true;
}

void DmxInputListener::Stop() {
    _running = false;
    if (_thread.joinable()) {
        _thread.join();
    }
    _sockets.reset();
}

void DmxInputListener::Run() {
    std::array<uint8_t, 1500> buf;
    while (_running) {
        bool any = false;
        for (sockets::UDPSocket* s : { &_sockets->sacn, &_sockets->artnet }) {
            bool ok = (s == &_sockets->sacn) ? _sockets->sacnOk : _sockets->artnetOk;
            if (!ok || !s->WaitForData(any ? 0 : 10)) {
                continue;
            }
            std::string from;
            int n = s->ReceiveFrom(buf.data(), buf.size(), &from);
            if (n > 0 && !AcceptSender(from, _localIp, _netmask)) continue;
            int universe = 0;
            int count = 0;
            const uint8_t* data = nullptr;
            if (n > 0 && ParseDmxPacket(buf.data(), (size_t)n, universe, data, count)) {
                Inject(universe, data, count);
                any = true;
            }
        }
    }
}

void DmxInputListener::Inject(int universe, const uint8_t* data, int count) {
    std::lock_guard<std::mutex> l(_lock);
    auto& u = _universes[universe];
    std::memcpy(u.data(), data, std::min(count, 512));
    ++_packets;
}

void DmxInputListener::GetRange(int universe, int channel, uint8_t* out, int count) const {
    std::lock_guard<std::mutex> l(_lock);
    auto it = _universes.find(universe);
    for (int i = 0; i < count; ++i) {
        int c = channel + i;
        out[i] = (it == _universes.end() || c < 1 || c > 512) ? 0 : it->second[c - 1];
    }
}

uint8_t DmxInputListener::Get(int universe, int channel) const {
    if (channel < 1 || channel > 512) {
        return 0;
    }
    std::lock_guard<std::mutex> l(_lock);
    auto it = _universes.find(universe);
    return it == _universes.end() ? 0 : it->second[channel - 1];
}

} // namespace MediaServer
