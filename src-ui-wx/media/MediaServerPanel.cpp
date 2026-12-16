/***************************************************************
 * This source files comes from the xLights project
 * https://www.xlights.org
 * https://github.com/xLightsSequencer/xLights
 * See the github commit history for a record of contributing
 * developers.
 * Copyright claimed based on commit dates recorded in Github
 * License: https://github.com/xLightsSequencer/xLights/blob/master/License.txt
 **************************************************************/

#include "media/MediaServerPanel.h"

#include <wx/aui/aui.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/choicebk.h>
#include <wx/choicdlg.h>
#include <wx/dialog.h>
#include <wx/dnd.h>
#include <wx/grid.h>
#include <wx/listbox.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/notebook.h>
#include <wx/simplebook.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/textdlg.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <set>

#include <nlohmann/json.hpp>

#include "effects/EffectManager.h"
#include "effects/RenderableEffect.h"
#include "layout/ModelPreview.h"
#include "models/Model.h"
#include "render/CommandExecutor.h"
#include "render/Effect.h"
#include "render/EffectLayer.h"
#include "render/Element.h"
#include "render/SequenceElementCommands.h"
#include "render/SequenceElements.h"
#include "render/SequenceFile.h"
#include "sequencer/EffectsGrid.h"
#include "sequencer/EffectsPanel.h"
#include "sequencer/MainSequencer.h"
#include "utils/ip_utils.h"
#include "xLightsMain.h"

using namespace MediaServer;

namespace {

const int ID_MS_ENTER = wxNewId();
const int ID_MS_RENAME = wxNewId();
const int ID_MS_CLEAR = wxNewId();
const int ID_MS_DMX = wxNewId();

int SlotMidMS(int slot) { return SlotStartMS(slot) + SLOT_MS / 2; }

int ToInt(const wxString& s, int def, int lo, int hi) {
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str()) return def;
    return (int)std::clamp<long>(v, lo, hi);
}

double ToDouble(const wxString& s, double def) {
    char* end = nullptr;
    double v = std::strtod(s.c_str(), &end);
    return end == s.c_str() ? def : v;
}

// "lo-hi" of the DMX values that select item i of n with the given band function.
wxString BandRange(int i, int n, int (*band)(uint8_t, int)) {
    int lo = -1, hi = -1;
    for (int v = 1; v <= 255; ++v) {
        if (band((uint8_t)v, n) == i) {
            if (lo < 0) lo = v;
            hi = v;
        }
    }
    return lo < 0 ? wxString("-") : wxString::Format("%d-%d", lo, hi);
}

int StrobeIndex(uint8_t v, int n) {
    std::vector<StrobeDef> s(n);
    return StrobeBand(v, s, 1000).index;
}

struct SettingChoice {
    std::string key;
    std::string label;
    double min;
    double max;
};

// Sliders an effect exposes (from its metadata) plus the colour panel's adjustments.
std::vector<SettingChoice> SettingChoicesFor(RenderableEffect* re) {
    std::vector<SettingChoice> res;
    if (re != nullptr && re->HasMetadata()) {
        const auto& md = re->GetMetadata();
        if (md.contains("properties") && md["properties"].is_array()) {
            for (const auto& p : md["properties"]) {
                if (p.value("controlType", "") != "slider" || !p.contains("id")) continue;
                double div = std::max(1, p.value("divisor", 1));
                std::string id = p["id"].get<std::string>();
                res.push_back({ "E_SLIDER_" + id, p.value("label", id), p.value("min", 0.0) / div, p.value("max", 100.0) / div });
            }
        }
    }
    res.push_back({ "C_SLIDER_Brightness", "Colour: Brightness", 0, 400 });
    res.push_back({ "C_SLIDER_Color_HueAdjust", "Colour: Hue Adjust", -100, 100 });
    res.push_back({ "C_SLIDER_Color_SaturationAdjust", "Colour: Saturation Adjust", -100, 100 });
    res.push_back({ "C_SLIDER_Color_ValueAdjust", "Colour: Value Adjust", -100, 100 });
    return res;
}

wxString CellTitle(int idx, const Cell& c) {
    wxString t = wxString::Format("%d", idx + 1);
    if (!c.label.empty()) return t + " " + c.label;
    if (c.members.empty()) return t;
    t += " " + c.members[0].model;
    if (c.members.size() > 1) t += wxString::Format(" +%d", (int)c.members.size() - 1);
    return t;
}

// Union of the settings the given effects expose, first one wins on duplicate keys.
std::vector<SettingChoice> SettingChoicesForAll(xLightsFrame* frame, const std::vector<Effect*>& effects) {
    std::vector<SettingChoice> res;
    std::set<std::string> seen;
    for (Effect* e : effects) {
        for (const auto& c : SettingChoicesFor(frame->GetEffectManager().GetEffect(e->GetEffectIndex()))) {
            if (seen.insert(c.key).second) res.push_back(c);
        }
    }
    return res;
}

bool EffectHasSetting(xLightsFrame* frame, Effect* e, const std::string& key) {
    if (key.rfind("C_", 0) == 0) return true;
    for (const auto& c : SettingChoicesFor(frame->GetEffectManager().GetEffect(e->GetEffectIndex()))) {
        if (c.key == key) return true;
    }
    return false;
}

// Effects palette buttons drag an empty string; the dropped type is the Effects panel's
// current page (set before the drag starts), as for a drop on the timeline.
class CellDropTarget : public wxTextDropTarget {
public:
    explicit CellDropTarget(MediaServerPanel* panel) : _panel(panel) {}
    wxDragResult OnDragOver(wxCoord, wxCoord, wxDragResult) override { return wxDragCopy; }
    bool OnDrop(wxCoord x, wxCoord y) override {
        // changing state inside the nested drag loop crashes AppKit (see DragEffectBitmapButton)
        _panel->CallAfter([p = _panel, x, y]() { p->OnEffectDropped(x, y); });
        return true;
    }
    bool OnDropText(wxCoord, wxCoord, const wxString&) override { return true; }

private:
    MediaServerPanel* _panel;
};

wxGrid* MakeGrid(wxWindow* parent, const std::vector<wxString>& cols, int rows) {
    auto* g = new wxGrid(parent, wxID_ANY);
    g->CreateGrid(rows, (int)cols.size());
    for (size_t i = 0; i < cols.size(); ++i) {
        g->SetColLabelValue((int)i, cols[i]);
    }
    g->SetRowLabelSize(0);
    return g;
}

// Tools > DMX Input: cell triggers and effect parameter channels (M3). Per-model
// control channels (M5/M7) are set on each model in the Layout tab.
class DmxInputDialog : public wxDialog {
public:
    DmxInputDialog(wxWindow* parent, xLightsFrame* frame, Config& cfg, uint64_t packets, std::function<std::vector<Effect*>(int)> cellEffects) :
        wxDialog(parent, wxID_ANY, "DMX Input", wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
        _frame(frame), _cfg(cfg), _cellEffects(std::move(cellEffects)) {
        auto* top = new wxBoxSizer(wxVERTICAL);
        auto* net = new wxBoxSizer(wxHORIZONTAL);
        net->Add(new wxStaticText(this, wxID_ANY, "Network interface"), 0, wxALL | wxALIGN_CENTER_VERTICAL, 4);
        _iface = new wxChoice(this, wxID_ANY);
        _iface->Append("All interfaces");
        _ifaceIps.push_back("");
        for (const auto& ip : ip_utils::GetLocalIPs()) {
            if (ip.find(':') != std::string::npos) continue; // receive is IPv4 only
            _iface->Append(ip);
            _ifaceIps.push_back(ip);
        }
        if (!cfg.inputInterface.empty() && std::find(_ifaceIps.begin(), _ifaceIps.end(), cfg.inputInterface) == _ifaceIps.end()) {
            // keep a saved interface that is not up right now rather than silently dropping it
            _iface->Append(cfg.inputInterface + " (not found)");
            _ifaceIps.push_back(cfg.inputInterface);
        }
        _iface->SetSelection((int)(std::find(_ifaceIps.begin(), _ifaceIps.end(), cfg.inputInterface) - _ifaceIps.begin()));
        net->Add(_iface, 0, wxALL, 4);
        _sacn = new wxCheckBox(this, wxID_ANY, "Receive sACN (E1.31, port 5568)");
        _sacn->SetValue(cfg.sacnIn);
        _artnet = new wxCheckBox(this, wxID_ANY, "Receive Art-Net (port 6454)");
        _artnet->SetValue(cfg.artnetIn);
        net->Add(_sacn, 0, wxALL | wxALIGN_CENTER_VERTICAL, 4);
        net->Add(_artnet, 0, wxALL | wxALIGN_CENTER_VERTICAL, 4);
        top->Add(net, 0, wxLEFT | wxRIGHT | wxTOP, 4);
        _enable = new wxCheckBox(this, wxID_ANY, "Enable cell triggers and effect channels (patched models always listen)");
        _enable->SetValue(cfg.inputEnabled);
        top->Add(_enable, 0, wxALL, 8);
        top->Add(new wxStaticText(this, wxID_ANY, wxString::Format(
                     "Packets received so far: %llu. Use input universes that xLights does not output to.\n"
                     "Each model's 8 control channels (Dimmer, Dimmer fine, Red, Green, Blue, Effect, Effect Fade, Strobe)\n"
                     "are patched on the model itself: Layout tab > model properties > DMX Input Universe / Address.",
                     (unsigned long long)packets)), 0, wxLEFT | wxRIGHT, 8);

        auto* nb = new wxNotebook(this, wxID_ANY);

        auto* trigPage = new wxPanel(nb);
        auto* ts = new wxBoxSizer(wxVERTICAL);
        ts->Add(new wxStaticText(trigPage, wxID_ANY, "A cell plays when its channel enters Low..High. Universe 0 = no DMX trigger."), 0, wxALL, 4);
        _trig = MakeGrid(trigPage, { "Cell", "Universe", "Channel", "Low", "High" }, cfg.CellCount());
        for (int i = 0; i < cfg.CellCount(); ++i) {
            Cell c;
            auto it = cfg.cells.find(i);
            if (it != cfg.cells.end()) c = it->second;
            _trig->SetCellValue(i, 0, CellTitle(i, c));
            _trig->SetReadOnly(i, 0);
            _trig->SetCellValue(i, 1, wxString::Format("%d", c.trigUniverse));
            _trig->SetCellValue(i, 2, wxString::Format("%d", c.trigChannel));
            _trig->SetCellValue(i, 3, wxString::Format("%d", c.trigLow));
            _trig->SetCellValue(i, 4, wxString::Format("%d", c.trigHigh));
        }
        _trig->AutoSizeColumns();
        ts->Add(_trig, 1, wxEXPAND | wxALL, 4);
        trigPage->SetSizer(ts);
        nb->AddPage(trigPage, "Cell Triggers");

        auto* paramPage = new wxPanel(nb);
        auto* ps = new wxBoxSizer(wxVERTICAL);
        ps->Add(new wxStaticText(paramPage, wxID_ANY, "Each channel drives one setting on every effect in the cell that has it, scaled from 0-255 onto Min..Max.\n"
                                                          "These are also edited inside each cell (right-click a cell > Enter Cell)."), 0, wxALL, 4);
        _params = MakeGrid(paramPage, { "Cell", "Setting", "Universe", "Channel", "Min", "Max" }, 0);
        for (const auto& [idx, cell] : cfg.cells) {
            for (const auto& pm : cell.params) {
                AddParamRow(idx, pm);
            }
        }
        ps->Add(_params, 1, wxEXPAND | wxALL, 4);
        auto* pb = new wxBoxSizer(wxHORIZONTAL);
        auto* addParam = new wxButton(paramPage, wxID_ANY, "Add...");
        auto* delParam = new wxButton(paramPage, wxID_ANY, "Remove");
        pb->Add(addParam, 0, wxALL, 4);
        pb->Add(delParam, 0, wxALL, 4);
        ps->Add(pb);
        paramPage->SetSizer(ps);
        nb->AddPage(paramPage, "Effect Channels");
        addParam->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnAddParam(); });
        delParam->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { RemoveSelected(); });

        top->Add(nb, 1, wxEXPAND | wxALL, 8);
        top->Add(CreateButtonSizer(wxOK | wxCANCEL), 0, wxEXPAND | wxALL, 8);
        SetSizer(top);
        SetSize(FromDIP(wxSize(720, 560)));
    }

    void Store() {
        _trig->SaveEditControlValue();
        _params->SaveEditControlValue();
        _cfg.inputEnabled = _enable->GetValue();
        _cfg.inputInterface = _ifaceIps[std::max(0, _iface->GetSelection())];
        _cfg.sacnIn = _sacn->GetValue();
        _cfg.artnetIn = _artnet->GetValue();
        for (int i = 0; i < _trig->GetNumberRows(); ++i) {
            int u = ToInt(_trig->GetCellValue(i, 1), 0, 0, 63999);
            if (_cfg.cells.find(i) == _cfg.cells.end() && u == 0) continue;
            Cell& c = _cfg.cells[i];
            c.trigUniverse = u;
            c.trigChannel = ToInt(_trig->GetCellValue(i, 2), 1, 1, 512);
            c.trigLow = ToInt(_trig->GetCellValue(i, 3), 1, 0, 255);
            c.trigHigh = ToInt(_trig->GetCellValue(i, 4), 255, 0, 255);
        }
        for (auto& [idx, c] : _cfg.cells) {
            c.params.clear();
        }
        for (int r = 0; r < _params->GetNumberRows(); ++r) {
            int idx = ToInt(_params->GetCellValue(r, 0), 0, 1, _cfg.CellCount()) - 1;
            ParamMap pm;
            pm.key = _paramKeys[r];
            pm.universe = ToInt(_params->GetCellValue(r, 2), 1, 1, 63999);
            pm.channel = ToInt(_params->GetCellValue(r, 3), 1, 1, 512);
            pm.min = ToDouble(_params->GetCellValue(r, 4), 0);
            pm.max = ToDouble(_params->GetCellValue(r, 5), 100);
            if (idx >= 0 && !pm.key.empty()) _cfg.cells[idx].params.push_back(pm);
        }
    }

private:
    void AddParamRow(int idx, const ParamMap& pm) {
        int r = _params->GetNumberRows();
        _params->AppendRows(1);
        _paramKeys.push_back(pm.key);
        _params->SetCellValue(r, 0, wxString::Format("%d", idx + 1));
        _params->SetReadOnly(r, 0);
        _params->SetCellValue(r, 1, pm.key);
        _params->SetReadOnly(r, 1);
        _params->SetCellValue(r, 2, wxString::Format("%d", pm.universe));
        _params->SetCellValue(r, 3, wxString::Format("%d", pm.channel));
        _params->SetCellValue(r, 4, wxString::Format("%g", pm.min));
        _params->SetCellValue(r, 5, wxString::Format("%g", pm.max));
        _params->AutoSizeColumns();
    }

    void RemoveSelected() {
        auto rows = _params->GetSelectedRows();
        int r = rows.IsEmpty() ? _params->GetGridCursorRow() : rows[0];
        if (r < 0 || r >= _params->GetNumberRows()) return;
        _params->DeleteRows(r, 1);
        _paramKeys.erase(_paramKeys.begin() + r);
    }

    void OnAddParam() {
        wxArrayString cellNames;
        std::vector<int> cellIdx;
        for (const auto& [idx, c] : _cfg.cells) {
            if (_cellEffects(idx).empty()) continue;
            cellNames.Add(CellTitle(idx, c));
            cellIdx.push_back(idx);
        }
        if (cellIdx.empty()) {
            wxMessageBox("Assign an effect to a cell first.", "DMX Input", wxOK, this);
            return;
        }
        int ci = wxGetSingleChoiceIndex("Cell", "Add Effect Channel", cellNames, this);
        if (ci < 0) return;
        int idx = cellIdx[ci];
        auto choices = SettingChoicesForAll(_frame, _cellEffects(idx));
        wxArrayString names;
        for (const auto& c : choices) {
            names.Add(wxString::Format("%s  (%g to %g)", c.label, c.min, c.max));
        }
        int si = wxGetSingleChoiceIndex("Setting to control", "Add Effect Channel", names, this);
        if (si < 0) return;
        ParamMap pm;
        pm.key = choices[si].key;
        pm.min = choices[si].min;
        pm.max = choices[si].max;
        pm.universe = std::max(1, _cfg.cells[idx].trigUniverse);
        AddParamRow(idx, pm);
    }

    xLightsFrame* _frame;
    Config& _cfg;
    std::function<std::vector<Effect*>(int)> _cellEffects;
    wxCheckBox* _enable;
    wxChoice* _iface;
    std::vector<std::string> _ifaceIps; // choice index -> IP, "" = all
    wxCheckBox* _sacn;
    wxCheckBox* _artnet;
    wxGrid* _trig;
    wxGrid* _params;
    std::vector<std::string> _paramKeys;
};

} // namespace

MediaServerPanel::MediaServerPanel(wxWindow* parent, xLightsFrame* frame, wxAuiManager* mgr) :
    wxPanel(parent, wxID_ANY), _frame(frame), _mgr(mgr), _input(std::make_unique<DmxInputListener>()) {
    auto* top = new wxBoxSizer(wxVERTICAL);
    auto* bar = new wxBoxSizer(wxHORIZONTAL);
    auto* stop = new wxButton(this, wxID_ANY, "Stop All");
    auto* dmx = new wxButton(this, wxID_ANY, "DMX Input...");
    _status = new wxStaticText(this, wxID_ANY, "");
    bar->Add(stop, 0, wxALL, 4);
    bar->Add(dmx, 0, wxALL, 4);
    bar->Add(_status, 1, wxALL | wxALIGN_CENTER_VERTICAL, 4);
    top->Add(bar, 0, wxEXPAND);

    _notebook = new wxNotebook(this, wxID_ANY);
    _gridBook = new wxSimplebook(_notebook);
    _gridPage = new wxPanel(_gridBook);
    _grid = new wxGridSizer(DEFAULT_ROWS, DEFAULT_COLS, 4, 4);
    _gridPage->SetSizer(_grid);
    _gridBook->AddPage(_gridPage, "");
    _gridBook->AddPage(CreateCellEditor(_gridBook), "");
    _notebook->AddPage(_gridBook, "Grid");
    _notebook->AddPage(CreateEffectsPage(_notebook), "Effects");
    _notebook->AddPage(CreatePatchPage(_notebook), "Patch");
    top->Add(_notebook, 1, wxEXPAND | wxALL, 4);
    SetSizer(top);

    stop->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { StopAll(); });
    dmx->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ShowDmxInputDialog(); });
    _notebook->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this](wxBookCtrlEvent& e) {
        if (e.GetSelection() == 1) RefreshModels();
        else if (e.GetSelection() == 2) RefreshPatch();
        else if (_editCell >= 0) RefreshCellEditor();
        else UpdateCells();
        e.Skip();
    });
}

MediaServerPanel::~MediaServerPanel() {
    _input->Stop();
}

// ---------------------------------------------------------------- helpers

MediaServer::Config* MediaServerPanel::Config() const {
    SequenceFile* sf = xLightsFrame::CurrentSeqXmlFile;
    return (sf != nullptr && sf->IsMediaServer()) ? &sf->GetMediaServer() : nullptr;
}

MediaServer::ModelLibrary* MediaServerPanel::Library(const std::string& model) const {
    auto* cfg = Config();
    if (cfg == nullptr) return nullptr;
    auto it = cfg->libraries.find(model);
    return it == cfg->libraries.end() ? nullptr : &it->second;
}

Effect* MediaServerPanel::EffectAt(const std::string& model, int slot) const {
    if (model.empty() || slot < 0) return nullptr;
    Element* el = _frame->GetSequenceElements().GetElement(model);
    if (el == nullptr || el->GetEffectLayerCount() == 0) return nullptr;
    return el->GetEffectLayer(0)->GetEffectByTime(SlotMidMS(slot));
}

std::vector<std::pair<std::string, Effect*>> MediaServerPanel::CellEffects(int idx) const {
    std::vector<std::pair<std::string, Effect*>> res;
    auto* cfg = Config();
    if (cfg == nullptr) return res;
    auto it = cfg->cells.find(idx);
    if (it == cfg->cells.end()) return res;
    for (const auto& m : it->second.members) {
        if (Effect* e = EffectAt(m.model, m.slot); e != nullptr) res.emplace_back(m.model, e);
    }
    return res;
}

// Live while every member still plays its slot (another cell may have taken a model since).
bool MediaServerPanel::CellLive(int idx) const {
    auto* cfg = Config();
    if (cfg == nullptr || CellEffects(idx).empty()) return false;
    for (const auto& m : cfg->cells.at(idx).members) {
        if (EffectAt(m.model, m.slot) == nullptr) continue;
        auto it = _gridLive.find(m.model);
        if (it == _gridLive.end() || it->second.slot != m.slot) return false;
    }
    return true;
}

std::vector<std::string> MediaServerPanel::ModelNames() const {
    std::vector<std::string> names;
    for (const auto& [name, m] : _frame->AllModels) {
        if (m->GetDisplayAs() != DisplayAsType::ModelGroup) names.push_back(name);
    }
    return names;
}

void MediaServerPanel::SelectForEdit(const std::string& model, int slot) {
    auto& seq = _frame->GetSequenceElements();
    seq.UnSelectAllEffects();
    Effect* e = seq.SelectEffectUsingElementLayerTime(model, 0, SlotMidMS(slot));
    if (e != nullptr) {
        _frame->GetMainSequencer()->PanelEffectGrid->RaiseSelectedEffectChanged(e, false, true);
    }
}

long MediaServerPanel::NowMS() const {
    return (long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - _epoch).count();
}

// ---------------------------------------------------------------- activation

void MediaServerPanel::SetActive(bool active) {
    _active = active;
    _mgr->GetPane("Main Sequencer").Show(!active);
    _mgr->GetPane("MediaServer").Show(active);
    _mgr->Update();
    _gridLive.clear();
    _dmxLive.clear();
    _lastParamValues.clear();
    LeaveCell();
    if (active) {
        EnsureDuration();
        BuildGrid();
        RefreshModels();
        _frame->StartOutputTimer();
    }
    RestartInput();
}

void MediaServerPanel::EnsureDuration() {
    auto* cfg = Config();
    SequenceFile* sf = xLightsFrame::CurrentSeqXmlFile;
    if (cfg == nullptr) return;
    // grow in blocks of 8 slots: every resize reallocates the rendered data and needs a full render
    int slots = ((std::max(1, cfg->SlotsUsed()) + 7) / 8) * 8;
    int needed = slots * SLOT_MS;
    if (sf->GetSequenceDurationMS() < needed) {
        sf->SetSequenceDurationMS(needed);
        _frame->UpdateSequenceLength();
        _frame->RenderAll();
    }
}

// ---------------------------------------------------------------- library editing

int MediaServerPanel::AddLibraryEffect(const std::string& model, const std::string& name, const std::string& type,
                                       const std::string& settings, const std::string& palette) {
    auto* cfg = Config();
    if (cfg == nullptr) return -1;
    ModelLibrary& lib = cfg->libraries[model];
    int slot = lib.FreeSlot();
    if (slot < 0) {
        wxMessageBox(wxString::Format("%s already has %d effects.", model, MAX_LIBRARY), "Media Server", wxOK, this);
        return -1;
    }
    auto& seq = _frame->GetSequenceElements();
    auto& exec = seq.GetCommandExecutor();
    Element* el = seq.GetElement(model);
    if (el == nullptr) {
        el = ElementEdits::AddModel(seq, (int)seq.GetElementCount(), model);
    }
    if (el == nullptr) return -1;
    if (el->GetEffectLayerCount() == 0) {
        exec.InsertLayer(el, 0);
    }
    if (Effect* old = EffectAt(model, slot); old != nullptr) {
        exec.DeleteEffect(old);
    }
    exec.AddEffect(el->GetEffectLayer(0), type, settings, palette, SlotStartMS(slot), SlotEndMS(slot), EFFECT_NOT_SELECTED, false);
    lib.effects.push_back({ name, slot });
    seq.IncrementChangeCount(nullptr);
    _frame->RequestRenderForModel(model, SlotStartMS(slot), SlotEndMS(slot));
    return slot;
}

void MediaServerPanel::SeedLibrary(const std::string& model) {
    auto* cfg = Config();
    if (cfg == nullptr) return;
    {
        ScopedCommandBatch batch(_frame->GetSequenceElements().GetCommandExecutor(), "Add Basic Effects");
        for (const auto& [name, type] : BasicEffects()) {
            AddLibraryEffect(model, name, type, "", BasicPalette());
        }
    }
    if (cfg->libraries[model].strobes.empty()) {
        cfg->libraries[model].strobes = DefaultStrobes();
    }
    EnsureDuration();
}

void MediaServerPanel::CopyEntry(const std::string& from, int slot, const std::string& to) {
    auto* lib = Library(from);
    Effect* e = EffectAt(from, slot);
    const LibraryEntry* entry = lib != nullptr ? lib->FindSlot(slot) : nullptr;
    if (e == nullptr || entry == nullptr) return;
    AddLibraryEffect(to, entry->name, e->GetEffectName(), e->GetSettingsAsString(), e->GetPaletteAsString());
}

// ---------------------------------------------------------------- grid page

void MediaServerPanel::BuildGrid() {
    auto* cfg = Config();
    if (cfg == nullptr) return;
    for (auto* b : _buttons) b->Destroy();
    _buttons.clear();
    _grid->SetRows(cfg->rows);
    _grid->SetCols(cfg->cols);
    for (int i = 0; i < cfg->CellCount(); ++i) {
        auto* b = new wxButton(_gridPage, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(110, 70)), wxBU_EXACTFIT);
        b->SetClientData(reinterpret_cast<void*>((intptr_t)i));
        b->Bind(wxEVT_BUTTON, &MediaServerPanel::OnCellClick, this);
        b->Bind(wxEVT_CONTEXT_MENU, &MediaServerPanel::OnCellRightClick, this);
        _grid->Add(b, 1, wxEXPAND);
        _buttons.push_back(b);
    }
    UpdateCells();
    _gridPage->Layout();
}

void MediaServerPanel::UpdateCells() {
    auto* cfg = Config();
    if (cfg == nullptr) return;
    for (int idx = 0; idx < (int)_buttons.size(); ++idx) {
        wxString text = wxString::Format("%d", idx + 1);
        bool live = false;
        if (!CellEffects(idx).empty()) {
            const Cell& c = cfg->cells.at(idx);
            const CellMember& first = c.members[0];
            const LibraryEntry* entry = Library(first.model) != nullptr ? Library(first.model)->FindSlot(first.slot) : nullptr;
            wxString models = first.model;
            if (c.members.size() > 1) models += wxString::Format(" +%d", (int)c.members.size() - 1);
            text += "\n" + wxString(!c.label.empty() ? c.label : (entry ? entry->name : std::string("?"))) + "\n" + models;
            live = CellLive(idx);
        } else {
            text += "\n(empty)";
        }
        _buttons[idx]->SetLabel(text);
        _buttons[idx]->SetToolTip("Click to play / stop. Right-click to enter (edit), rename or clear.");
        _buttons[idx]->SetBackgroundColour(live ? wxColour(40, 160, 60) : wxNullColour);
    }
}

void MediaServerPanel::TriggerCell(int idx) {
    auto* cfg = Config();
    if (cfg == nullptr || CellEffects(idx).empty()) return;
    long now = NowMS(); // one start time keeps the members in step
    for (const auto& m : cfg->cells.at(idx).members) {
        if (EffectAt(m.model, m.slot) != nullptr) _gridLive[m.model] = { m.slot, now };
    }
    UpdateCells();
}

void MediaServerPanel::StopAll() {
    _gridLive.clear();
    UpdateCells();
}

void MediaServerPanel::OnCellClick(wxCommandEvent& event) {
    auto* b = dynamic_cast<wxButton*>(event.GetEventObject());
    if (b == nullptr) return;
    int idx = (int)(intptr_t)b->GetClientData();
    if (CellEffects(idx).empty()) {
        CallAfter([this, idx]() { EnterCell(idx); });
        return;
    }
    const Cell& c = Config()->cells.at(idx);
    if (CellLive(idx)) {
        for (const auto& m : c.members) {
            auto it = _gridLive.find(m.model);
            if (it != _gridLive.end() && it->second.slot == m.slot) _gridLive.erase(it);
        }
        UpdateCells();
    } else {
        TriggerCell(idx);
        auto effects = CellEffects(idx);
        SelectForEdit(effects[0].first, effects[0].second->GetStartTimeMS() / SLOT_MS);
    }
}

void MediaServerPanel::OnCellRightClick(wxContextMenuEvent& event) {
    auto* b = dynamic_cast<wxButton*>(event.GetEventObject());
    if (b == nullptr) return;
    int idx = (int)(intptr_t)b->GetClientData();
    wxMenu menu;
    menu.Append(ID_MS_ENTER, "Enter Cell...");
    menu.Append(ID_MS_RENAME, "Rename...")->Enable(Config() != nullptr && Config()->cells.count(idx) > 0);
    menu.Append(ID_MS_CLEAR, "Clear Cell")->Enable(Config() != nullptr && Config()->cells.count(idx) > 0);
    menu.AppendSeparator();
    menu.Append(ID_MS_DMX, "DMX Input...");
    int id = b->GetPopupMenuSelectionFromUser(menu);
    if (id == ID_MS_ENTER) CallAfter([this, idx]() { EnterCell(idx); });
    else if (id == ID_MS_RENAME) RenameCell(idx);
    else if (id == ID_MS_CLEAR) ClearCell(idx);
    else if (id == ID_MS_DMX) CallAfter([this]() { ShowDmxInputDialog(); }); // it rebuilds the grid, destroying this button
}

void MediaServerPanel::RenameCell(int idx) {
    auto* cfg = Config();
    if (cfg == nullptr || !cfg->cells.count(idx)) return;
    wxTextEntryDialog dlg(this, "Cell label (empty = library effect name)", wxString::Format("Cell %d", idx + 1), cfg->cells[idx].label);
    if (dlg.ShowModal() != wxID_OK) return;
    cfg->cells[idx].label = dlg.GetValue().ToStdString();
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    UpdateCells();
    if (_editCell == idx) RefreshCellEditor();
}

void MediaServerPanel::ClearCell(int idx) {
    auto* cfg = Config();
    if (cfg == nullptr) return;
    // the effect stays in the model's library; only the cell is emptied
    cfg->cells.erase(idx);
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    UpdateCells();
}

// ---------------------------------------------------------------- cell editor

wxPanel* MediaServerPanel::CreateCellEditor(wxWindow* parent) {
    auto* page = new wxPanel(parent);
    auto* col = new wxBoxSizer(wxVERTICAL);

    auto* bar = new wxBoxSizer(wxHORIZONTAL);
    auto* back = new wxButton(page, wxID_ANY, "< Grid");
    auto* play = new wxButton(page, wxID_ANY, "Play / Stop");
    auto* rename = new wxButton(page, wxID_ANY, "Rename...");
    _editTitle = new wxStaticText(page, wxID_ANY, "");
    bar->Add(back, 0, wxALL, 2);
    bar->Add(_editTitle, 1, wxALL | wxALIGN_CENTER_VERTICAL, 6);
    bar->Add(play, 0, wxALL, 2);
    bar->Add(rename, 0, wxALL, 2);
    col->Add(bar, 0, wxEXPAND);

    auto* row = new wxBoxSizer(wxHORIZONTAL);
    auto* left = new wxBoxSizer(wxVERTICAL);
    left->Add(new wxStaticText(page, wxID_ANY, "Models in this cell. Select one to edit its effect in Effect Settings / Colour;\n"
                                               "drag an effect from the Effects palette onto a model (or the empty space) to use it."),
              0, wxALL, 2);
    _memberList = new wxListBox(page, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(320, -1)));
    _memberList->SetDropTarget(new CellDropTarget(this));
    left->Add(_memberList, 1, wxEXPAND | wxALL, 2);
    auto* mb = new wxBoxSizer(wxHORIZONTAL);
    auto* addM = new wxButton(page, wxID_ANY, "Add Models...");
    auto* chgM = new wxButton(page, wxID_ANY, "Change Effect...");
    auto* delM = new wxButton(page, wxID_ANY, "Remove");
    mb->Add(addM, 0, wxALL, 2);
    mb->Add(chgM, 0, wxALL, 2);
    mb->Add(delM, 0, wxALL, 2);
    left->Add(mb);
    row->Add(left, 1, wxEXPAND);

    auto* right = new wxBoxSizer(wxVERTICAL);
    right->Add(new wxStaticText(page, wxID_ANY, "DMX channels: each drives a setting (speed, size...) on every effect here that has it,\n"
                                                "scaled from 0-255 onto Min..Max. Needs Enable in Tools > DMX Input."),
               0, wxALL, 2);
    _cellParams = MakeGrid(page, { "Setting", "Universe", "Channel", "Min", "Max" }, 0);
    _cellParams->Bind(wxEVT_GRID_CELL_CHANGED, &MediaServerPanel::OnCellParamChanged, this);
    right->Add(_cellParams, 1, wxEXPAND | wxALL, 2);
    auto* pb = new wxBoxSizer(wxHORIZONTAL);
    auto* addP = new wxButton(page, wxID_ANY, "Add Channels...");
    auto* delP = new wxButton(page, wxID_ANY, "Remove");
    pb->Add(addP, 0, wxALL, 2);
    pb->Add(delP, 0, wxALL, 2);
    right->Add(pb);
    row->Add(right, 1, wxEXPAND);
    col->Add(row, 1, wxEXPAND);
    page->SetSizer(col);

    back->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { LeaveCell(); });
    play->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (_editCell < 0) return;
        if (CellLive(_editCell)) {
            for (const auto& m : Config()->cells[_editCell].members) {
                auto it = _gridLive.find(m.model);
                if (it != _gridLive.end() && it->second.slot == m.slot) _gridLive.erase(it);
            }
        } else {
            TriggerCell(_editCell);
        }
    });
    rename->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        if (_editCell >= 0) RenameCell(_editCell);
    });
    _memberList->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) {
        int i = SelectedMember();
        if (i < 0) return;
        const CellMember& m = Config()->cells[_editCell].members[i];
        if (EffectAt(m.model, m.slot) == nullptr) return;
        _gridLive[m.model] = { m.slot, NowMS() };
        SelectForEdit(m.model, m.slot);
    });
    addM->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnAddMembers(); });
    chgM->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnChangeMemberEffect(); });
    delM->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnRemoveMember(); });
    addP->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnAddCellParams(); });
    delP->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        auto* cfg = Config();
        int r = _cellParams->GetGridCursorRow();
        if (cfg == nullptr || _editCell < 0 || r < 0 || r >= (int)cfg->cells[_editCell].params.size()) return;
        auto& params = cfg->cells[_editCell].params;
        params.erase(params.begin() + r);
        _frame->GetSequenceElements().IncrementChangeCount(nullptr);
        RestartInput();
        RefreshCellEditor();
    });
    return page;
}

void MediaServerPanel::EnterCell(int idx) {
    auto* cfg = Config();
    if (cfg == nullptr || idx < 0 || idx >= cfg->CellCount()) return;
    _editCell = idx;
    cfg->cells[idx]; // entering an empty cell creates it
    _gridBook->SetSelection(1);
    RefreshCellEditor();
}

void MediaServerPanel::LeaveCell() {
    if (auto* cfg = Config(); cfg != nullptr && _editCell >= 0) {
        // an entered-then-abandoned empty cell is not kept
        auto it = cfg->cells.find(_editCell);
        if (it != cfg->cells.end() && it->second.members.empty() && it->second.params.empty() && !it->second.HasTrigger() && it->second.label.empty()) {
            cfg->cells.erase(it);
        }
    }
    _editCell = -1;
    if (_gridBook != nullptr) _gridBook->SetSelection(0);
    UpdateCells();
}

void MediaServerPanel::RefreshCellEditor() {
    auto* cfg = Config();
    if (cfg == nullptr || _editCell < 0) return;
    const Cell& c = cfg->cells[_editCell];
    _editTitle->SetLabel("Cell " + CellTitle(_editCell, c) + (c.HasTrigger() ? wxString::Format("   (DMX trigger U%d ch%d %d-%d)", c.trigUniverse, c.trigChannel, c.trigLow, c.trigHigh) : wxString()));
    int keep = _memberList->GetSelection();
    _memberList->Clear();
    for (const auto& m : c.members) {
        Effect* e = EffectAt(m.model, m.slot);
        const LibraryEntry* entry = Library(m.model) != nullptr ? Library(m.model)->FindSlot(m.slot) : nullptr;
        _memberList->Append(wxString::Format("%s: %s (%s)", m.model, entry ? entry->name : std::string("?"), e ? e->GetEffectName() : std::string("missing")));
    }
    if (keep != wxNOT_FOUND && keep < (int)_memberList->GetCount()) _memberList->SetSelection(keep);

    if (_cellParams->GetNumberRows() > 0) _cellParams->DeleteRows(0, _cellParams->GetNumberRows());
    _cellParams->AppendRows((int)c.params.size());
    for (int r = 0; r < (int)c.params.size(); ++r) {
        const ParamMap& pm = c.params[r];
        _cellParams->SetCellValue(r, 0, pm.key);
        _cellParams->SetReadOnly(r, 0);
        _cellParams->SetCellValue(r, 1, wxString::Format("%d", pm.universe));
        _cellParams->SetCellValue(r, 2, wxString::Format("%d", pm.channel));
        _cellParams->SetCellValue(r, 3, wxString::Format("%g", pm.min));
        _cellParams->SetCellValue(r, 4, wxString::Format("%g", pm.max));
    }
    _cellParams->AutoSizeColumns();
    _gridBook->GetPage(1)->Layout();
}

int MediaServerPanel::SelectedMember() const {
    auto* cfg = Config();
    int sel = _memberList->GetSelection();
    if (cfg == nullptr || _editCell < 0 || sel == wxNOT_FOUND) return -1;
    return sel < (int)cfg->cells[_editCell].members.size() ? sel : -1;
}

int MediaServerPanel::PickLibraryEffect(const std::string& model, const wxString& title) {
    if (Library(model) == nullptr || Library(model)->effects.empty()) SeedLibrary(model);
    ModelLibrary* lib = Library(model);
    if (lib == nullptr) return -1;
    wxArrayString entries;
    for (const auto& e : lib->effects) {
        Effect* ef = EffectAt(model, e.slot);
        entries.Add(wxString::Format("%s (%s)", e.name, ef ? ef->GetEffectName() : std::string("?")));
    }
    entries.Add("New effect...");
    int choice = wxGetSingleChoiceIndex("Effect from " + model + "'s library (Effects page)", title, entries, this);
    if (choice < 0) return -1;
    if (choice < (int)lib->effects.size()) return lib->effects[choice].slot;
    wxArrayString types;
    for (RenderableEffect* re : _frame->GetEffectManager()) {
        if (re != nullptr) types.Add(re->Name());
    }
    wxSingleChoiceDialog effDlg(this, "Effect type", title, types);
    if (effDlg.ShowModal() != wxID_OK) return -1;
    std::string type = effDlg.GetStringSelection().ToStdString();
    int slot = AddLibraryEffect(model, type, type, "", BasicPalette());
    EnsureDuration();
    return slot;
}

void MediaServerPanel::OnAddMembers() {
    auto* cfg = Config();
    if (cfg == nullptr || _editCell < 0) return;
    Cell& c = cfg->cells[_editCell];
    wxArrayString models;
    for (const auto& n : ModelNames()) {
        if (c.FindMember(n) == nullptr) models.Add(n);
    }
    if (models.IsEmpty()) {
        wxMessageBox("Every model is already in this cell (or there are no models in the layout).", "Media Server", wxOK, this);
        return;
    }
    wxMultiChoiceDialog dlg(this, "Models to add to this cell", wxString::Format("Cell %d", _editCell + 1), models);
    if (dlg.ShowModal() != wxID_OK || dlg.GetSelections().IsEmpty()) return;

    wxArrayString choices;
    choices.Add("Each model's first library effect");
    for (RenderableEffect* re : _frame->GetEffectManager()) {
        if (re != nullptr) choices.Add("New: " + re->Name());
    }
    int choice = wxGetSingleChoiceIndex("Effect for the added models (change one later with Change Effect, or drag an effect on it)",
                                        wxString::Format("Cell %d", _editCell + 1), choices, this);
    if (choice < 0) return;
    {
        ScopedCommandBatch batch(_frame->GetSequenceElements().GetCommandExecutor(), "Add Models To Cell");
        for (int i : dlg.GetSelections()) {
            std::string model = models[i].ToStdString();
            int slot;
            if (choice == 0) {
                if (Library(model) == nullptr || Library(model)->effects.empty()) SeedLibrary(model);
                slot = Library(model) != nullptr && !Library(model)->effects.empty() ? Library(model)->effects[0].slot : -1;
            } else {
                std::string type = choices[choice].Mid(5).ToStdString();
                slot = AddLibraryEffect(model, type, type, "", BasicPalette());
            }
            if (slot >= 0) cfg->cells[_editCell].SetMember(model, slot);
        }
    }
    EnsureDuration();
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    TriggerCell(_editCell);
    RefreshCellEditor();
}

void MediaServerPanel::OnChangeMemberEffect() {
    int i = SelectedMember();
    if (i < 0) {
        wxMessageBox("Select a model in the cell.", "Media Server", wxOK, this);
        return;
    }
    std::string model = Config()->cells[_editCell].members[i].model;
    int slot = PickLibraryEffect(model, wxString::Format("Cell %d: %s", _editCell + 1, model));
    if (slot < 0) return;
    Config()->cells[_editCell].SetMember(model, slot);
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    TriggerCell(_editCell);
    RefreshCellEditor();
    SelectForEdit(model, slot);
}

void MediaServerPanel::OnRemoveMember() {
    int i = SelectedMember();
    if (i < 0) return;
    auto& members = Config()->cells[_editCell].members;
    // the effect stays in the model's library
    if (auto it = _gridLive.find(members[i].model); it != _gridLive.end() && it->second.slot == members[i].slot) _gridLive.erase(it);
    members.erase(members.begin() + i);
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    RefreshCellEditor();
}

void MediaServerPanel::OnEffectDropped(int x, int y) {
    auto* cfg = Config();
    if (cfg == nullptr || _editCell < 0) return;
    EffectsPanel* ep = _frame->GetEffectsPanel();
    int page = ep->EffectChoicebook->GetSelection();
    if (page == wxNOT_FOUND) return;
    std::string type = ep->EffectChoicebook->GetPageText(page).ToStdString();
    std::string palette;
    std::string settings = _frame->GetEffectTextFromWindows(palette);

    std::vector<std::string> targets;
    int row = _memberList->HitTest(wxPoint(x, y));
    if (row != wxNOT_FOUND && row < (int)cfg->cells[_editCell].members.size()) {
        targets.push_back(cfg->cells[_editCell].members[row].model);
    } else {
        wxArrayString models;
        for (const auto& n : ModelNames()) models.Add(n);
        wxMultiChoiceDialog dlg(this, "Models that play this " + type + " effect in this cell", wxString::Format("Cell %d", _editCell + 1), models);
        wxArrayInt pre;
        for (const auto& m : cfg->cells[_editCell].members) {
            if (int k = models.Index(m.model); k != wxNOT_FOUND) pre.Add(k);
        }
        dlg.SetSelections(pre);
        if (dlg.ShowModal() != wxID_OK) return;
        for (int k : dlg.GetSelections()) targets.push_back(models[k].ToStdString());
    }
    if (targets.empty()) return;
    {
        ScopedCommandBatch batch(_frame->GetSequenceElements().GetCommandExecutor(), "Drop Effect On Cell");
        for (const auto& model : targets) {
            int slot = AddLibraryEffect(model, type, type, settings, palette);
            if (slot >= 0) Config()->cells[_editCell].SetMember(model, slot);
        }
    }
    EnsureDuration();
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    TriggerCell(_editCell);
    RefreshCellEditor();
    if (CellMember* m = Config()->cells[_editCell].FindMember(targets[0]); m != nullptr) SelectForEdit(m->model, m->slot);
}

void MediaServerPanel::OnAddCellParams() {
    auto* cfg = Config();
    if (cfg == nullptr || _editCell < 0) return;
    std::vector<Effect*> effects;
    for (const auto& me : CellEffects(_editCell)) effects.push_back(me.second);
    if (effects.empty()) {
        wxMessageBox("Add a model with an effect to this cell first.", "Media Server", wxOK, this);
        return;
    }
    auto choices = SettingChoicesForAll(_frame, effects);
    wxArrayString names;
    for (const auto& ch : choices) names.Add(wxString::Format("%s  (%g to %g)", ch.label, ch.min, ch.max));
    wxMultiChoiceDialog dlg(this, "Settings to control (patched to consecutive channels)", "Add DMX Channels", names);
    if (dlg.ShowModal() != wxID_OK) return;
    Cell& c = cfg->cells[_editCell];
    int universe = c.params.empty() ? std::max(1, c.trigUniverse) : c.params.back().universe;
    int channel = c.params.empty() ? (c.HasTrigger() ? c.trigChannel + 1 : 1) : c.params.back().channel + 1;
    for (int k : dlg.GetSelections()) {
        ParamMap pm;
        pm.key = choices[k].key;
        pm.min = choices[k].min;
        pm.max = choices[k].max;
        pm.universe = universe;
        pm.channel = std::clamp(channel++, 1, 512);
        c.params.push_back(pm);
    }
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    RestartInput();
    RefreshCellEditor();
}

void MediaServerPanel::OnCellParamChanged(wxGridEvent& event) {
    auto* cfg = Config();
    int r = event.GetRow();
    if (cfg == nullptr || _editCell < 0 || r < 0 || r >= (int)cfg->cells[_editCell].params.size()) return;
    ParamMap& pm = cfg->cells[_editCell].params[r];
    pm.universe = ToInt(_cellParams->GetCellValue(r, 1), pm.universe, 1, 63999);
    pm.channel = ToInt(_cellParams->GetCellValue(r, 2), pm.channel, 1, 512);
    pm.min = ToDouble(_cellParams->GetCellValue(r, 3), pm.min);
    pm.max = ToDouble(_cellParams->GetCellValue(r, 4), pm.max);
    _lastParamValues.clear();
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    RestartInput();
    CallAfter([this]() { RefreshCellEditor(); });
}

// ---------------------------------------------------------------- effects page

wxPanel* MediaServerPanel::CreateEffectsPage(wxNotebook* nb) {
    auto* page = new wxPanel(nb);
    auto* row = new wxBoxSizer(wxHORIZONTAL);

    auto* modelCol = new wxBoxSizer(wxVERTICAL);
    modelCol->Add(new wxStaticText(page, wxID_ANY, "Models"), 0, wxALL, 2);
    _modelList = new wxListBox(page, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(200, -1)));
    modelCol->Add(_modelList, 1, wxEXPAND | wxALL, 2);
    row->Add(modelCol, 0, wxEXPAND);

    auto* libCol = new wxBoxSizer(wxVERTICAL);
    libCol->Add(new wxStaticText(page, wxID_ANY, "Effects (DMX Effect channel value: effect)"), 0, wxALL, 2);
    _libList = new wxListBox(page, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(280, -1)));
    libCol->Add(_libList, 1, wxEXPAND | wxALL, 2);
    auto* libButtons = new wxGridSizer(2, 3, 2, 2);
    auto addBtn = [&](const wxString& label, std::function<void()> fn) {
        auto* b = new wxButton(page, wxID_ANY, label);
        b->Bind(wxEVT_BUTTON, [fn](wxCommandEvent&) { fn(); });
        libButtons->Add(b, 0, wxEXPAND);
    };
    addBtn("Add...", [this]() { OnAddEntry(); });
    addBtn("Rename...", [this]() { OnRenameEntry(); });
    addBtn("Remove", [this]() { OnRemoveEntry(); });
    addBtn("Add Basic Effects", [this]() {
        if (!SelectedModel().empty()) {
            SeedLibrary(SelectedModel());
            RefreshLibrary();
        }
    });
    addBtn("Copy To...", [this]() { OnCopyEntryTo(); });
    addBtn("Copy All To...", [this]() { OnCopyAllTo(); });
    libCol->Add(libButtons, 0, wxEXPAND | wxALL, 2);
    _libInfo = new wxStaticText(page, wxID_ANY, "Select an effect to edit it in the Effect Settings and Colour panels; it plays on the model while selected.");
    _libInfo->Wrap(FromDIP(280));
    libCol->Add(_libInfo, 0, wxALL, 2);
    row->Add(libCol, 1, wxEXPAND);

    auto* strobeCol = new wxBoxSizer(wxVERTICAL);
    strobeCol->Add(new wxStaticText(page, wxID_ANY, "Strobes (DMX Strobe channel; 0 = open, rate rises across each band)"), 0, wxALL, 2);
    _strobeGrid = MakeGrid(page, { "Name", "Type", "Min Hz", "Max Hz", "DMX values" }, 0);
    _strobeGrid->Bind(wxEVT_GRID_CELL_CHANGED, &MediaServerPanel::OnStrobeChanged, this);
    strobeCol->Add(_strobeGrid, 1, wxEXPAND | wxALL, 2);
    auto* sb = new wxBoxSizer(wxHORIZONTAL);
    auto* addStrobe = new wxButton(page, wxID_ANY, "Add Strobe");
    auto* delStrobe = new wxButton(page, wxID_ANY, "Remove Strobe");
    auto* resetStrobe = new wxButton(page, wxID_ANY, "Defaults");
    sb->Add(addStrobe, 0, wxALL, 2);
    sb->Add(delStrobe, 0, wxALL, 2);
    sb->Add(resetStrobe, 0, wxALL, 2);
    strobeCol->Add(sb);
    row->Add(strobeCol, 1, wxEXPAND);
    page->SetSizer(row);

    _modelList->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { OnModelSelected(); });
    _libList->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { OnEntrySelected(); });
    addStrobe->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        auto* cfg = Config();
        if (cfg == nullptr || SelectedModel().empty()) return;
        cfg->libraries[SelectedModel()].strobes.push_back({ "Strobe", StrobeType::Flash, 1, 10 });
        _frame->GetSequenceElements().IncrementChangeCount(nullptr);
        RefreshStrobes();
    });
    delStrobe->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        auto* lib = Library(SelectedModel());
        int r = _strobeGrid->GetGridCursorRow();
        if (lib == nullptr || r < 0 || r >= (int)lib->strobes.size()) return;
        lib->strobes.erase(lib->strobes.begin() + r);
        _frame->GetSequenceElements().IncrementChangeCount(nullptr);
        RefreshStrobes();
    });
    resetStrobe->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        auto* cfg = Config();
        if (cfg == nullptr || SelectedModel().empty()) return;
        cfg->libraries[SelectedModel()].strobes = DefaultStrobes();
        _frame->GetSequenceElements().IncrementChangeCount(nullptr);
        RefreshStrobes();
    });
    return page;
}

std::string MediaServerPanel::SelectedModel() const {
    int sel = _modelList->GetSelection();
    if (sel == wxNOT_FOUND) return "";
    auto* data = static_cast<wxStringClientData*>(_modelList->GetClientObject(sel));
    return data ? data->GetData().ToStdString() : "";
}

int MediaServerPanel::SelectedEntry() const {
    int sel = _libList->GetSelection();
    auto* lib = Library(SelectedModel());
    return (sel == wxNOT_FOUND || lib == nullptr || sel >= (int)lib->effects.size()) ? -1 : sel;
}

void MediaServerPanel::RefreshModels() {
    if (Config() == nullptr) return;
    std::string keep = SelectedModel();
    _modelList->Clear();
    for (const auto& name : ModelNames()) {
        Model* m = _frame->GetModel(name);
        wxString label = name;
        if (m != nullptr && m->GetDmxInputUniverse() > 0) {
            label += wxString::Format("  [U%d @%d]", m->GetDmxInputUniverse(), m->GetDmxInputAddress());
        }
        int i = _modelList->Append(label, new wxStringClientData(name));
        if (name == keep) _modelList->SetSelection(i);
    }
    RefreshLibrary();
    RefreshStrobes();
}

void MediaServerPanel::RefreshLibrary() {
    _libList->Clear();
    auto* lib = Library(SelectedModel());
    if (lib == nullptr) return;
    int n = (int)lib->effects.size();
    for (int i = 0; i < n; ++i) {
        Effect* e = EffectAt(SelectedModel(), lib->effects[i].slot);
        _libList->Append(wxString::Format("%s: %s (%s)", BandRange(i, n, EffectBand), lib->effects[i].name, e ? e->GetEffectName() : std::string("missing")));
    }
}

void MediaServerPanel::RefreshStrobes() {
    if (_strobeGrid->GetNumberRows() > 0) _strobeGrid->DeleteRows(0, _strobeGrid->GetNumberRows());
    auto* lib = Library(SelectedModel());
    if (lib == nullptr) return;
    wxArrayString types;
    for (auto t : { StrobeType::Flash, StrobeType::RandomPixels, StrobeType::Pulse, StrobeType::RampUp, StrobeType::RampDown }) {
        types.Add(StrobeTypeName(t));
    }
    int n = (int)lib->strobes.size();
    _strobeGrid->AppendRows(n);
    for (int r = 0; r < n; ++r) {
        const auto& s = lib->strobes[r];
        _strobeGrid->SetCellValue(r, 0, s.name);
        _strobeGrid->SetCellEditor(r, 1, new wxGridCellChoiceEditor(types));
        _strobeGrid->SetCellValue(r, 1, StrobeTypeName(s.type));
        _strobeGrid->SetCellValue(r, 2, wxString::Format("%g", s.minHz));
        _strobeGrid->SetCellValue(r, 3, wxString::Format("%g", s.maxHz));
        _strobeGrid->SetCellValue(r, 4, BandRange(r, n, StrobeIndex));
        _strobeGrid->SetReadOnly(r, 4);
    }
    _strobeGrid->AutoSizeColumns();
}

void MediaServerPanel::OnStrobeChanged(wxGridEvent& event) {
    auto* lib = Library(SelectedModel());
    int r = event.GetRow();
    if (lib == nullptr || r < 0 || r >= (int)lib->strobes.size()) return;
    StrobeDef& s = lib->strobes[r];
    s.name = _strobeGrid->GetCellValue(r, 0).ToStdString();
    s.type = StrobeTypeFromName(_strobeGrid->GetCellValue(r, 1).ToStdString());
    s.minHz = std::max(0.0, ToDouble(_strobeGrid->GetCellValue(r, 2), 1));
    s.maxHz = std::max(s.minHz, ToDouble(_strobeGrid->GetCellValue(r, 3), 10));
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    CallAfter([this]() { RefreshStrobes(); });
}

void MediaServerPanel::OnModelSelected() {
    std::string model = SelectedModel();
    if (model.empty()) return;
    auto* lib = Library(model);
    if (lib == nullptr || lib->effects.empty()) {
        SeedLibrary(model); // each model starts with the basic effects
    }
    RefreshLibrary();
    RefreshStrobes();
}

void MediaServerPanel::OnEntrySelected() {
    int i = SelectedEntry();
    if (i < 0) return;
    int slot = Library(SelectedModel())->effects[i].slot;
    _gridLive[SelectedModel()] = { slot, NowMS() };
    SelectForEdit(SelectedModel(), slot);
}

void MediaServerPanel::OnAddEntry() {
    std::string model = SelectedModel();
    if (model.empty()) return;
    wxArrayString types;
    for (RenderableEffect* re : _frame->GetEffectManager()) {
        if (re != nullptr) types.Add(re->Name());
    }
    wxSingleChoiceDialog dlg(this, "Effect type", wxString::Format("Add effect to %s", model), types);
    if (dlg.ShowModal() != wxID_OK) return;
    std::string type = dlg.GetStringSelection().ToStdString();
    AddLibraryEffect(model, type, type, "", BasicPalette());
    EnsureDuration();
    RefreshLibrary();
    _libList->SetSelection(_libList->GetCount() - 1);
    OnEntrySelected();
}

void MediaServerPanel::OnRenameEntry() {
    int i = SelectedEntry();
    if (i < 0) return;
    LibraryEntry& e = Library(SelectedModel())->effects[i];
    wxTextEntryDialog dlg(this, "Effect name", "Rename", e.name);
    if (dlg.ShowModal() != wxID_OK) return;
    e.name = dlg.GetValue().ToStdString();
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    RefreshLibrary();
    _libList->SetSelection(i);
}

void MediaServerPanel::OnRemoveEntry() {
    int i = SelectedEntry();
    if (i < 0) return;
    std::string model = SelectedModel();
    auto* lib = Library(model);
    int slot = lib->effects[i].slot;
    if (Effect* e = EffectAt(model, slot); e != nullptr) {
        _frame->GetSequenceElements().GetCommandExecutor().DeleteEffect(e);
        _frame->RequestRenderForModel(model, SlotStartMS(slot), SlotEndMS(slot));
    }
    lib->effects.erase(lib->effects.begin() + i);
    if (auto it = _gridLive.find(model); it != _gridLive.end() && it->second.slot == slot) _gridLive.erase(it);
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    RefreshLibrary();
    UpdateCells();
}

void MediaServerPanel::OnCopyEntryTo() {
    int i = SelectedEntry();
    std::string from = SelectedModel();
    if (i < 0) {
        wxMessageBox("Select an effect to copy.", "Media Server", wxOK, this);
        return;
    }
    wxArrayString targets;
    for (const auto& n : ModelNames()) {
        if (n != from) targets.Add(n);
    }
    wxMultiChoiceDialog dlg(this, "Copy this effect to", "Copy Effect", targets);
    if (dlg.ShowModal() != wxID_OK) return;
    int slot = Library(from)->effects[i].slot;
    {
        ScopedCommandBatch batch(_frame->GetSequenceElements().GetCommandExecutor(), "Copy Media Server Effect");
        for (int t : dlg.GetSelections()) {
            CopyEntry(from, slot, targets[t].ToStdString());
        }
    }
    EnsureDuration();
}

void MediaServerPanel::OnCopyAllTo() {
    std::string from = SelectedModel();
    auto* lib = Library(from);
    if (lib == nullptr || lib->effects.empty()) return;
    wxArrayString targets;
    for (const auto& n : ModelNames()) {
        if (n != from) targets.Add(n);
    }
    wxMultiChoiceDialog dlg(this, "Replace these models' effects and strobes with a copy of " + from + "'s", "Copy All Effects", targets);
    if (dlg.ShowModal() != wxID_OK) return;
    std::vector<LibraryEntry> entries = lib->effects;
    std::vector<StrobeDef> strobes = lib->strobes;
    auto& exec = _frame->GetSequenceElements().GetCommandExecutor();
    {
        ScopedCommandBatch batch(exec, "Copy Media Server Effects");
        for (int t : dlg.GetSelections()) {
            std::string to = targets[t].ToStdString();
            if (auto* old = Library(to); old != nullptr) {
                for (const auto& e : old->effects) {
                    if (Effect* ef = EffectAt(to, e.slot); ef != nullptr) exec.DeleteEffect(ef);
                }
                old->effects.clear();
            }
            for (const auto& e : entries) {
                CopyEntry(from, e.slot, to);
            }
            Config()->libraries[to].strobes = strobes;
            _gridLive.erase(to);
        }
    }
    EnsureDuration();
    UpdateCells();
}

// ---------------------------------------------------------------- patch page

wxPanel* MediaServerPanel::CreatePatchPage(wxNotebook* nb) {
    auto* page = new wxPanel(nb);
    auto* col = new wxBoxSizer(wxVERTICAL);

    auto* bar = new wxBoxSizer(wxHORIZONTAL);
    auto addSpin = [&](const wxString& label, int lo, int hi, int val) {
        bar->Add(new wxStaticText(page, wxID_ANY, label), 0, wxALL | wxALIGN_CENTER_VERTICAL, 2);
        auto* sp = new wxSpinCtrl(page, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, lo, hi, val);
        bar->Add(sp, 0, wxALL, 2);
        return sp;
    };
    _patchUniverse = addSpin("Start Universe", 1, 63999, 1);
    _patchAddress = addSpin("Start Address", 1, 512, 1);
    _patchSpacing = addSpin("Channels per Model", MODEL_CHANNELS, 512, MODEL_CHANNELS);
    auto* patch = new wxButton(page, wxID_ANY, "Patch Selected");
    auto* unpatch = new wxButton(page, wxID_ANY, "Unpatch Selected");
    auto* all = new wxButton(page, wxID_ANY, "Select All");
    bar->Add(patch, 0, wxALL, 2);
    bar->Add(unpatch, 0, wxALL, 2);
    bar->Add(all, 0, wxALL, 2);
    col->Add(bar, 0, wxEXPAND);

    col->Add(new wxStaticText(page, wxID_ANY,
                              "Select models (shift/ctrl-click), then Patch Selected to give each the next address in list order. "
                              "Universe 0 = not patched. Channels from the address: 1-2 Dimmer (16 bit), 3 Red, 4 Green, 5 Blue, "
                              "6 Effect, 7 Effect Fade, 8 Strobe."),
             0, wxALL, 4);

    _patchGrid = MakeGrid(page, { "Model", "Universe", "Address", "Channels", "Effects / Strobes", "Notes" }, 0);
    _patchGrid->SetRowLabelSize(FromDIP(40));
    _patchGrid->SetSelectionMode(wxGrid::wxGridSelectRows);
    _patchGrid->Bind(wxEVT_GRID_CELL_CHANGED, &MediaServerPanel::OnPatchCellChanged, this);
    col->Add(_patchGrid, 1, wxEXPAND | wxALL, 2);
    page->SetSizer(col);

    patch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnPatchSelected(false); });
    unpatch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OnPatchSelected(true); });
    all->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { _patchGrid->SelectAll(); });
    return page;
}

void MediaServerPanel::RefreshPatch() {
    if (_patchGrid->GetNumberRows() > 0) _patchGrid->DeleteRows(0, _patchGrid->GetNumberRows());
    _patchModels.clear();
    if (Config() == nullptr) return;
    std::vector<Model*> models;
    for (const auto& name : ModelNames()) {
        if (Model* m = _frame->GetModel(name); m != nullptr) {
            _patchModels.push_back(name);
            models.push_back(m);
        }
    }
    int n = (int)models.size();
    _patchGrid->AppendRows(n);
    for (int r = 0; r < n; ++r) {
        Model* m = models[r];
        int u = m->GetDmxInputUniverse();
        int a = m->GetDmxInputAddress();
        _patchGrid->SetCellValue(r, 0, _patchModels[r]);
        _patchGrid->SetCellValue(r, 1, wxString::Format("%d", u));
        _patchGrid->SetCellValue(r, 2, wxString::Format("%d", a));
        _patchGrid->SetCellValue(r, 3, u > 0 ? wxString::Format("%d-%d", a, a + MODEL_CHANNELS - 1) : wxString("-"));
        const ModelLibrary* lib = Library(_patchModels[r]);
        _patchGrid->SetCellValue(r, 4, lib ? wxString::Format("%d / %d", (int)lib->effects.size(), (int)lib->strobes.size()) : wxString("-"));
        wxString notes;
        if (m->IsDMXModel()) {
            notes = "DMX model: input channels are ignored";
        } else if (u > 0 && a + MODEL_CHANNELS - 1 > 512) {
            notes = "Runs past channel 512";
        }
        for (int o = 0; u > 0 && o < n; ++o) {
            if (o != r && models[o]->GetDmxInputUniverse() == u && std::abs(models[o]->GetDmxInputAddress() - a) < MODEL_CHANNELS) {
                notes = "Overlaps " + _patchModels[o];
                break;
            }
        }
        _patchGrid->SetCellValue(r, 5, notes);
        if (!notes.empty() && !m->IsDMXModel()) _patchGrid->SetCellTextColour(r, 5, *wxRED);
        for (int c : { 0, 3, 4, 5 }) _patchGrid->SetReadOnly(r, c);
    }
    _patchGrid->AutoSizeColumns();
}

// Same change path as the Layout tab's DMX Input properties: the patch is saved with the layout.
void MediaServerPanel::SetPatch(Model* m, int universe, int address) {
    m->SetDmxInputUniverse(universe);
    m->SetDmxInputAddress(address);
    m->IncrementChangeCount();
    m->AddASAPWork(OutputModelManager::WORK_RGBEFFECTS_CHANGE, "MediaServerPanel::SetPatch");
}

std::vector<int> MediaServerPanel::SelectedPatchRows() const {
    std::set<int> rows;
    for (int r : _patchGrid->GetSelectedRows()) rows.insert(r);
    // a block dragged across cells, or just the cursor row
    for (const auto& b : _patchGrid->GetSelectedBlocks()) {
        for (int r = b.GetTopRow(); r <= b.GetBottomRow(); ++r) rows.insert(r);
    }
    if (rows.empty() && _patchGrid->GetGridCursorRow() >= 0) rows.insert(_patchGrid->GetGridCursorRow());
    std::vector<int> res;
    for (int r : rows) {
        if (r < (int)_patchModels.size()) res.push_back(r);
    }
    return res;
}

void MediaServerPanel::OnPatchCellChanged(wxGridEvent& event) {
    int r = event.GetRow();
    if (r < 0 || r >= (int)_patchModels.size()) return;
    Model* m = _frame->GetModel(_patchModels[r]);
    if (m == nullptr) return;
    SetPatch(m, ToInt(_patchGrid->GetCellValue(r, 1), m->GetDmxInputUniverse(), 0, 63999),
             ToInt(_patchGrid->GetCellValue(r, 2), m->GetDmxInputAddress(), 1, 512));
    CallAfter([this]() { RefreshPatch(); });
}

void MediaServerPanel::OnPatchSelected(bool unpatch) {
    std::vector<int> rows = SelectedPatchRows();
    if (rows.empty()) {
        wxMessageBox("Select the models to patch.", "Patch", wxOK, this);
        return;
    }
    auto addrs = SequentialPatch((int)rows.size(), _patchUniverse->GetValue(), _patchAddress->GetValue(), _patchSpacing->GetValue());
    for (size_t i = 0; i < rows.size(); ++i) {
        if (Model* m = _frame->GetModel(_patchModels[rows[i]]); m != nullptr) {
            if (unpatch) SetPatch(m, 0, m->GetDmxInputAddress());
            else SetPatch(m, addrs[i].first, addrs[i].second);
        }
    }
    if (!unpatch && !addrs.empty()) {
        // continue from where this run stopped, so the next selection follows on
        auto next = SequentialPatch(2, addrs.back().first, addrs.back().second, _patchSpacing->GetValue())[1];
        _patchUniverse->SetValue(next.first);
        _patchAddress->SetValue(next.second);
    }
    RefreshPatch();
    for (int r : rows) _patchGrid->SelectRow(r, true);
}

// ---------------------------------------------------------------- DMX

void MediaServerPanel::ShowDmxInputDialog() {
    auto* cfg = Config();
    if (cfg == nullptr) {
        wxMessageBox("Open or create a Media Server sequence first.", "DMX Input", wxOK, this);
        return;
    }
    DmxInputDialog dlg(this, _frame, *cfg, _input->PacketCount(), [this](int idx) {
        std::vector<Effect*> res;
        for (const auto& me : CellEffects(idx)) res.push_back(me.second);
        return res;
    });
    if (dlg.ShowModal() != wxID_OK) return;
    dlg.Store();
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    _lastParamValues.clear();
    RestartInput();
    BuildGrid();
    if (_editCell >= 0) RefreshCellEditor();
}

// Models patched in the layout always listen; cell triggers and effect channels need "Enable DMX input".
std::vector<int> MediaServerPanel::InputUniverses() const {
    std::set<int> u;
    if (auto* cfg = Config(); cfg != nullptr && cfg->inputEnabled) {
        for (int x : cfg->Universes()) u.insert(x);
    }
    for (const auto& [name, m] : _frame->AllModels) {
        if (m->GetDisplayAs() != DisplayAsType::ModelGroup && m->GetDmxInputUniverse() > 0) u.insert(m->GetDmxInputUniverse());
    }
    return { u.begin(), u.end() };
}

void MediaServerPanel::RestartInput() {
    _input->Stop();
    _inputUniverses.clear();
    auto* cfg = Config();
    std::vector<int> universes = cfg != nullptr ? InputUniverses() : std::vector<int>();
    if (_active && cfg != nullptr && (cfg->inputEnabled || !universes.empty())) {
        for (auto& [idx, c] : cfg->cells) {
            c.inRange = false;
        }
        _inputUniverses = universes;
        wxString where = cfg->inputInterface.empty() ? wxString("all interfaces") : wxString(cfg->inputInterface);
        if (!cfg->sacnIn && !cfg->artnetIn) {
            _status->SetLabel("DMX input off: neither sACN nor Art-Net is selected (Tools > DMX Input)");
        } else if (_input->Start(_inputUniverses, cfg->inputInterface, cfg->sacnIn, cfg->artnetIn)) {
            wxString protos = cfg->sacnIn && cfg->artnetIn ? "sACN 5568 / Art-Net 6454" : (cfg->sacnIn ? "sACN 5568" : "Art-Net 6454");
            _status->SetLabel("DMX input on (" + protos + ", " + where + ")");
        } else {
            _status->SetLabel("DMX input could not open its network ports (see log)");
        }
    } else {
        _status->SetLabel(_active ? "DMX input off (Tools > DMX Input)" : "");
    }
}

bool MediaServerPanel::Tick() {
    auto* cfg = Config();
    if (!_active || cfg == nullptr) return false;

    auto now = std::chrono::steady_clock::now();
    // a model patched (or unpatched) in the layout changes which universes to listen to
    if (now - _lastUniverseCheck >= std::chrono::seconds(2)) {
        _lastUniverseCheck = now;
        if (InputUniverses() != _inputUniverses) RestartInput();
    }
    if (_input->IsRunning() && cfg->inputEnabled) {
        for (auto& [idx, c] : cfg->cells) {
            if (c.HasTrigger() && c.UpdateTrigger(_input->Get(c.trigUniverse, c.trigChannel))) {
                TriggerCell(idx);
            }
        }
        if (now - _lastParamApply >= std::chrono::milliseconds(100)) {
            _lastParamApply = now;
            ApplyParams();
        }
    }
    ComposeAndOutput();
    return true;
}

void MediaServerPanel::ApplyParams() {
    auto* cfg = Config();
    auto& exec = _frame->GetSequenceElements().GetCommandExecutor();
    for (const auto& [idx, c] : cfg->cells) {
        if (c.params.empty()) continue;
        auto effects = CellEffects(idx);
        if (effects.empty()) continue;
        std::set<std::string> changedModels;
        for (const auto& pm : c.params) {
            std::string v = pm.ValueFor(_input->Get(pm.universe, pm.channel));
            std::string& last = _lastParamValues[std::to_string(idx) + "|" + pm.key];
            if (last == v) continue;
            last = v;
            for (const auto& [model, e] : effects) {
                // a setting only some members' effects have (e.g. a Bars speed) skips the others
                if (!EffectHasSetting(_frame, e, pm.key)) continue;
                if (pm.key.rfind("C_", 0) == 0) {
                    exec.EditEffect(e, [&](Effect& ef) {
                        ef.GetPaletteMap()[pm.key] = v;
                        ef.PaletteMapUpdated();
                    }, false);
                } else {
                    exec.SetEffectSetting(e, pm.key, v, false);
                }
                changedModels.insert(model);
            }
        }
        for (const auto& m : c.members) {
            if (changedModels.count(m.model)) _frame->RequestRenderForModel(m.model, SlotStartMS(m.slot), SlotEndMS(m.slot));
        }
    }
}

// Builds the output frame: each model loops its own library slot out of the rendered
// data, composed with its DMX input channels (M7), then sends it and shows it in the house preview.
void MediaServerPanel::ComposeAndOutput() {
    auto* cfg = Config();
    auto& seqData = _frame->GetSeqData();
    if (seqData.NumFrames() == 0 || seqData.NumChannels() == 0) return;
    const int frameMS = std::max(1, (int)seqData.FrameTime());
    const double maxHz = 500.0 / frameMS;
    const long ms = NowMS();
    _out.assign(seqData.NumChannels(), 0);
    bool inputOn = _input->IsRunning();

    for (const auto& [name, m] : _frame->AllModels) {
        if (m->GetDisplayAs() == DisplayAsType::ModelGroup) continue;
        const ModelLibrary* lib = Library(name);
        // DMX-type models (moving heads...) carry pan/tilt in their channels, so they are never dimmed or faded
        bool patched = inputOn && m->GetDmxInputUniverse() > 0 && !m->IsDMXModel();
        ModelInput in;
        in.dimmer = 1.0;
        in.fade = 255;
        int slot = -1;
        long start = 0;
        StrobeSelection strobe;

        if (patched) {
            uint8_t ch[MODEL_CHANNELS];
            _input->GetRange(m->GetDmxInputUniverse(), m->GetDmxInputAddress(), ch, MODEL_CHANNELS);
            in = DecodeModelInput(ch);
            int band = EffectBand(in.effect, lib ? (int)lib->effects.size() : 0);
            if (band >= 0) {
                auto it = _dmxLive.find(name);
                if (it == _dmxLive.end() || it->second.first != band) {
                    // restart the effect when the console picks another
                    it = _dmxLive.insert_or_assign(name, std::pair<int, Live>{ band, { lib->effects[band].slot, ms } }).first;
                }
                slot = it->second.second.slot;
                start = it->second.second.startMS;
            } else {
                _dmxLive.erase(name);
            }
            if (lib != nullptr) strobe = StrobeBand(in.strobe, lib->strobes, maxHz);
        }
        if (slot < 0) {
            auto it = _gridLive.find(name);
            if (it != _gridLive.end()) {
                slot = it->second.slot;
                start = it->second.startMS;
                in.fade = 255; // a grid-triggered effect shows in full, still under the dimmer
            }
        }
        if (!patched && slot < 0) continue;

        unsigned int frame = 0;
        if (slot >= 0) {
            frame = (unsigned int)((SlotStartMS(slot) + (ms - start) % SLOT_MS) / frameMS);
            if (frame >= seqData.NumFrames()) slot = -1;
        }
        if (!patched && slot < 0) continue;
        int cpn = m->GetChanCountPerNode();
        for (size_t n = 0; n < m->GetNodeCount(); ++n) {
            int32_t ch = m->NodeStartChannel(n);
            if (ch < 0 || (size_t)(ch + cpn) > _out.size()) continue;
            if (!patched) {
                std::memcpy(&_out[ch], &seqData[frame][ch], cpn); // exact effect output, any channel type
                continue;
            }
            if (slot >= 0) {
                m->SetNodeChannelValues(n, &seqData[frame][ch]);
            } else {
                m->SetNodeColor(n, xlBLACK);
            }
            double gate = strobe.index >= 0 ? StrobeGate(lib->strobes[strobe.index].type, strobe.hz, ms, (uint32_t)n) : 1.0;
            m->SetNodeColor(n, ComposeColor(m->GetNodeColor(n), in, gate));
            m->GetNodeChannelValues(n, &_out[ch]);
        }
    }

    OutputManager* om = _frame->GetOutputManager();
    if (om->IsOutputting()) {
        om->StartFrame(ms);
        om->SetManyChannels(0, _out.data(), _out.size());
        om->EndFrame();
    }
    if (ModelPreview* preview = _frame->GetHousePreviewModelPreview(); preview != nullptr && preview->IsShownOnScreen()) {
        preview->Render((uint32_t)ms, _out.data());
    }
}
