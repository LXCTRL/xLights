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

#include <wx/panel.h>

#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "render/MediaServer.h"

class wxAuiManager;
class wxButton;
class wxGrid;
class wxGridEvent;
class wxGridSizer;
class wxListBox;
class wxNotebook;
class wxPanel;
class wxSimplebook;
class wxSpinCtrl;
class wxStaticText;
class xLightsFrame;
class Effect;
class Model;

// Replaces the timeline for "Media Server" sequences. Three pages:
//  - Grid: cells, each playing one library effect of one model (click or DMX trigger).
//  - Effects: each model's effect library and strobe list (see MediaServer.h).
//  - Patch: each model's DMX input universe/address, with sequential mass patching.
// While active it owns the light output: every tick it builds one frame in which each
// model plays its own looped library slot, composed with that model's DMX input channels.
class MediaServerPanel : public wxPanel {
public:
    MediaServerPanel(wxWindow* parent, xLightsFrame* frame, wxAuiManager* mgr);
    ~MediaServerPanel() override;

    void SetActive(bool active);
    bool IsActive() const { return _active; }

    // Called from the output timer on every tab. Returns true to keep the timer running.
    bool Tick();

    void ShowDmxInputDialog();

    // An effect from the Effects palette was dropped on the open cell's member list.
    void OnEffectDropped(int x, int y);

private:
    struct Live {
        int slot = -1;
        long startMS = 0;
    };

    MediaServer::Config* Config() const;
    MediaServer::ModelLibrary* Library(const std::string& model) const;
    Effect* EffectAt(const std::string& model, int slot) const;
    std::vector<std::pair<std::string, Effect*>> CellEffects(int idx) const; // (model, effect) of members that have one
    bool CellLive(int idx) const;
    std::vector<std::string> ModelNames() const; // non-group models
    void SelectForEdit(const std::string& model, int slot);
    long NowMS() const;

    // library editing
    int AddLibraryEffect(const std::string& model, const std::string& name, const std::string& type,
                         const std::string& settings, const std::string& palette);
    void SeedLibrary(const std::string& model);
    void CopyEntry(const std::string& from, int slot, const std::string& to);
    void EnsureDuration();

    // grid page
    void BuildGrid();
    void UpdateCells();
    void TriggerCell(int idx);
    void StopAll();
    void RenameCell(int idx);
    void ClearCell(int idx);
    void OnCellClick(wxCommandEvent& event);
    void OnCellRightClick(wxContextMenuEvent& event);

    // cell editor ("entered" cell, shown in place of the grid)
    wxPanel* CreateCellEditor(wxWindow* parent);
    void EnterCell(int idx);
    void LeaveCell();
    void RefreshCellEditor();
    int SelectedMember() const;
    int PickLibraryEffect(const std::string& model, const wxString& title); // slot, -1 if cancelled
    void OnAddMembers();
    void OnChangeMemberEffect();
    void OnRemoveMember();
    void OnAddCellParams();
    void OnCellParamChanged(wxGridEvent& event);

    // effects page
    wxPanel* CreateEffectsPage(wxNotebook* nb);
    void RefreshModels();
    void RefreshLibrary();
    void RefreshStrobes();
    std::string SelectedModel() const;
    int SelectedEntry() const; // index into the library's effects, -1 if none
    void OnModelSelected();
    void OnEntrySelected();
    void OnAddEntry();
    void OnRenameEntry();
    void OnRemoveEntry();
    void OnCopyEntryTo();
    void OnCopyAllTo();
    void OnStrobeChanged(wxGridEvent& event);

    // patch page
    wxPanel* CreatePatchPage(wxNotebook* nb);
    void RefreshPatch();
    void SetPatch(Model* m, int universe, int address);
    std::vector<int> SelectedPatchRows() const;
    void OnPatchCellChanged(wxGridEvent& event);
    void OnPatchSelected(bool unpatch);

    // DMX
    void RestartInput();
    std::vector<int> InputUniverses() const;
    void ApplyParams();
    void ComposeAndOutput();

    xLightsFrame* _frame;
    wxAuiManager* _mgr;
    wxNotebook* _notebook = nullptr;
    wxSimplebook* _gridBook = nullptr;
    wxPanel* _gridPage = nullptr;
    wxStaticText* _editTitle = nullptr;
    wxListBox* _memberList = nullptr;
    wxGrid* _cellParams = nullptr;
    int _editCell = -1;
    wxGridSizer* _grid = nullptr;
    wxStaticText* _status = nullptr;
    std::vector<wxButton*> _buttons;
    wxListBox* _modelList = nullptr;
    wxListBox* _libList = nullptr;
    wxGrid* _strobeGrid = nullptr;
    wxStaticText* _libInfo = nullptr;
    wxGrid* _patchGrid = nullptr;
    wxSpinCtrl* _patchUniverse = nullptr;
    wxSpinCtrl* _patchAddress = nullptr;
    wxSpinCtrl* _patchSpacing = nullptr;
    std::vector<std::string> _patchModels; // row -> model name

    bool _active = false;
    std::map<std::string, Live> _gridLive;              // model -> effect started from the grid / effects page
    std::map<std::string, std::pair<int, Live>> _dmxLive; // model -> (effect band, playback) from its effect channel
    std::unique_ptr<MediaServer::DmxInputListener> _input;
    std::vector<int> _inputUniverses;
    std::map<std::string, std::string> _lastParamValues; // "cell|key" -> last value written
    std::vector<uint8_t> _out;
    std::chrono::steady_clock::time_point _lastParamApply;
    std::chrono::steady_clock::time_point _lastUniverseCheck;
    std::chrono::steady_clock::time_point _epoch = std::chrono::steady_clock::now();
};
