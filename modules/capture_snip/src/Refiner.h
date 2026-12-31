// Purpose: Optional local model and event-driven refinement
// Entry: Refiner
// Layer: L4 capture_snip
// Thread: UI and single background worker
// Ownership: session-local resources
// License: GPL-3.0
#pragma once
#include "Markup.h"
#include <memory>
namespace cv { class Mat; }
namespace coop::capture_snip {
constexpr UINT refined = WM_APP + 73;
class Refiner {
    struct State;
    std::unique_ptr<State> state;
public:
    Refiner();
    ~Refiner();
    void open(HWND);
    void reset() noexcept;
    bool available() const noexcept { return state != nullptr; }
    const Mark *requested{};
    cv::Mat lookup(const cv::Mat&, const cv::Mat&, const Mark&);
};
} // namespace coop::capture_snip
