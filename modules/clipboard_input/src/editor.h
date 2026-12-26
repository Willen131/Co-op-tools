// Purpose: GPUI phrase launcher and a nonvisual adapter for legacy command tests.
// Entry: ShowPhrases, Editor::open
// Layer: L4 clipboard_input
// Thread: Host STA
// Ownership: The host owns the launcher. The adapter owns its message sink.
// License: GPL-3.0
#pragma once
#include "core.h"

namespace coop::clipboard_input {
void SetPhraseLauncher(bool (*launcher)() noexcept) noexcept;
Status ShowPhrases() noexcept;

class Editor {
    CommandBus& bus;
    Store& store;
    HWND window{};
    static LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM) noexcept;
    void command(int id);
    std::wstring read(int id) const;
public:
    Editor(CommandBus& b, Store& st) : bus(b), store(st) {}
    ~Editor();
    HWND open(bool enabled, bool visible = true);
    void close() noexcept;
    bool hasLiveResources() const noexcept { return window != nullptr; }
};
}
