#pragma once
#include "common.h"
#include <cstdint>
#include <string>
#include <vector>

struct App;

enum class TranslateStatus {
    Hidden = 0,
    Loading,
    Word,
    Sentence,
    Empty,
    Error,
};

struct TranslateEntry {
    std::wstring pos;
    std::wstring tran;
};

struct TranslateResult {
    std::wstring query;
    std::wstring headword;
    std::wstring usPhone;
    std::wstring ukPhone;
    std::wstring usAudioText;
    std::wstring ukAudioText;
    std::vector<TranslateEntry> entries;
    std::wstring sentenceTran;
    std::wstring sentenceAudioText;
    TranslateStatus status = TranslateStatus::Empty;
};

struct TranslateState {
    // Built-in plugin toggle (persisted in state.ini)
    bool enabled = true;
    bool menuOpen = false;

    // Active popover state
    TranslateStatus status = TranslateStatus::Hidden;
    TranslateResult result;
    D2D1_RECT_F anchorRect = {};
    uint64_t requestSeq = 0;
    uint64_t audioSeq = 0;

    // Interactive geometry (updated during layout/draw)
    D2D1_RECT_F cardRect = {};
    D2D1_RECT_F usPillRect = {};
    D2D1_RECT_F ukPillRect = {};
    D2D1_RECT_F retryBtnRect = {};
    D2D1_RECT_F menuRect = {};
    D2D1_RECT_F switchRect = {};

    // Hover & audio playback feedback
    // 0=none, 1=statusPill, 2=usPill, 3=ukPill, 5=retryBtn, 6=menuSwitch
    int hoverPart = 0;
    // 0=idle, 1=US/sentence playing, 2=UK playing
    int playingAudio = 0;

    // Alt + drag tracking so releasing Alt doesn't pop system menu
    bool altSelectArmed = false;
    bool suppressAltMenu = false;
};

void translateShutdown(App& app);
void translatePoll(App& app);
void translateOnAudioNotify(App& app);
void translateTriggerSelection(App& app);
void translateDismiss(App& app);
void translateDismissAll(App& app);
bool translateHasOverlay(const App& app);
D2D1_RECT_F translateStatusPillRect(const App& app);
void translateDrawStatusPill(App& app);
void translateDraw(App& app);
bool translateMouseDown(App& app, float x, float y);
bool translateMouseMove(App& app, float x, float y);
bool translateHoverInteractive(const App& app, float x, float y);
