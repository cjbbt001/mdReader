#pragma once
#include "common.h"

struct App;
struct UpdateJob;
enum class UpdatePage { Closed, About, Checking, Current, Available, Downloading, Ready, Error, Cancelling };

struct UpdateState {
    UpdatePage page = UpdatePage::Closed;
    int hover = 0, focus = 1, progress = 0;
    bool installing = false, closeWhenIdle = false;
    std::wstring version, notes, error, stage;
    std::string manifest;
    UpdateJob* job = nullptr;

    // Only populated during a verified restart, never on normal startup.
    HANDLE ready = nullptr;
    std::wstring token;
    struct SavedTab { std::wstring path; bool source, active; };
    std::vector<SavedTab> resume;
};

constexpr UINT WM_UPDATE_DONE = WM_APP + 5;
constexpr UINT WM_UPDATE_PROGRESS = WM_APP + 6;
constexpr UINT UPDATE_COMMAND = 0x1A10;
constexpr UINT UPDATE_CLEANUP_TIMER = 4;
void openUpdatePanel(App& app);
void drawUpdatePanel(App& app);
bool updateInput(App& app, UINT msg, WPARAM wp, LPARAM lp);
void startUpdateJob(App& app, bool download);
void finishUpdateJob(App& app);
void cancelUpdate(App& app);
bool launchUpdateHelper(App& app);
int applyUpdate(DWORD pid);
void prepareUpdateRestart(App& app, const wchar_t* token);
void updateFirstPaint(App& app);
void cleanupUpdateHelper(App& app);
