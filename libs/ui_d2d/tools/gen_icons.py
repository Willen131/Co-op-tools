# Layer: L2 libs/ui_d2d/tools (Reproducible SVG Icon & Registry Generator)
# Role: Single-source-of-truth generator for 73 pure-path 24x24 SVG icons, manifest.json, tool-map.json, and IconData.inc.
# Entry: py -3 -B libs/ui_d2d/tools/gen_icons.py [--root PATH]
# Scope: Writes assets/icons/* and libs/ui_d2d/src/IconData.inc; zero temporary-artifact references.
# Thread: Single-threaded build-time script; deterministic UTF-8 output.
# Ownership: Generated assets and C++ include table owned by assets/icons and libs/ui_d2d.
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import json
import xml.etree.ElementTree as ET
from pathlib import Path

# Tuple: (enum_id, slug, category, fill_mode, [svg_path_d, ...])
# fill_mode: False = stroke-only (1.85px round), True = solid fill (brand mark)
ICONS: list[tuple[str, str, str, bool, list[str]]] = [
    # --- Navigation & Brand (8) ---
    ("BrandCoop", "brand-coop", "brand", True, [
        # -9 degree keycap and CO. Reverse the inner contours for nonzero fill.
        "M10.299 1.259C14.373 0.614 16.595 0.262 18.471 1.319"
        "C20.748 2.506 21.447 4.524 22.224 9.431L22.576 11.654"
        "C23.324 16.376 23.27 18.433 21.463 20.208C19.998 21.744 17.775 22.096 13.701 22.741"
        "C9.627 23.386 7.405 23.738 5.537 22.731C3.269 21.601 2.583 19.661 1.835 14.939"
        "L1.483 12.717C0.705 7.809 0.747 5.674 2.545 3.841C4.002 2.256 6.225 1.904 10.299 1.259Z"
        "M10.533 2.74C7.041 3.294 5.136 3.595 3.889 4.968C2.351 6.555 2.319 8.408 2.993 12.667"
        "C3.668 16.927 4.271 18.678 6.225 19.712C7.835 20.633 9.74 20.331 13.232 19.778"
        "C16.724 19.225 18.629 18.923 19.876 17.55C21.414 15.963 21.446 14.111 20.772 9.851"
        "C20.097 5.592 19.494 3.84 17.541 2.806C15.93 1.886 14.026 2.187 10.533 2.74Z",
        "M10.627 6.446C12.372 7.157 11.689 9.316 9.985 8.864C8.398 8.432 6.914 9.616 7.155 11.135"
        "S9.172 13.321 10.548 12.42C12.029 11.464 13.346 13.306 11.906 14.521"
        "A4.912 4.912 0 1 1 10.627 6.446ZM19.004 8.062A3.113 3.113 0 0 1 19.491 11.136"
        "L19.289 11.662A3.113 3.113 0 0 1 16.87 13.621L16.314 13.709"
        "A3.113 3.113 0 0 1 13.408 12.593L13.054 12.156A3.113 3.113 0 0 1 12.567 9.082L12.769 8.556"
        "A3.113 3.113 0 0 1 15.188 6.597L15.744 6.509A3.113 3.113 0 0 1 18.649 7.625ZM17.714 9.842"
        "A1.706 1.706 0 1 0 14.344 10.376A1.706 1.706 0 1 0 17.714 9.842Z",
    ]),
    ("NavHome", "nav-home", "nav", False, [
        "M3 10.5L12 3L21 10.5",
        "M5 9.5V19A2 2 0 0 0 7 21H17A2 2 0 0 0 19 19V9.5",
        "M9.5 21V14.5A1.5 1.5 0 0 1 11 13H13A1.5 1.5 0 0 1 14.5 14.5V21",
    ]),
    ("NavSearch", "nav-search", "nav", False, [
        "M11 3A8 8 0 1 0 11 19A8 8 0 1 0 11 3Z",
        "M21 21L16.65 16.65",
    ]),
    ("NavCapture", "nav-capture", "nav", False, [
        "M4 8V6A2 2 0 0 1 6 4H8",
        "M16 4H18A2 2 0 0 1 20 6V8",
        "M20 16V18A2 2 0 0 1 18 20H16",
        "M8 20H6A2 2 0 0 1 4 18V16",
        "M12 8.5A3.5 3.5 0 1 0 12 15.5A3.5 3.5 0 1 0 12 8.5Z",
    ]),
    ("NavInput", "nav-input", "nav", False, [
        "M9 3H15A1 1 0 0 1 16 4V6A1 1 0 0 1 15 7H9A1 1 0 0 1 8 6V4A1 1 0 0 1 9 3Z",
        "M16 5H18A2 2 0 0 1 20 7V19A2 2 0 0 1 18 21H6A2 2 0 0 1 4 19V7A2 2 0 0 1 6 5H8",
        "M8 12H16",
        "M8 16H13",
    ]),
    ("NavWindow", "nav-window", "nav", False, [
        "M4 3H10A1 1 0 0 1 11 4V10A1 1 0 0 1 10 11H4A1 1 0 0 1 3 10V4A1 1 0 0 1 4 3Z",
        "M14 3H20A1 1 0 0 1 21 4V10A1 1 0 0 1 20 11H14A1 1 0 0 1 13 10V4A1 1 0 0 1 14 3Z",
        "M4 13H10A1 1 0 0 1 11 14V20A1 1 0 0 1 10 21H4A1 1 0 0 1 3 20V14A1 1 0 0 1 4 13Z",
        "M14 13H20A1 1 0 0 1 21 14V20A1 1 0 0 1 20 21H14A1 1 0 0 1 13 20V14A1 1 0 0 1 14 13Z",
    ]),
    ("NavDevtools", "nav-devtools", "nav", False, [
        "M4 17L10 11L4 5",
        "M12 19H20",
    ]),
    ("NavSettings", "nav-settings", "nav", False, [
        "M4 6H10", "M14 6H20", "M12 4A2 2 0 1 0 12 8A2 2 0 1 0 12 4Z",
        "M4 12H6", "M10 12H20", "M8 10A2 2 0 1 0 8 14A2 2 0 1 0 8 10Z",
        "M4 18H14", "M18 18H20", "M16 16A2 2 0 1 0 16 20A2 2 0 1 0 16 16Z",
    ]),
    # --- Tools: Search & File Domain (6) ---
    ("ToolOmniSearch", "tool-omni-search", "tool", False, [
        "M10.5 3.5A7 7 0 1 0 10.5 17.5A7 7 0 1 0 10.5 3.5Z",
        "M20.5 20.5L15.6 15.6",
        "M11 7L8.5 11H11.5L10 14.5",
    ]),
    ("ToolBookmarks", "tool-bookmarks", "tool", False, [
        "M6 3H18A1 1 0 0 1 19 4V21L12 16.5L5 21V4A1 1 0 0 1 6 3Z",
    ]),
    ("ToolCalculator", "tool-calculator", "tool", False, [
        "M6 2H18A2 2 0 0 1 20 4V20A2 2 0 0 1 18 22H6A2 2 0 0 1 4 20V4A2 2 0 0 1 6 2Z",
        "M8 6H16",
        "M8 11H10", "M14 11H16", "M8 15H10", "M14 15H16", "M8 18.5H16",
    ]),
    ("ToolFileDialog", "tool-file-dialog", "tool", False, [
        "M3 7V5A2 2 0 0 1 5 3H9L11 5.5H19A2 2 0 0 1 21 7.5V18A2 2 0 0 1 19 20H5A2 2 0 0 1 3 18V16",
        "M3 12H13", "M9.5 8.5L13 12L9.5 15.5",
    ]),
    ("ToolLocksmith", "tool-locksmith", "tool", False, [
        "M5 11H19A2 2 0 0 1 21 13V19A2 2 0 0 1 19 21H5A2 2 0 0 1 3 19V13A2 2 0 0 1 5 11Z",
        "M7.5 11V7.5A4.5 4.5 0 0 1 16.2 6",
        "M12 15V17.5",
    ]),
    ("ToolCommandPalette", "tool-command-palette", "tool", False, [
        "M7 7A2.5 2.5 0 1 1 9.5 9.5V14.5A2.5 2.5 0 1 1 7 17A2.5 2.5 0 0 1 9.5 14.5H14.5A2.5 2.5 0 1 1 17 17A2.5 2.5 0 0 1 14.5 14.5V9.5A2.5 2.5 0 1 1 17 7A2.5 2.5 0 0 1 14.5 9.5H9.5A2.5 2.5 0 0 1 7 7Z",
    ]),
]

ICONS.extend([
    # --- Tools: Capture, Media & Present Domain (9) ---
    ("ToolSnip", "tool-snip", "tool", False, [
        "M6 3.5A2.5 2.5 0 1 0 6 8.5A2.5 2.5 0 1 0 6 3.5Z",
        "M6 15.5A2.5 2.5 0 1 0 6 20.5A2.5 2.5 0 1 0 6 15.5Z",
        "M20 4L8.1 15.9",
        "M8.1 8.1L12 12",
        "M14.8 14.8L20 20",
    ]),
    ("ToolScrollCapture", "tool-scroll-capture", "tool", False, [
        "M5 4H19A2 2 0 0 1 21 6V18A2 2 0 0 1 19 20H5A2 2 0 0 1 3 18V6A2 2 0 0 1 5 4Z",
        "M12 7V17",
        "M9 9.5L12 6.5L15 9.5",
        "M9 14.5L12 17.5L15 14.5",
    ]),
    ("ToolPin", "tool-pin", "tool", False, [
        "M12 17V22",
        "M9 4H15L14 10L17.5 13.5V16H6.5V13.5L10 10L9 4Z",
    ]),
    ("ToolRecordStudio", "tool-record-studio", "tool", False, [
        "M4 6H14A2 2 0 0 1 16 8V16A2 2 0 0 1 14 18H4A2 2 0 0 1 2 16V8A2 2 0 0 1 4 6Z",
        "M16 10L22 7V17L16 14Z",
        "M9 10A2 2 0 1 0 9 14A2 2 0 1 0 9 10Z",
    ]),
    ("ToolPhotoViewer", "tool-photo-viewer", "tool", False, [
        "M5 3H19A2 2 0 0 1 21 5V19A2 2 0 0 1 19 21H5A2 2 0 0 1 3 19V5A2 2 0 0 1 5 3Z",
        "M8.5 7A1.5 1.5 0 1 0 8.5 10A1.5 1.5 0 1 0 8.5 7Z",
        "M21 15.5L16.5 11L7 21",
    ]),
    ("ToolSpotlight", "tool-spotlight", "tool", False, [
        "M11 3A8 8 0 1 0 11 19A8 8 0 1 0 11 3Z",
        "M21 21L16.65 16.65",
        "M11 8V14", "M8 11H14",
    ]),
    ("ToolKeycast", "tool-keycast", "tool", False, [
        "M4 5H20A2 2 0 0 1 22 7V17A2 2 0 0 1 20 19H4A2 2 0 0 1 2 17V7A2 2 0 0 1 4 5Z",
        "M6 9H8", "M11 9H13", "M16 9H18", "M7 15H17",
    ]),
    ("ToolBeautyShell", "tool-beauty-shell", "tool", False, [
        "M4 4H20A2 2 0 0 1 22 6V18A2 2 0 0 1 20 20H4A2 2 0 0 1 2 18V6A2 2 0 0 1 4 4Z",
        "M7 8H17A1 1 0 0 1 18 9V15A1 1 0 0 1 17 16H7A1 1 0 0 1 6 15V9A1 1 0 0 1 7 8Z",
    ]),
    ("ToolWatermark", "tool-watermark", "tool", False, [
        "M12 3L14.6 8.4L20.5 9.2L16.2 13.4L17.2 19.3L12 16.5L6.8 19.3L7.8 13.4L3.5 9.2L9.4 8.4Z",
    ]),
    # --- Tools: OCR & Translate Domain (3) ---
    ("ToolOcr", "tool-ocr", "tool", False, [
        "M3 7V5A2 2 0 0 1 5 3H7",
        "M17 3H19A2 2 0 0 1 21 5V7",
        "M21 17V19A2 2 0 0 1 19 21H17",
        "M7 21H5A2 2 0 0 1 3 19V17",
        "M7 8.5H15", "M7 12H17", "M7 15.5H13",
    ]),
    ("ToolTranslate", "tool-translate", "tool", False, [
        "M12 2A10 10 0 1 0 12 22A10 10 0 1 0 12 2Z",
        "M2 12H22",
        "M12 2C14.8 4.8 16.2 8.2 16.2 12C16.2 15.8 14.8 19.2 12 22",
        "M12 2C9.2 4.8 7.8 8.2 7.8 12C7.8 15.8 9.2 19.2 12 22",
    ]),
    ("ToolTableExtract", "tool-table-extract", "tool", False, [
        "M5 3H19A2 2 0 0 1 21 5V19A2 2 0 0 1 19 21H5A2 2 0 0 1 3 19V5A2 2 0 0 1 5 3Z",
        "M3 9H21", "M3 15H21", "M9 3V21", "M15 9V21",
    ]),
    # --- Tools: Clipboard, Input, Todo & Sync Domain (5) ---
    ("ToolClipboard", "tool-clipboard", "tool", False, [
        "M9 2H15A1 1 0 0 1 16 3V5A1 1 0 0 1 15 6H9A1 1 0 0 1 8 5V3A1 1 0 0 1 9 2Z",
        "M16 4H18A2 2 0 0 1 20 6V19A2 2 0 0 1 18 21H6A2 2 0 0 1 4 19V6A2 2 0 0 1 6 4H8",
        "M8 11H16", "M8 15H16", "M8 18.5H12",
    ]),
    ("ToolPhrase", "tool-phrase", "tool", False, [
        "M8 4H6A2 2 0 0 0 4 6V9.5A2 2 0 0 1 2 11.5V12.5A2 2 0 0 1 4 14.5V18A2 2 0 0 0 6 20H8",
        "M16 4H18A2 2 0 0 1 20 6V9.5A2 2 0 0 0 22 11.5V12.5A2 2 0 0 0 20 14.5V18A2 2 0 0 1 18 20H16",
        "M9 12H15",
    ]),
    ("ToolPasteQueue", "tool-paste-queue", "tool", False, [
        "M4 6H20", "M4 12H16", "M4 18H12",
        "M16 15L19 18L16 21", "M19 18H13",
    ]),
    ("ToolTodo", "tool-todo", "tool", False, [
        "M5 3H19A2 2 0 0 1 21 5V19A2 2 0 0 1 19 21H5A2 2 0 0 1 3 19V5A2 2 0 0 1 5 3Z",
        "M8 12.5L10.8 15.3L16.5 9.5",
    ]),
    ("ToolSync", "tool-sync", "tool", False, [
        "M12 2L4 5.5V11.5C4 16.4 7.4 20.6 12 22C16.6 20.6 20 16.4 20 11.5V5.5L12 2Z",
        "M9 12.2L11.2 14.4L15.5 9.8",
    ]),
    # --- Tools: Window, Gesture & Remap Domain (5) ---
    ("ToolMouseGesture", "tool-mouse-gesture", "tool", False, [
        "M12 2A6.5 6.5 0 0 1 18.5 8.5V15.5A6.5 6.5 0 0 1 5.5 15.5V8.5A6.5 6.5 0 0 1 12 2Z",
        "M12 6V10.5",
    ]),
    ("ToolKeyRemap", "tool-key-remap", "tool", False, [
        "M4 3H9.5A1.5 1.5 0 0 1 11 4.5V10A1.5 1.5 0 0 1 9.5 11.5H4A1.5 1.5 0 0 1 2.5 10V4.5A1.5 1.5 0 0 1 4 3Z",
        "M14.5 12.5H20A1.5 1.5 0 0 1 21.5 14V19.5A1.5 1.5 0 0 1 20 21H14.5A1.5 1.5 0 0 1 13 19.5V14A1.5 1.5 0 0 1 14.5 12.5Z",
        "M14 5.5H16.5A2 2 0 0 1 18.5 7.5V10", "M16.5 8L18.5 10L20.5 8",
        "M10 18.5H7.5A2 2 0 0 1 5.5 16.5V14", "M3.5 16L5.5 14L7.5 16",
    ]),
    ("ToolSnapZones", "tool-snap-zones", "tool", False, [
        "M5 3H19A2 2 0 0 1 21 5V19A2 2 0 0 1 19 21H5A2 2 0 0 1 3 19V5A2 2 0 0 1 5 3Z",
        "M11 3V21", "M11 12H21",
    ]),
    ("ToolWorkspaces", "tool-workspaces", "tool", False, [
        "M12 3L21 7.5L12 12L3 7.5Z",
        "M3 12.5L12 17L21 12.5",
        "M3 17L12 21.5L21 17",
    ]),
    ("ToolAltTab", "tool-alt-tab", "tool", False, [
        "M4 4H16A2 2 0 0 1 18 6V14A2 2 0 0 1 16 16H4A2 2 0 0 1 2 14V6A2 2 0 0 1 4 4Z",
        "M2 8H18",
        "M8 20H20A2 2 0 0 0 22 18V10",
    ]),
])

ICONS.extend([
    # --- Tools: Dev & System Domain (5) ---
    ("ToolColorPicker", "tool-color-picker", "tool", False, [
        "M20.2 3.8A2.8 2.8 0 0 1 20.2 7.8L17.4 10.6L13.4 6.6L16.2 3.8A2.8 2.8 0 0 1 20.2 3.8Z",
        "M12.2 5.4L18.6 11.8",
        "M15.4 10.6L8 18L4 20L6 16L13.4 8.6",
    ]),
    ("ToolPortKiller", "tool-port-killer", "tool", False, [
        "M12 3V11",
        "M17.6 6.4A8.5 8.5 0 1 1 6.4 6.4",
    ]),
    ("ToolAwakeDimmer", "tool-awake-dimmer", "tool", False, [
        "M20.5 13A8.5 8.5 0 1 1 11 3.5A6.5 6.5 0 0 0 20.5 13Z",
        "M17 4V8", "M15 6H19",
    ]),
    ("ToolAudioSwitch", "tool-audio-switch", "tool", False, [
        "M11 5L6 9H3A1 1 0 0 0 2 10V14A1 1 0 0 0 3 15H6L11 19V5Z",
        "M15.5 8.5A5 5 0 0 1 15.5 15.5",
        "M18.8 5.5A9 9 0 0 1 18.8 18.5",
    ]),
    ("ToolCleanPaste", "tool-clean-paste", "tool", False, [
        "M12 3L13.8 8.2L19 10L13.8 11.8L12 17L10.2 11.8L5 10L10.2 8.2Z",
        "M19 15V19", "M17 17H21",
        "M5 18.5A1.5 1.5 0 1 0 5 21.5A1.5 1.5 0 1 0 5 18.5Z",
    ]),
    # --- Floating Toolbar, Markup & Overlay Actions (22) ---
    ("ActRect", "act-rect", "action", False, [
        "M5 4H19A2 2 0 0 1 21 6V18A2 2 0 0 1 19 20H5A2 2 0 0 1 3 18V6A2 2 0 0 1 5 4Z",
    ]),
    ("ActEllipse", "act-ellipse", "action", False, [
        "M12 4A9 8 0 1 0 12 20A9 8 0 1 0 12 4Z",
    ]),
    ("ActLine", "act-line", "action", False, ["M4 20L20 4"]),
    ("ActArrow", "act-arrow", "action", False, ["M5 19L19 5", "M10 5H19V14"]),
    ("ActPen", "act-pen", "action", False, [
        "M17.5 3.5A2.12 2.12 0 0 1 20.5 6.5L8 19L3 20.5L4.5 15.5Z",
        "M14.5 6.5L17.5 9.5",
    ]),
    ("ActHighlight", "act-highlight", "action", False, [
        "M15 4L20 9L10 19H5V14Z",
        "M4 21H20",
    ]),
    ("ActMosaic", "act-mosaic", "action", False, [
        "M4 4H9V9H4Z", "M15 4H20V9H15Z",
        "M9.5 9.5H14.5V14.5H9.5Z",
        "M4 15H9V20H4Z", "M15 15H20V20H15Z",
    ]),
    ("ActBlur", "act-blur", "action", False, [
        "M12 3C12 3 6 9.6 6 14A6 6 0 0 0 18 14C18 9.6 12 3 12 3Z",
        "M12 11A3 3 0 0 0 9 14",
    ]),
    ("ActText", "act-text", "action", False, [
        "M5 4H19A2 2 0 0 1 21 6V18A2 2 0 0 1 19 20H5A2 2 0 0 1 3 18V6A2 2 0 0 1 5 4Z",
        "M7 9H17", "M7 13H14", "M7 17H11",
    ]),
    ("ActNumber", "act-number", "action", False, [
        "M12 3A9 9 0 1 0 12 21A9 9 0 1 0 12 3Z",
        "M12 8.5A3.5 3.5 0 1 0 12 15.5A3.5 3.5 0 1 0 12 8.5Z",
    ]),
    ("ActEraser", "act-eraser", "action", False, [
        "M7 20H20",
        "M5.5 15.5L13.5 7.5A2.12 2.12 0 0 1 16.5 7.5L19.5 10.5A2.12 2.12 0 0 1 19.5 13.5L13 20H8L5.5 17.5A1.4 1.4 0 0 1 5.5 15.5Z",
        "M10.5 10.5L15.5 15.5",
    ]),
    ("ActInpaint", "act-inpaint", "action", False, [
        "M4 20L15 9",
        "M15 3V7", "M13 5H17",
        "M19 9V13", "M17 11H21",
        "M9 3V5.5", "M7.75 4.25H10.25",
    ]),
    ("ActUndo", "act-undo", "action", False, [
        "M9 14L4 9L9 4",
        "M4 9H14.5A5.5 5.5 0 0 1 14.5 20H11",
    ]),
    ("ActRedo", "act-redo", "action", False, [
        "M15 14L20 9L15 4",
        "M20 9H9.5A5.5 5.5 0 0 0 9.5 20H13",
    ]),
    ("ActCopy", "act-copy", "action", False, [
        "M10 8H19A2 2 0 0 1 21 10V19A2 2 0 0 1 19 21H10A2 2 0 0 1 8 19V10A2 2 0 0 1 10 8Z",
        "M5 16H4A2 2 0 0 1 2 14V5A2 2 0 0 1 4 3H13A2 2 0 0 1 15 5V6",
    ]),
    ("ActSave", "act-save", "action", False, [
        "M12 3V15", "M7 10L12 15L17 10",
        "M4 16V19A2 2 0 0 0 6 21H18A2 2 0 0 0 20 19V16",
    ]),
    ("ActClose", "act-close", "action", False, ["M18 6L6 18", "M6 6L18 18"]),
    ("ActCheck", "act-check", "action", False, ["M20 6L9 17L4 12"]),
    ("ActChevronRight", "act-chevron-right", "action", False, ["M9 6L15 12L9 18"]),
    ("ActThemeSun", "act-theme-sun", "action", False, [
        "M12 8A4 4 0 1 0 12 16A4 4 0 1 0 12 8Z",
        "M12 2V4", "M12 20V22", "M2 12H4", "M20 12H22",
        "M4.9 4.9L6.3 6.3", "M17.7 17.7L19.1 19.1",
        "M19.1 4.9L17.7 6.3", "M6.3 17.7L4.9 19.1",
    ]),
    ("ActThemeMoon", "act-theme-moon", "action", False, [
        "M20.5 13A8.5 8.5 0 1 1 11 3.5A6.5 6.5 0 0 0 20.5 13Z",
    ]),
    ("ActMicMute", "act-mic-mute", "action", False, [
        "M9 5A3 3 0 0 1 15 5V11A3 3 0 0 1 9 11Z",
        "M5 11A7 7 0 0 0 19 11", "M12 18V22", "M8 22H16",
        "M3 3L21 21",
    ]),
    # --- Tools: Kernel-Contract Dedicated Semantic Additions (7, indices 63-69) ---
    ("ToolContentSearch", "tool-content-search", "tool", False, [
        "M14 2.5H6A2 2 0 0 0 4 4.5V19.5A2 2 0 0 0 6 21.5H11",
        "M14 2.5L19 7.5V10.5",
        "M14 2.5V7.5H19",
        "M7.5 10H13", "M7.5 13.5H10.5", "M7.5 17H10",
        "M15.5 13A3.5 3.5 0 1 0 15.5 20A3.5 3.5 0 1 0 15.5 13Z",
        "M18 19L20.8 21.8",
    ]),
    ("ToolQuickLook", "tool-quick-look", "tool", False, [
        "M2.5 12C4.5 7.8 8 5.5 12 5.5C16 5.5 19.5 7.8 21.5 12C19.5 16.2 16 18.5 12 18.5C8 18.5 4.5 16.2 2.5 12Z",
        "M12 9A3 3 0 1 0 12 15A3 3 0 1 0 12 9Z",
    ]),
    ("ToolCliMcp", "tool-cli-mcp", "tool", False, [
        "M5 3.5H19A2 2 0 0 1 21 5.5V15.5A2 2 0 0 1 19 17.5H5A2 2 0 0 1 3 15.5V5.5A2 2 0 0 1 5 3.5Z",
        "M7.5 8L10.5 10.5L7.5 13",
        "M12.5 13H16.5",
        "M12 17.5V20.5",
        "M8 20.5H16",
    ]),
    ("ToolAnnotation", "tool-annotation", "tool", False, [
        "M12 4H5A2 2 0 0 0 3 6V19A2 2 0 0 0 5 21H18A2 2 0 0 0 20 19V12",
        "M17.8 3.2A2.12 2.12 0 0 1 20.8 6.2L12.5 14.5L9 15.5L10 12Z",
        "M15.5 5.5L18.5 8.5",
    ]),
    ("ToolPinGroups", "tool-pin-groups", "tool", False, [
        "M7.5 3H12.5L12 6L13.5 7.5H6.5L8 6Z",
        "M10 7.5V11.5",
        "M4.5 9.5H15A1.5 1.5 0 0 1 16.5 11V16.5A1.5 1.5 0 0 1 15 18H4.5A1.5 1.5 0 0 1 3 16.5V11A1.5 1.5 0 0 1 4.5 9.5Z",
        "M6.5 18V19.5A1.5 1.5 0 0 0 8 21H19.5A1.5 1.5 0 0 0 21 19.5V13.5A1.5 1.5 0 0 0 19.5 12H16.5",
    ]),
    ("ToolAutoZoom", "tool-auto-zoom", "tool", False, [
        "M4 8.5V4H8.5", "M4 4L8 8",
        "M15.5 4H20V8.5", "M20 4L16 8",
        "M20 15.5V20H15.5", "M20 20L16 16",
        "M8.5 20H4V15.5", "M4 20L8 16",
        "M12 9.5A2.5 2.5 0 1 0 12 14.5A2.5 2.5 0 1 0 12 9.5Z",
    ]),
    ("ToolLuaAutomation", "tool-lua-automation", "tool", False, [
        "M11 6.7A5.8 5.8 0 1 0 11 18.3A5.8 5.8 0 1 0 11 6.7Z",
        "M13 9A1.5 1.5 0 1 0 13 12A1.5 1.5 0 1 0 13 9Z",
        "M19 3A1.8 1.8 0 1 0 19 6.6A1.8 1.8 0 1 0 19 3Z",
        "M4.2 6.8A8.8 8.8 0 1 0 19.5 14.8",
    ]),
    # --- Actions: Recorder Preparation Audio Additions (3, indices 70-72) ---
    ("ActSpeaker", "act-speaker", "action", False, [
        "M11 5L6 9H3A1 1 0 0 0 2 10V14A1 1 0 0 0 3 15H6L11 19V5Z",
        "M15.5 8.5A5 5 0 0 1 15.5 15.5",
        "M18.8 5.5A9 9 0 0 1 18.8 18.5",
    ]),
    ("ActSpeakerMute", "act-speaker-mute", "action", False, [
        "M11 5L6 9H3A1 1 0 0 0 2 10V14A1 1 0 0 0 3 15H6L11 19V5Z",
        "M16 9L22 15",
        "M22 9L16 15",
    ]),
    ("ActMic", "act-mic", "action", False, [
        "M9 5A3 3 0 0 1 15 5V11A3 3 0 0 1 9 11Z",
        "M5 11A7 7 0 0 0 19 11",
        "M12 18V22",
        "M8 22H16",
    ]),
])

# Exact 32 kernel_contract.md tool keys -> unique icon slugs (no .svg suffix)
TOOL_KEY_MAP: list[tuple[str, str]] = [
    ("file_search", "tool-omni-search"),
    ("content_search", "tool-content-search"),
    ("launcher", "tool-command-palette"),
    ("dialog_jump", "tool-file-dialog"),
    ("quick_look", "tool-quick-look"),
    ("cli_mcp", "tool-cli-mcp"),
    ("snip", "tool-snip"),
    ("annotation", "tool-annotation"),
    ("scroll_capture", "tool-scroll-capture"),
    ("pin", "tool-pin"),
    ("pin_groups", "tool-pin-groups"),
    ("ocr", "tool-ocr"),
    ("translate", "tool-translate"),
    ("recorder", "tool-record-studio"),
    ("auto_zoom", "tool-auto-zoom"),
    ("spotlight", "tool-spotlight"),
    ("keycast", "tool-keycast"),
    ("mouse_gesture", "tool-mouse-gesture"),
    ("lua_automation", "tool-lua-automation"),
    ("clipboard", "tool-clipboard"),
    ("text_expander", "tool-phrase"),
    ("keyboard_remap", "tool-key-remap"),
    ("snap_zones", "tool-snap-zones"),
    ("workspaces", "tool-workspaces"),
    ("alt_tab", "tool-alt-tab"),
    ("photo_viewer", "tool-photo-viewer"),
    ("file_locksmith", "tool-locksmith"),
    ("todo_sync", "tool-todo"),
    ("color_picker", "tool-color-picker"),
    ("port_process_killer", "tool-port-killer"),
    ("awake_night_dimmer", "tool-awake-dimmer"),
    ("audio_clean_paste", "tool-audio-switch"),
]


def render_svg(fill_mode: bool, paths: list[str]) -> str:
    if fill_mode:
        hdr = (
            '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" '
            'viewBox="0 0 24 24" fill="currentColor">'
        )
    else:
        hdr = (
            '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" '
            'viewBox="0 0 24 24" fill="none" stroke="currentColor" '
            'stroke-width="1.85" stroke-linecap="round" stroke-linejoin="round">'
        )
    body = "\n".join(f'  <path d="{d}"/>' for d in paths)
    return f"{hdr}\n{body}\n</svg>\n"


def generate(root: Path) -> None:
    icons_dir = root / "assets" / "icons"
    cpp_inc_path = root / "libs" / "ui_d2d" / "src" / "IconData.inc"
    icons_dir.mkdir(parents=True, exist_ok=True)
    cpp_inc_path.parent.mkdir(parents=True, exist_ok=True)

    slug_to_enum: dict[str, str] = {}
    slug_to_cat: dict[str, str] = {}
    manifest = []
    inc_lines = [
        f"// Auto-generated single-source-of-truth SVG path table ({len(ICONS)} icons, {len(TOOL_KEY_MAP)} tool keys).",
        "// Generated by libs/ui_d2d/tools/gen_icons.py; included exclusively by IconRegistry.cpp.",
        "",
    ]

    for idx, (enum_id, slug, cat, fill_mode, paths) in enumerate(ICONS):
        assert slug not in slug_to_enum, f"duplicate slug: {slug}"
        assert not slug.endswith(".svg"), f"slug must omit .svg suffix: {slug}"
        slug_to_enum[slug] = enum_id
        slug_to_cat[slug] = cat
        svg_text = render_svg(fill_mode, paths)
        xml_root = ET.fromstring(svg_text)
        for child in xml_root:
            tag = child.tag.split("}")[-1]
            assert tag == "path", f"{slug}: forbidden SVG element <{tag}>"
            assert child.attrib.get("d"), f"{slug}: empty path"
        (icons_dir / f"{slug}.svg").write_text(svg_text, encoding="utf-8", newline="\n")
        manifest.append({
            "index": idx, "enum": enum_id, "slug": slug,
            "category": cat, "fillMode": fill_mode, "pathCount": len(paths),
        })
        path_lits = ", ".join(f'"{p}"' for p in paths)
        inc_lines.append(f"static constexpr std::string_view kPaths_{enum_id}[] = {{{path_lits}}};")

    assert len(TOOL_KEY_MAP) == 32, f"expected 32 tool keys, got {len(TOOL_KEY_MAP)}"
    seen_keys: set[str] = set()
    seen_mapped_slugs: set[str] = set()
    tool_map_json: dict[str, str] = {}
    for key, slug in TOOL_KEY_MAP:
        assert key not in seen_keys, f"duplicate tool key: {key}"
        assert slug not in seen_mapped_slugs, f"duplicate mapped slug: {slug}"
        assert slug in slug_to_enum, f"unknown slug in tool map: {slug}"
        assert slug_to_cat[slug] == "tool", f"tool key {key} must map to tool category: {slug}"
        seen_keys.add(key)
        seen_mapped_slugs.add(slug)
        tool_map_json[key] = slug

    inc_lines.extend(["", "static constexpr IconDescriptor kIconTable[] = {"])
    cat_map = {"brand": "IconCategory::Brand", "nav": "IconCategory::Navigation",
               "tool": "IconCategory::Tool", "action": "IconCategory::Action"}
    for enum_id, slug, cat, fill_mode, paths in ICONS:
        fm = "true" if fill_mode else "false"
        inc_lines.append(
            f'    {{IconId::{enum_id}, "{slug}", {cat_map[cat]}, {fm}, kPaths_{enum_id}, {len(paths)}, 24.0f}},'
        )
    inc_lines.extend(["};", "", "static constexpr ToolIconMapping kToolIconMap[] = {"])
    for key, slug in TOOL_KEY_MAP:
        inc_lines.append(f'    {{"{key}", IconId::{slug_to_enum[slug]}, "{slug}"}},')
    inc_lines.append("};")

    cpp_inc_path.write_text("\n".join(inc_lines) + "\n", encoding="utf-8", newline="\n")
    (icons_dir / "manifest.json").write_text(
        json.dumps({"count": len(manifest), "viewBox": "0 0 24 24", "icons": manifest}, indent=2) + "\n",
        encoding="utf-8", newline="\n",
    )
    (icons_dir / "tool-map.json").write_text(
        json.dumps(tool_map_json, indent=2) + "\n", encoding="utf-8", newline="\n",
    )
    print(f"Generated {len(manifest)} SVG icons, manifest.json, tool-map.json ({len(tool_map_json)}), IconData.inc")


def main() -> None:
    parser = argparse.ArgumentParser(description="Generate Co-op Tools SVG icons and C++ registry table.")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[3])
    generate(parser.parse_args().root.resolve())


if __name__ == "__main__":
    main()
