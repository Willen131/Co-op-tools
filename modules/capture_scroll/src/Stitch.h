// Purpose: Bounded BGRA scroll capture and disk staging.
// Entry: Stitch::append, Stitch::save.
// Thread: Single capture worker.
// Ownership: Module instance.
// Dependencies: Win32, C++20.
// Failure: propagate errors at the module boundary.
#pragma once
#include <windows.h>
#include <filesystem>
#include <vector>
#include <cstdint>

namespace coop::capture_scroll {
using Pixels = std::vector<uint32_t>;
struct Frame {
    int w{}, h{};
    Pixels pixels;
};
enum class Motion { Added, Still, Backward, Uncertain, Limit, Error };
struct Match {
    Motion motion{Motion::Uncertain};
    int delta{}, top{}, bottom{};
};
inline bool nonBlack(const Frame& frame) {
    if(frame.w<8 || frame.h<8 || frame.pixels.size()!=size_t(frame.w)*frame.h) return false;
    uint32_t bits=0;
    for(int y=1;y<16;y+=2) for(int x=1;x<16;x+=2)
        bits|=frame.pixels[size_t(frame.h*y/16)*frame.w+frame.w*x/16];
    return (bits&0xffffff)!=0;
}
struct ClipboardImage {
    HGLOBAL png{},v5{},dib{};
    ClipboardImage()=default;
    ClipboardImage(const ClipboardImage&)=delete;
    ClipboardImage& operator=(const ClipboardImage&)=delete;
    ~ClipboardImage(){clear();}
    void clear() noexcept;
    bool publish(HWND owner);
};
Match match(const Frame&, const Frame&);

class Stitch {
    Frame previous,thumbnail;
    int stride=1;
    void sample(const uint32_t* first,int width,int start,int end);
    Pixels staged;
    std::filesystem::path directory;
    HANDLE file{INVALID_HANDLE_VALUE};
    size_t budget;
    int height{}, count{};
    bool failed{};
    bool spill();
    bool readRows(int y,int rows,void* destination);
    bool png(const std::filesystem::path&);
public:
    explicit Stitch(std::filesystem::path dir, size_t limit=32u<<20)
        : directory(std::move(dir)), budget(limit) {}
    ~Stitch();
    Stitch(const Stitch&)=delete;
    Stitch& operator=(const Stitch&)=delete;
    Match append(Frame frame);
    bool prepareClipboard(const std::filesystem::path&,ClipboardImage&);
    bool save(const std::filesystem::path& path);
    const Frame& preview() const {return thumbnail;}
    int rows() const { return height; }
    bool spilled() const { return file!=INVALID_HANDLE_VALUE; }
};
}
