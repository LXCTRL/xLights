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
#include <wx/choicdlg.h>
#include <wx/dialog.h>
#include <wx/grid.h>
#include <wx/listbox.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/notebook.h>
#include <wx/sizer.h>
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
#include "sequencer/MainSequencer.h"
#include "xLightsMain.h"

using namespace MediaServer;

namespace {

const int ID_MS_ASSIGN = wxNewId();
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
    DmxInputDialog(wxWindow* parent, xLightsFrame* frame, Config& cfg, uint64_t packets, std::function<Effect*(int)> cellEffect) :
        wxDialog(parent, wxID_ANY, "DMX Input", wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
        _frame(frame), _cfg(cfg), _cellEffect(std::move(cellEffect)) {
        auto* top = new wxBoxSizer(wxVERTICAL);
        _enable = new wxCheckBox(this, wxID_ANY, "Enable cell triggers and effect channels (sACN port 5568, Art-Net port 6454)");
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
            _trig->SetCellValue(i, 0, wxString::Format("%d %s", i + 1, c.label.empty() ? c.model : c.label));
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
        ps->Add(new wxStaticText(paramPage, wxID_ANY, "Each channel drives one setting of a cell's effect, scaled from 0-255 onto Min..Max."), 0, wxALL, 4);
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
            if (_cellEffect(idx) == nullptr) continue;
            cellNames.Add(wxString::Format("%d %s", idx + 1, c.label.empty() ? c.model : c.label));
            cellIdx.push_back(idx);
        }
        if (cellIdx.empty()) {
            wxMessageBox("Assign an effect to a cell first.", "DMX Input", wxOK, this);
            return;
        }
        int ci = wxGetSingleChoiceIndex("Cell", "Add Effect Channel", cellNames, this);
        if (ci < 0) return;
        int idx = cellIdx[ci];
        Effect* e = _cellEffect(idx);
        RenderableEffect* re = e != nullptr ? _frame->GetEffectManager().GetEffect(e->GetEffectIndex()) : nullptr;
        auto choices = SettingChoicesFor(re);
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
    std::function<Effect*(int)> _cellEffect;
    wxCheckBox* _enable;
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
    _gridPage = new wxPanel(_notebook);
    _grid = new wxGridSizer(DEFAULT_ROWS, DEFAULT_COLS, 4, 4);
    _gridPage->SetSizer(_grid);
    _notebook->AddPage(_gridPage, "Grid");
    _notebook->AddPage(CreateEffectsPage(_notebook), "Effects");
    top->Add(_notebook, 1, wxEXPAND | wxALL, 4);
    SetSizer(top);

    stop->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { StopAll(); });
    dmx->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ShowDmxInputDialog(); });
    _notebook->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this](wxBookCtrlEvent& e) {
        if (e.GetSelection() == 1) RefreshModels();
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

Effect* MediaServerPanel::CellEffect(int idx) const {
    auto* cfg = Config();
    if (cfg == nullptr) return nullptr;
    auto it = cfg->cells.find(idx);
    if (it == cfg->cells.end()) return nullptr;
    return EffectAt(it->second.model, it->second.slot);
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
        if (CellEffect(idx) != nullptr) {
            const Cell& c = cfg->cells.at(idx);
            const LibraryEntry* entry = Library(c.model) != nullptr ? Library(c.model)->FindSlot(c.slot) : nullptr;
            text += "\n" + wxString(!c.label.empty() ? c.label : (entry ? entry->name : std::string("?"))) + "\n" + wxString(c.model);
            auto it = _gridLive.find(c.model);
            live = it != _gridLive.end() && it->second.slot == c.slot;
        } else {
            text += "\n(empty)";
        }
        _buttons[idx]->SetLabel(text);
        _buttons[idx]->SetToolTip("Click to play / stop. Right-click to assign, rename or clear.");
        _buttons[idx]->SetBackgroundColour(live ? wxColour(40, 160, 60) : wxNullColour);
    }
}

void MediaServerPanel::TriggerCell(int idx) {
    auto* cfg = Config();
    if (cfg == nullptr || CellEffect(idx) == nullptr) return;
    const Cell& c = cfg->cells.at(idx);
    _gridLive[c.model] = { c.slot, NowMS() };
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
    if (CellEffect(idx) == nullptr) {
        AssignCell(idx);
        return;
    }
    const Cell& c = Config()->cells.at(idx);
    auto it = _gridLive.find(c.model);
    if (it != _gridLive.end() && it->second.slot == c.slot) {
        _gridLive.erase(it);
        UpdateCells();
    } else {
        TriggerCell(idx);
        SelectForEdit(c.model, c.slot);
    }
}

void MediaServerPanel::OnCellRightClick(wxContextMenuEvent& event) {
    auto* b = dynamic_cast<wxButton*>(event.GetEventObject());
    if (b == nullptr) return;
    int idx = (int)(intptr_t)b->GetClientData();
    wxMenu menu;
    menu.Append(ID_MS_ASSIGN, "Assign Effect...");
    menu.Append(ID_MS_RENAME, "Rename...")->Enable(CellEffect(idx) != nullptr);
    menu.Append(ID_MS_CLEAR, "Clear Cell")->Enable(Config() != nullptr && Config()->cells.count(idx) > 0);
    menu.AppendSeparator();
    menu.Append(ID_MS_DMX, "DMX Input...");
    int id = b->GetPopupMenuSelectionFromUser(menu);
    if (id == ID_MS_ASSIGN) AssignCell(idx);
    else if (id == ID_MS_RENAME) RenameCell(idx);
    else if (id == ID_MS_CLEAR) ClearCell(idx);
    else if (id == ID_MS_DMX) CallAfter([this]() { ShowDmxInputDialog(); }); // it rebuilds the grid, destroying this button
}

void MediaServerPanel::AssignCell(int idx) {
    auto* cfg = Config();
    if (cfg == nullptr) return;
    auto names = ModelNames();
    if (names.empty()) {
        wxMessageBox("Add models on the Layout tab first.", "Media Server", wxOK, this);
        return;
    }
    wxArrayString models;
    for (const auto& n : names) models.Add(n);
    wxSingleChoiceDialog modelDlg(this, "Model the effect plays on", wxString::Format("Cell %d", idx + 1), models);
    if (cfg->cells.count(idx) && models.Index(cfg->cells[idx].model) != wxNOT_FOUND) {
        modelDlg.SetSelection(models.Index(cfg->cells[idx].model));
    }
    if (modelDlg.ShowModal() != wxID_OK) return;
    std::string model = modelDlg.GetStringSelection().ToStdString();

    if (Library(model) == nullptr || Library(model)->effects.empty()) {
        SeedLibrary(model);
    }
    ModelLibrary* lib = Library(model);
    if (lib == nullptr) return;
    wxArrayString entries;
    for (const auto& e : lib->effects) {
        Effect* ef = EffectAt(model, e.slot);
        entries.Add(wxString::Format("%s (%s)", e.name, ef ? ef->GetEffectName() : std::string("?")));
    }
    entries.Add("New effect...");
    int choice = wxGetSingleChoiceIndex("Effect from this model's library (Effects page)", wxString::Format("Cell %d", idx + 1), entries, this);
    if (choice < 0) return;
    int slot;
    if (choice == (int)lib->effects.size()) {
        wxArrayString types;
        for (RenderableEffect* re : _frame->GetEffectManager()) {
            if (re != nullptr) types.Add(re->Name());
        }
        wxSingleChoiceDialog effDlg(this, "Effect type", wxString::Format("Cell %d", idx + 1), types);
        if (effDlg.ShowModal() != wxID_OK) return;
        std::string type = effDlg.GetStringSelection().ToStdString();
        slot = AddLibraryEffect(model, type, type, "", BasicPalette());
        EnsureDuration();
        if (slot < 0) return;
    } else {
        slot = lib->effects[choice].slot;
    }
    Cell& c = cfg->cells[idx];
    c.model = model;
    c.slot = slot;
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    TriggerCell(idx);
    SelectForEdit(model, slot);
}

void MediaServerPanel::RenameCell(int idx) {
    auto* cfg = Config();
    if (cfg == nullptr || !cfg->cells.count(idx)) return;
    wxTextEntryDialog dlg(this, "Cell label (empty = library effect name)", wxString::Format("Cell %d", idx + 1), cfg->cells[idx].label);
    if (dlg.ShowModal() != wxID_OK) return;
    cfg->cells[idx].label = dlg.GetValue().ToStdString();
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    UpdateCells();
}

void MediaServerPanel::ClearCell(int idx) {
    auto* cfg = Config();
    if (cfg == nullptr) return;
    // the effect stays in the model's library; only the cell is emptied
    cfg->cells.erase(idx);
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    UpdateCells();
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

// ---------------------------------------------------------------- DMX

void MediaServerPanel::ShowDmxInputDialog() {
    auto* cfg = Config();
    if (cfg == nullptr) {
        wxMessageBox("Open or create a Media Server sequence first.", "DMX Input", wxOK, this);
        return;
    }
    DmxInputDialog dlg(this, _frame, *cfg, _input->PacketCount(), [this](int idx) { return CellEffect(idx); });
    if (dlg.ShowModal() != wxID_OK) return;
    dlg.Store();
    _frame->GetSequenceElements().IncrementChangeCount(nullptr);
    _lastParamValues.clear();
    RestartInput();
    BuildGrid();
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
        if (_input->Start(_inputUniverses)) {
            _status->SetLabel("DMX input on (sACN 5568 / Art-Net 6454)");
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
        Effect* e = CellEffect(idx);
        if (e == nullptr) continue;
        bool changed = false;
        for (const auto& pm : c.params) {
            std::string v = pm.ValueFor(_input->Get(pm.universe, pm.channel));
            std::string& last = _lastParamValues[std::to_string(idx) + "|" + pm.key];
            if (last == v) continue;
            last = v;
            if (pm.key.rfind("C_", 0) == 0) {
                exec.EditEffect(e, [&](Effect& ef) {
                    ef.GetPaletteMap()[pm.key] = v;
                    ef.PaletteMapUpdated();
                }, false);
            } else {
                exec.SetEffectSetting(e, pm.key, v, false);
            }
            changed = true;
        }
        if (changed) {
            _frame->RequestRenderForModel(c.model, SlotStartMS(c.slot), SlotEndMS(c.slot));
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
