#pragma once

/***************************************************************
 * This source files comes from the xLights project
 * https://www.xlights.org
 * https://github.com/xLightsSequencer/xLights
 * See the github commit history for a record of contributing
 * developers.
 * Copyright claimed based on commit dates recorded in Github
 * License: https://github.com/xLightsSequencer/xLights/blob/master/License.txt
 **************************************************************/

// Media Server sequences.
//  - Each model has an effect library: entry k is the effect on layer 0 of that
//    model at slot [slot*SLOT_MS, (slot+1)*SLOT_MS) of the sequence. The normal
//    render fills _seqData, and live output loops each model through its own slot.
//  - A grid of cells; a cell plays one library entry of one model.
//  - DMX input: cells can be triggered and effect settings driven by channels, and
//    every model patched in the layout (Model::GetDmxInputUniverse/Address) takes
//    MODEL_CHANNELS channels: dimmer (16 bit), R, G, B, effect, effect fade, strobe.
// wx-free so the iPad can load/save it.

#include <array>
#include <atomic>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <pugixml.hpp>

#include "../utils/Color.h"

namespace MediaServer {

constexpr int SLOT_MS = 10000;
constexpr int DEFAULT_ROWS = 4;
constexpr int DEFAULT_COLS = 8;
constexpr int MAX_LIBRARY = 32;
constexpr int MODEL_CHANNELS = 8; // dimmer coarse, dimmer fine, red, green, blue, effect, effect fade, strobe

inline int SlotStartMS(int slot) { return slot * SLOT_MS; }
inline int SlotEndMS(int slot) { return (slot + 1) * SLOT_MS; }

// A DMX channel that drives one effect setting (E_...) or palette value (C_...).
struct ParamMap {
    int universe = 1;
    int channel = 1; // 1-512
    std::string key;
    double min = 0;
    double max = 100;

    // 0-255 scaled linearly onto [min, max]; integral ranges give an integer string.
    std::string ValueFor(uint8_t dmx) const;
};

// One model in a cell, playing one effect from that model's library.
struct CellMember {
    std::string model;
    int slot = -1;
};

// A cell plays all its members together (at most one per model: a model plays one slot at a time).
// Its params apply to every member whose effect has that setting.
struct Cell {
    std::string label;
    std::vector<CellMember> members;
    int trigUniverse = 0; // 0 = no DMX trigger
    int trigChannel = 1;
    int trigLow = 1;
    int trigHigh = 255;
    std::vector<ParamMap> params;

    // runtime only
    bool inRange = false;

    bool HasTrigger() const { return trigUniverse > 0; }
    CellMember* FindMember(const std::string& model);
    // Adds the model, or points its existing member at the new slot.
    void SetMember(const std::string& model, int slot);
    // Edge-triggered: true once when the value enters [trigLow, trigHigh]; re-arms when it leaves.
    bool UpdateTrigger(uint8_t value);
};

enum class StrobeType { Flash, RandomPixels, Pulse, RampUp, RampDown };
const char* StrobeTypeName(StrobeType t);
StrobeType StrobeTypeFromName(const std::string& n);

struct StrobeDef {
    std::string name;
    StrobeType type = StrobeType::Flash;
    double minHz = 1;
    double maxHz = 10;
};

struct LibraryEntry {
    std::string name;
    int slot = 0;
};

struct ModelLibrary {
    std::vector<LibraryEntry> effects; // order = DMX effect-channel bands
    std::vector<StrobeDef> strobes;    // order = DMX strobe-channel bands

    int FreeSlot() const; // -1 when full
    const LibraryEntry* FindSlot(int slot) const;
};

std::vector<StrobeDef> DefaultStrobes();
// Basic effects a new library starts with: {name, effect type}.
const std::vector<std::pair<std::string, std::string>>& BasicEffects();
std::string BasicPalette();

// The 8 input channels of a patched model.
struct ModelInput {
    double dimmer = 0; // 0-1 from 16 bits
    uint8_t r = 0, g = 0, b = 0;
    uint8_t effect = 0, fade = 0, strobe = 0;
};
ModelInput DecodeModelInput(const uint8_t* ch); // ch[0..MODEL_CHANNELS-1]

// Library entry index selected by an effect-channel value: 0 = none (-1); 1-255 split evenly into `count` bands.
int EffectBand(uint8_t value, int count);
// Strobe selected by the strobe channel: 0 = open (index -1). Each band runs its minHz->maxHz
// as the value rises; the rate is capped at maxRateHz (half the output frame rate).
struct StrobeSelection {
    int index = -1;
    double hz = 0;
};
StrobeSelection StrobeBand(uint8_t value, const std::vector<StrobeDef>& strobes, double maxRateHz);
// 0-1 brightness multiplier for one node at timeMS.
double StrobeGate(StrobeType type, double hz, long timeMS, uint32_t node);
// lerp(static colour, effect colour, fade) x dimmer x gate.
xlColor ComposeColor(const xlColor& effect, const ModelInput& in, double gate);

// {universe, address} for `count` models patched one after another from universe/address,
// `spacing` channels apart (at least MODEL_CHANNELS). A model that would cross channel 512
// starts the next universe at address 1.
std::vector<std::pair<int, int>> SequentialPatch(int count, int universe, int address, int spacing);

struct Config {
    int rows = DEFAULT_ROWS;
    int cols = DEFAULT_COLS;
    bool inputEnabled = false;
    std::string inputInterface; // local IPv4 to receive on; empty = all interfaces
    bool sacnIn = true;
    bool artnetIn = true;
    std::map<int, Cell> cells;
    std::map<std::string, ModelLibrary> libraries;

    int CellCount() const { return rows * cols; }
    int SlotsUsed() const; // highest library slot + 1
    bool IsEmpty() const { return cells.empty() && libraries.empty() && !inputEnabled && inputInterface.empty() && sacnIn && artnetIn && rows == DEFAULT_ROWS && cols == DEFAULT_COLS; }
    void Clear() { *this = Config(); }
    void Load(const pugi::xml_node& node); // node is <MediaServer>
    void Save(pugi::xml_node& parent) const;
    std::vector<int> Universes() const; // cell triggers and effect channels (model patches are in the layout)
};

// Parses an sACN (E1.31) data packet or an Art-Net ArtDmx packet. On success sets
// universe (sACN universe, or Art-Net 15-bit port address), points data at the
// DMX slots (start code excluded) and sets count.
bool ParseDmxPacket(const uint8_t* pkt, size_t len, int& universe, const uint8_t*& data, int& count);

// Whether a packet from `from` is taken when listening on localIp (empty = any) with that netmask.
bool AcceptSender(const std::string& from, const std::string& localIp, const std::string& netmask);

// Interfaces to join sACN multicast on: the chosen one, or every local IPv4. Joining on "any"
// would use the single interface the system picks, often a virtual adapter.
std::vector<std::string> MulticastInterfaces(const std::string& localIp, const std::list<std::string>& localIps);

// Receives sACN (multicast + unicast, port 5568) and Art-Net (port 6454) on a
// background thread and keeps the latest 512 slots per universe.
class DmxInputListener {
public:
    DmxInputListener();
    ~DmxInputListener();
    DmxInputListener(const DmxInputListener&) = delete;
    DmxInputListener& operator=(const DmxInputListener&) = delete;

    // Returns false if neither port could be bound.
    // localIp: interface to receive on (sACN multicast is joined there and packets from
    // senders outside its subnet are dropped); empty = all interfaces.
    bool Start(const std::vector<int>& sacnUniverses, const std::string& localIp = "", bool sacn = true, bool artnet = true);
    void Stop();
    bool IsRunning() const { return _running; }

    uint8_t Get(int universe, int channel) const; // channel 1-512; 0 if never received
    void GetRange(int universe, int channel, uint8_t* out, int count) const;
    uint64_t PacketCount() const { return _packets; }
    void Inject(int universe, const uint8_t* data, int count); // also used by tests

private:
    void Run();

    mutable std::mutex _lock;
    std::map<int, std::array<uint8_t, 512>> _universes;
    std::atomic<bool> _running{ false };
    std::atomic<uint64_t> _packets{ 0 };
    std::thread _thread;
    std::string _localIp;
    std::string _netmask;
    struct Sockets;
    std::unique_ptr<Sockets> _sockets;
};

} // namespace MediaServer
