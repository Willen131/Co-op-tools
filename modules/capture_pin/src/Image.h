// Purpose: Pin surfaces, GIF timing and cold storage.
// Entry: Image::load, cool and warm.
// Thread: Host UI.
// Ownership: Module instance.
// Dependencies: Win32, C++20.
// Failure: propagate errors at the module boundary.
#pragma once
#include <windows.h>
#include <vector>
#include <filesystem>

namespace coop::capture_pin {
struct Surface {
    std::vector<DWORD> pixels;
    std::vector<BYTE> png;
    UINT delay=100;
};
enum class Transform { Rotate, MirrorX, MirrorY };
// An optional caller-owned receipt for an exact synthetic publication.
// Validate only while this process has OpenClipboard; never adopt a new owner.
struct ClipboardLease {
    HWND owner{};
    DWORD process{},sequence{};
    bool matchesLocked() const noexcept {
        if(!owner || !process || !sequence || GetClipboardOwner()!=owner) return false;
        DWORD pid{};
        return GetWindowThreadProcessId(owner,&pid) && pid==process && GetClipboardSequenceNumber()==sequence;
    }
};
struct Image {
    UINT w{},h{};
    std::vector<Surface> frames;
    UINT loops{};
    static Image load(const std::filesystem::path&);
    static Image decode(std::vector<BYTE>&);
    static Image clipboard(const ClipboardLease* expected=nullptr);
    static Image card(std::wstring_view text);
    bool save(size_t index,const std::filesystem::path&);
    bool copy(size_t index,HWND owner,ClipboardLease* expected=nullptr);
    bool transform(Transform);
    bool store(std::ostream& out,size_t index) const;
    static Image restore(std::istream&,size_t count,uint64_t& budget);
    size_t bytes() const;
    static std::vector<BYTE> compressFrame(const std::vector<DWORD>& pixels,UINT w,UINT h,bool cold=true);
    bool cool();
    bool warm(size_t index);
};
constexpr unsigned palette[]={
    0x64748B,0x3B82F6,0x10B981,0xF59E0B,0x8B5CF6,0xF43F5E,0x06B6D4,
    0x6366F1,0xEC4899,0x14B8A6,0xF97316,0x84CC16,0x0EA5E9,
    0xBE123C,0xA16207,0x047857,0x4D7C0F,0x155E75,0x7E22CE,0xC2410C,
    0x2563EB,0xD946EF,0x475569,0xC96442,0x0891B2,0xEA580C,0x65A30D,
    0x059669,0x9333EA,0xDB2777,0x0284C7,0xDC2626,0x4F46E5};
static_assert(std::size(palette)==33);
}
