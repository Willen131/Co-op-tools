// Purpose: Win32 clipboard publication boundary for rollback and format tests
// Entry: publishTable
// Layer: L4 ocr_translate
// Thread: Worker-Pool
// Ownership: The clipboard takes each accepted HGLOBAL
// License: GPL-3.0
#pragma once
#include "table.h"
#include <windows.h>

namespace coop::ocr_translate {
struct ClipboardApi {
    decltype(&OpenClipboard) open = OpenClipboard;
    decltype(&EmptyClipboard) empty = EmptyClipboard;
    decltype(&SetClipboardData) set = SetClipboardData;
    decltype(&CloseClipboard) close = CloseClipboard;
};
void publishTable(const OcrTableGrid &, bool markdown, const ClipboardApi &);
} // namespace coop::ocr_translate
