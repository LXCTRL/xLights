# DESIGN.md — xLights Media Server (branch `XLights-Media-Server`)

Design notes for this fork's feature work. Project-wide rules live in
[`AGENTS.md`](AGENTS.md); this file covers only what this branch adds or changes.

## Goal

_TBD — to be filled in once the changes are specified._

## Existing building blocks (reuse before writing new code)

| Need | Already in repo |
|---|---|
| Video decode | `src-core/media/VideoReader` (+ `FFmpegVideoReader`, `AVFoundationVideoReader`, `WindowsHardwareVideoReader`) |
| Video encode / transcode | `src-core/media/VideoWriter`, `VideoTranscoder` |
| Audio decode / playback | `src-core/media/AudioManager` (`IAudioDecoder` / `IAudioOutput`) |
| Live camera input | `src-core/media/LiveCameraCapture` |
| Image cache / embedded media in `.xsq` | `src-core/render/SequenceMedia` |
| HTTP / automation API | `src-core/render/AutomationHttp`, `AutomationService`, `SeqAutomation*` |
| Show state without UI | `src-core/render/xLightsShowContext`, `HeadlessRenderContext` |
| Offscreen GPU drawing | `src-core/render/OffscreenPreview`, `src-core/graphics/xlOffscreenSurface.h` |
| Output protocols | `src-core/outputs/` (sACN, ArtNet, DDP, …) |

## Constraints (from AGENTS.md)

- New core logic goes in `src-core/` (no wx includes); desktop UI in `src-ui-wx/`.
- No iPad work on this branch: no parity decisions, scorecard rows or iPad builds (see CLAUDE.md).
- Every `src-core/` change gets a Catch2 test in `tests/unit/`.
- New `.cpp` files may need `CMakeLists.txt`, `.cbp`, `.vcxproj` entries (AGENTS.md §5).
- Use `ObtainAccessToURL` for user-supplied paths; `FileExists()` for file checks.

## Design

**Sequence type (M1).** Stored as `<sequenceType>Media Server</sequenceType>`. Everywhere the code
treats "Effect" specially (no media, effect-sequence display mode, skip the view step), "Media Server"
does the same.

**Effect libraries (M6).** Each model has a library (`MediaServer::ModelLibrary`). Entry *k* is a real
effect on layer 0 of that model at slot *k* = `[k×10 s, (k+1)×10 s)`, so the normal Effect Settings /
Colour panels edit it and render/undo/save work unchanged. A library starts with basic effects
(Colour Wash, Chase, Twinkle, Bars, Shimmer, Butterfly, Spirals) the first time a model is used.
The Effects page (second tab of `src-ui-wx/media/MediaServerPanel`) adds/renames/removes entries,
copies one or all entries (and the strobe list) to other models, and edits the strobe list. The
sequence grows in blocks of 8 slots and is fully re-rendered when it grows.

**Grid (M2).** First tab of `MediaServerPanel`, which replaces the `Main Sequencer` AUI pane while a
Media Server sequence is open (`SetActive`, on new/open/close). A cell = a list of members, each
(model, library slot); clicking plays/stops all of them together. Grid, libraries and DMX mappings are saved as `<MediaServer>` in the xsq
(`src-core/render/MediaServer.h`, `Config::Load/Save`).

**Live output.** While a Media Server sequence is open, `MediaServerPanel::ComposeAndOutput` owns the
light output on every tab (normal `TimerOutput` is skipped). Each output tick it builds one frame:
every model loops its own live slot out of the rendered data, starting from when that slot was picked,
so any number of models play different effects at once. The frame is also drawn in the house preview and
any extra preview windows; `TimerRgbSeq` skips those (it would alternate the selected effect with this
frame, which looks like strobing) and only plays the selected effect in the Model Preview pane.

**DMX input (M3).** Tools ▸ DMX Input. DMX is set up only there and in the
model's Layout properties; the grid, cell editor and Effects page have no DMX controls.
- `MediaServer::DmxInputListener` receives sACN (5568, multicast joined per universe in use) and
  Art-Net (6454, universe = 15-bit port address) on a thread; values are read from the output timer.
- (M10) The dialog picks the network interface (All, or one local IPv4) and which protocols to
  receive, saved per sequence as `inputInterface` / `sacnIn` / `artnetIn` on `<MediaServer>`. The
  sockets still bind to any address, because a socket bound to a unicast IP gets no multicast or
  broadcast on Linux/macOS. With All, sACN multicast is joined on every local
  IPv4 (joining on "any" uses one NIC the system picks, e.g. Hyper-V's). With an interface chosen, it is joined on that NIC and packets
  from senders outside its subnet are dropped (`AcceptSender`). These settings also apply to the
  model patch channels.
- Cell trigger: universe/channel/low–high, edge-triggered: starts on entering the range,
  stops on leaving it. A click on the grid holds until the next edge.
- Effect channels: channel → one `E_SLIDER_*` effect setting (range from the effect's metadata JSON)
  or a colour adjustment. Applied at most every 100 ms, not recorded in undo, then re-rendered.
  A value curve on that setting wins.

**Model patch (M5).** Each model has `DMX Input Universe` (0 = not patched) and `DMX Input Address` in
its Layout properties, saved as `DmxInUniverse` / `DmxInAddress`. This is separate from the output
start channel.

**Entering a cell (M9).** Right-click ▸ Enter Cell (or click an empty cell) swaps the grid for that
cell's editor (`< Grid` returns). It lists the cell's members: Add Models (each model's first library
effect, or a new effect of one type for all of them), Change Effect (pick from that model's library or
a new one), Remove. Selecting a member plays it and opens it in Effect Settings / Colour, so its
parameters are edited with the normal panels. Dragging an effect from the Effects palette onto a member
replaces that member's effect; dropping on empty space asks which models get it. A drop adds a new
library entry with the panel's current settings, like a drop on the timeline. One member per model,
because a model plays one slot at a time. Members point at library effects, so the same effect is also
on that model's DMX Effect channel. The cell's DMX channels are on the Effect Channels tab of Tools ▸ DMX Input: Add lists
the sliders of the effects in the cell (plus colour adjustments) and patches the picks to consecutive
channels. A channel drives that setting on every member whose effect has it, and skips the others.
Saved as `<Member model slot/>` under `<Cell>`; an older `<Cell model slot>` loads as one member.

**Patch page (M8).** Tab of the Tools ▸ DMX Input dialog (changes apply at once, not on OK): one row per model with universe, address, the
DMX channel of each control (dimmer to strobe), library effect/strobe counts and notes (overlapping another model, running
past 512, DMX-type models whose input is ignored). Universe/address edit in place. Select rows (or
Select All), set start universe, start address and channels per model (≥ 8), then Patch Selected:
models take consecutive addresses in list order (`MediaServer::SequentialPatch`), a model that would
cross channel 512 starts the next universe at 1, and the start fields advance so the next selection
follows on. Unpatch Selected sets universe 0. Changes go through the same path as the Layout
properties (saved with the layout, not the sequence; not in sequence undo).

**Model channels (M7).** 8 channels from the model's address:

| # | Channel | Meaning |
|---|---|---|
| 1–2 | Dimmer (16 bit, coarse + fine) | master level for everything below |
| 3–5 | Red, Green, Blue | the static colour |
| 6 | Effect | 0 = none; 1–255 split evenly over the model's library (bands shown on the Effects page). Changing band restarts the effect |
| 7 | Effect Fade | mix: 0 = static RGB only, 255 = effect only; output = lerp(RGB, effect, fade) × dimmer |
| 8 | Strobe | 0 = open; 1–255 split evenly over the model's strobe list, rate rising minHz→maxHz across each band, capped at half the output frame rate |

Strobe types: Flash, Random Pixels, Pulse, Ramp Up, Ramp Down (default list, one band each ≈ 51
values). A DMX-selected effect takes priority over a grid-triggered one on the same model; a
grid-triggered effect on a patched model still follows that model's dimmer/strobe.

## Open questions

- "Effect Fade" is implemented as a live mix level. If it should instead be a fade *time* (crossfade
  duration when the effect channel changes), that is a different control.
- Input universes must differ from universes xLights outputs to, or it hears its own multicast.
- The house preview shows the composed output; effect previews in the panels show the raw effect.
- Wizard button uses a plain labelled button until there is artwork like the other three.



Ill have milestones, e.g. M101. Ill tell you when to work on each milestone

M1. When creating a "New Sequence" i have the option to choose between  musical sequence, Animation or Effect Sequence. I want a 4th option called "New Media Server", Have it act as a copy of "Effect Sequence" For now but i will edit it soon
M2. In a Media Server sequence, remove the timeline and add a grid of open spots, i want to be able to create "Effects" with lights and assign them to each spot, being able to edit speed, colours, and effect types for each box. 
M3. Under the tools tab, add the option "DMX Input" Where i can assign a given dmx universe, address and dmx value range to trigger each grid, and being able to assign a dmx channel to control each effect, speed, colour mixing, etc. 
M4. I also want the option to control each "Light" as a regular light from a dmx input, to control its dimmer, rgb, strobe. then ontop be able to control effects like specified in M3
M5. When i add a Model In Layout, each model have the option to add a universe and address,  
M6, I also want an Effects Page, where i can design my own effects for each model But each model starting with basic effects. I also want to be able to copy effects from one model to another. 
M7. I want the following Channels for each mode.   Dimmer, Red, Green, Blue, Effect, Effect Fade, Strobe.     Dimmer should be 16 bit, Red Green Blue should all be 8bit,  The effect channel should be split up to choose what effect to use per model from M6. And Effect Fade should fade the effect in from whatever was set beforehand, with dimmer, colours and stuff..      And the strobe channel should be segmented into different stobe effects specified in the effects page. Grouped within the 255 dmx values, e.g. 1-50 is a particular strobe, slowly speeding up the higher value i get until i get to the next strobe effect.
M8. Make a page called "Patch" where i can easily choose each models universe and DMX Address, and other details relating to the dmx input. I want to be able to select every model and mass patch, incrememnting one after the other
M9. On the grid, I want to be able to "Enter" a effect box, add what models i want, what effects, the paramaters of each effect, etc.     For each effect box i also want to be able to patch its speed, size, etc. Depending on what effects are used.        whe im entered in the effect i want to be able to drag effects from the effect tab area in aswell
M10. In the DMX Input tab, let me select what network interface to use, wether to receive artnet or SACN