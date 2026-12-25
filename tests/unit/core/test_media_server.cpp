#include <catch2/catch_test_macros.hpp>

#include "render/MediaServer.h"

#include <cstring>
#include <vector>

using namespace MediaServer;

namespace {
std::vector<uint8_t> SacnPacket(int universe, const std::vector<uint8_t>& slots, uint8_t startCode = 0) {
    std::vector<uint8_t> p(126 + slots.size(), 0);
    const uint8_t acn[12] = { 0x41, 0x53, 0x43, 0x2d, 0x45, 0x31, 0x2e, 0x31, 0x37, 0, 0, 0 };
    p[1] = 0x10;
    std::memcpy(&p[4], acn, 12);
    p[21] = 0x04;
    p[43] = 0x02;
    p[113] = universe >> 8;
    p[114] = universe & 0xFF;
    p[117] = 0x02;
    p[118] = 0xa1;
    p[123] = (slots.size() + 1) >> 8;
    p[124] = (slots.size() + 1) & 0xFF;
    p[125] = startCode;
    std::memcpy(&p[126], slots.data(), slots.size());
    return p;
}

std::vector<uint8_t> ArtNetPacket(int portAddress, const std::vector<uint8_t>& slots, uint8_t opHi = 0x50) {
    std::vector<uint8_t> p(18 + slots.size(), 0);
    std::memcpy(&p[0], "Art-Net\0", 8);
    p[9] = opHi;
    p[11] = 14;
    p[14] = portAddress & 0xFF;
    p[15] = (portAddress >> 8) & 0x7F;
    p[16] = slots.size() >> 8;
    p[17] = slots.size() & 0xFF;
    std::memcpy(&p[18], slots.data(), slots.size());
    return p;
}
} // namespace

TEST_CASE("ParseDmxPacket reads sACN universe and slots", "[mediaserver]") {
    auto p = SacnPacket(300, { 9, 8, 7 });
    int u = 0, n = 0;
    const uint8_t* d = nullptr;
    REQUIRE(ParseDmxPacket(p.data(), p.size(), u, d, n));
    CHECK(u == 300);
    CHECK(n == 3);
    CHECK(d[0] == 9);
    CHECK(d[2] == 7);
}

TEST_CASE("ParseDmxPacket ignores sACN with a non-zero start code", "[mediaserver]") {
    auto p = SacnPacket(1, { 1, 2 }, 0xDD);
    int u = 0, n = 0;
    const uint8_t* d = nullptr;
    CHECK_FALSE(ParseDmxPacket(p.data(), p.size(), u, d, n));
}

TEST_CASE("ParseDmxPacket reads Art-Net port address and slots", "[mediaserver]") {
    auto p = ArtNetPacket(0x0123, { 5, 6 });
    int u = 0, n = 0;
    const uint8_t* d = nullptr;
    REQUIRE(ParseDmxPacket(p.data(), p.size(), u, d, n));
    CHECK(u == 0x0123);
    CHECK(n == 2);
    CHECK(d[1] == 6);
}

TEST_CASE("ParseDmxPacket rejects non-DMX Art-Net, truncated and junk packets", "[mediaserver]") {
    int u = 0, n = 0;
    const uint8_t* d = nullptr;
    auto poll = ArtNetPacket(1, { 1 }, 0x20);
    CHECK_FALSE(ParseDmxPacket(poll.data(), poll.size(), u, d, n));
    auto sacn = SacnPacket(1, { 1, 2, 3 });
    CHECK_FALSE(ParseDmxPacket(sacn.data(), 100, u, d, n));
    uint8_t junk[200] = {};
    CHECK_FALSE(ParseDmxPacket(junk, sizeof(junk), u, d, n));
}

TEST_CASE("ParseDmxPacket clamps the slot count to the bytes received", "[mediaserver]") {
    auto p = ArtNetPacket(1, { 1, 2, 3, 4 });
    p.resize(18 + 2);
    int u = 0, n = 0;
    const uint8_t* d = nullptr;
    REQUIRE(ParseDmxPacket(p.data(), p.size(), u, d, n));
    CHECK(n == 2);
}

TEST_CASE("Cell trigger fires once on entering the range and re-arms on leaving", "[mediaserver]") {
    Cell c;
    c.trigLow = 100;
    c.trigHigh = 150;
    CHECK_FALSE(c.UpdateTrigger(0));
    CHECK(c.UpdateTrigger(120));
    CHECK_FALSE(c.UpdateTrigger(130));
    CHECK_FALSE(c.UpdateTrigger(200));
    CHECK(c.UpdateTrigger(100));
}

TEST_CASE("ParamMap scales DMX onto the setting range", "[mediaserver]") {
    ParamMap ints{ 1, 1, "E_SLIDER_X", 0, 100 };
    CHECK(ints.ValueFor(0) == "0");
    CHECK(ints.ValueFor(255) == "100");
    CHECK(ints.ValueFor(128) == "50");
    ParamMap floats{ 1, 1, "E_SLIDER_Y", 0, 2.5 };
    CHECK(floats.ValueFor(255) == "2.50");
    CHECK(floats.ValueFor(0) == "0.00");
}

TEST_CASE("DecodeModelInput reads the 8-channel layout with a 16-bit dimmer", "[mediaserver]") {
    uint8_t full[8] = { 255, 255, 1, 2, 3, 4, 5, 6 };
    auto in = DecodeModelInput(full);
    CHECK(in.dimmer == 1.0);
    CHECK(in.r == 1);
    CHECK(in.g == 2);
    CHECK(in.b == 3);
    CHECK(in.effect == 4);
    CHECK(in.fade == 5);
    CHECK(in.strobe == 6);
    uint8_t fine[8] = { 0, 1, 0, 0, 0, 0, 0, 0 };
    CHECK(DecodeModelInput(fine).dimmer > 0.0);
    CHECK(DecodeModelInput(fine).dimmer < 1.0 / 256);
    uint8_t off[8] = {};
    CHECK(DecodeModelInput(off).dimmer == 0.0);
}

TEST_CASE("EffectBand splits 1-255 evenly and 0 means none", "[mediaserver]") {
    CHECK(EffectBand(0, 4) == -1);
    CHECK(EffectBand(10, 0) == -1);
    CHECK(EffectBand(1, 4) == 0);
    CHECK(EffectBand(64, 4) == 0);
    CHECK(EffectBand(65, 4) == 1);
    CHECK(EffectBand(255, 4) == 3);
    CHECK(EffectBand(255, 1) == 0);
}

TEST_CASE("StrobeBand picks the strobe and ramps its rate across the band", "[mediaserver]") {
    auto strobes = DefaultStrobes();
    REQUIRE(strobes.size() == 5);
    CHECK(StrobeBand(0, strobes, 100).index == -1);
    auto lo = StrobeBand(1, strobes, 100);
    CHECK(lo.index == 0);
    CHECK(lo.hz == strobes[0].minHz);
    auto hi = StrobeBand(51, strobes, 100);
    CHECK(hi.index == 0);
    CHECK(hi.hz == strobes[0].maxHz);
    CHECK(StrobeBand(52, strobes, 100).index == 1);
    CHECK(StrobeBand(52, strobes, 100).hz == strobes[1].minHz);
    CHECK(StrobeBand(255, strobes, 100).index == 4);
    CHECK(StrobeBand(51, strobes, 5).hz == 5); // capped at half the frame rate
    CHECK(StrobeBand(10, {}, 100).index == -1);
}

TEST_CASE("StrobeGate shapes", "[mediaserver]") {
    CHECK(StrobeGate(StrobeType::Flash, 0, 700, 0) == 1.0);
    CHECK(StrobeGate(StrobeType::Flash, 1, 100, 0) == 1.0);
    CHECK(StrobeGate(StrobeType::Flash, 1, 700, 0) == 0.0);
    CHECK(StrobeGate(StrobeType::RampUp, 1, 250, 0) == 0.25);
    CHECK(StrobeGate(StrobeType::RampDown, 1, 250, 0) == 0.75);
    CHECK(StrobeGate(StrobeType::Pulse, 1, 500, 0) > 0.999);
    CHECK(StrobeGate(StrobeType::Pulse, 1, 0, 0) < 0.001);
    int on = 0;
    for (uint32_t n = 0; n < 200; ++n) on += StrobeGate(StrobeType::RandomPixels, 1, 100, n) > 0 ? 1 : 0;
    CHECK(on > 50);
    CHECK(on < 150);
}

TEST_CASE("ComposeColor fades from the static colour to the effect, then dims and gates", "[mediaserver]") {
    ModelInput in;
    in.dimmer = 1.0;
    in.r = 100;
    xlColor eff(0, 200, 0);
    in.fade = 0;
    CHECK(ComposeColor(eff, in, 1.0) == xlColor(100, 0, 0));
    in.fade = 255;
    CHECK(ComposeColor(eff, in, 1.0) == xlColor(0, 200, 0));
    in.dimmer = 0.5;
    CHECK(ComposeColor(eff, in, 1.0) == xlColor(0, 100, 0));
    CHECK(ComposeColor(eff, in, 0.0) == xlBLACK);
}

TEST_CASE("ModelLibrary reuses freed slots", "[mediaserver]") {
    ModelLibrary lib;
    CHECK(lib.FreeSlot() == 0);
    lib.effects = { { "A", 0 }, { "C", 2 } };
    CHECK(lib.FreeSlot() == 1);
    CHECK(lib.FindSlot(2)->name == "C");
    CHECK(lib.FindSlot(1) == nullptr);
}

TEST_CASE("BasicPalette is a checked six-colour palette", "[mediaserver]") {
    auto p = BasicPalette();
    CHECK(p.find("C_BUTTON_Palette1=#FF0000,C_CHECKBOX_Palette1=1") == 0);
    CHECK(p.find("C_CHECKBOX_Palette6=1") != std::string::npos);
}

TEST_CASE("DmxInputListener stores injected universes", "[mediaserver]") {
    DmxInputListener l;
    uint8_t data[3] = { 10, 20, 30 };
    l.Inject(5, data, 3);
    CHECK(l.Get(5, 1) == 10);
    CHECK(l.Get(5, 3) == 30);
    CHECK(l.Get(5, 4) == 0);
    CHECK(l.Get(6, 1) == 0);
    CHECK(l.Get(5, 0) == 0);
    CHECK(l.Get(5, 513) == 0);
}

TEST_CASE("MediaServer config drops out-of-range cells, keyless params and duplicate slots on load", "[mediaserver]") {
    pugi::xml_document doc;
    doc.load_string(R"(<MediaServer rows="1" cols="2"><Cell index="5" model="A"/><Cell index="1" model="B"><Param key="" channel="3"/><Param key="E_SLIDER_Z" channel="999"/></Cell>
        <Library model="B"><Effect name="x" slot="3"/><Effect name="dup" slot="3"/><Effect name="bad" slot="99"/><Strobe name="s" type="Pulse" minHz="4" maxHz="2"/></Library></MediaServer>)");
    Config c;
    c.Load(doc.child("MediaServer"));
    CHECK(c.cells.count(5) == 0);
    REQUIRE(c.cells.count(1) == 1);
    REQUIRE(c.cells[1].params.size() == 1);
    CHECK(c.cells[1].params[0].channel == 512);
    REQUIRE(c.libraries["B"].effects.size() == 1);
    CHECK(c.libraries["B"].effects[0].name == "x");
    CHECK(c.SlotsUsed() == 4);
    REQUIRE(c.libraries["B"].strobes.size() == 1);
    CHECK(c.libraries["B"].strobes[0].type == StrobeType::Pulse);
    CHECK(c.libraries["B"].strobes[0].maxHz == 4);
}

TEST_CASE("SequentialPatch increments by the spacing and wraps to the next universe", "[mediaserver]") {
    auto p = SequentialPatch(3, 2, 1, 8);
    REQUIRE(p == std::vector<std::pair<int, int>>{ { 2, 1 }, { 2, 9 }, { 2, 17 } });

    // 505-512 still fits; the next model would cross 512
    p = SequentialPatch(3, 1, 497, 8);
    REQUIRE(p == std::vector<std::pair<int, int>>{ { 1, 497 }, { 1, 505 }, { 2, 1 } });

    // spacing below the footprint is raised to it; bad start values are clamped
    p = SequentialPatch(2, 0, 0, 3);
    REQUIRE(p == std::vector<std::pair<int, int>>{ { 1, 1 }, { 1, 9 } });

    p = SequentialPatch(2, 1, 1, 10);
    REQUIRE(p[1] == std::pair<int, int>{ 1, 11 });
    REQUIRE(SequentialPatch(0, 1, 1, 8).empty());
}

TEST_CASE("Cells load single-model and member forms and round-trip", "[mediaserver]") {
    pugi::xml_document doc;
    doc.load_string(R"(<MediaServer><Cell index="0" model="A" slot="2"/>
        <Cell index="1" label="Both"><Member model="A" slot="1"/><Member model="B" slot="0"/><Member model="A" slot="3"/><Member model="" slot="1"/><Member model="C" slot="99"/></Cell></MediaServer>)");
    Config c;
    c.Load(doc.child("MediaServer"));
    REQUIRE(c.cells[0].members.size() == 1);
    CHECK(c.cells[0].members[0].model == "A");
    CHECK(c.cells[0].members[0].slot == 2);
    // duplicate model, empty model and out-of-range slot are dropped
    REQUIRE(c.cells[1].members.size() == 2);
    CHECK(c.cells[1].members[1].model == "B");

    c.cells[1].SetMember("B", 4);
    c.cells[1].SetMember("D", 0);
    pugi::xml_document out;
    c.Save(out);
    Config r;
    r.Load(out.child("MediaServer"));
    REQUIRE(r.cells[1].members.size() == 3);
    CHECK(r.cells[1].label == "Both");
    CHECK(r.cells[1].FindMember("B")->slot == 4);
    CHECK(r.cells[1].FindMember("D") != nullptr);
    CHECK(r.cells[1].FindMember("Z") == nullptr);
    CHECK(r.cells[0].members.size() == 1);
}

TEST_CASE("DMX input interface and protocol options round-trip and default to all", "[mediaserver]") {
    Config c;
    CHECK(c.sacnIn);
    CHECK(c.artnetIn);
    CHECK(c.inputInterface.empty());
    CHECK(c.IsEmpty());
    c.inputInterface = "192.168.1.20";
    c.sacnIn = false;
    CHECK_FALSE(c.IsEmpty());
    pugi::xml_document out;
    c.Save(out);
    Config r;
    r.Load(out.child("MediaServer"));
    CHECK(r.inputInterface == "192.168.1.20");
    CHECK_FALSE(r.sacnIn);
    CHECK(r.artnetIn);
}

TEST_CASE("AcceptSender keeps senders on the chosen interface's subnet", "[mediaserver]") {
    CHECK(AcceptSender("10.0.0.5", "", ""));
    CHECK(AcceptSender("192.168.1.99", "192.168.1.20", "255.255.255.0"));
    CHECK_FALSE(AcceptSender("192.168.2.99", "192.168.1.20", "255.255.255.0"));
    CHECK(AcceptSender("10.1.2.3", "10.9.9.9", "255.0.0.0"));
    CHECK_FALSE(AcceptSender("", "192.168.1.20", "255.255.255.0"));
}

TEST_CASE("sACN multicast is joined on every local interface unless one is chosen", "[mediaserver]") {
    using V = std::vector<std::string>;
    CHECK(MulticastInterfaces("", { "172.17.128.1", "192.168.1.204", "fe80::1" }) == V{ "172.17.128.1", "192.168.1.204" });
    CHECK(MulticastInterfaces("192.168.1.204", { "172.17.128.1", "192.168.1.204" }) == V{ "192.168.1.204" });
    CHECK(MulticastInterfaces("", {}) == V{ "" });
}

TEST_CASE("DmxInputListener with both protocols off does not start", "[mediaserver]") {
    DmxInputListener l;
    CHECK_FALSE(l.Start({ 1 }, "", false, false));
    CHECK_FALSE(l.IsRunning());
}
