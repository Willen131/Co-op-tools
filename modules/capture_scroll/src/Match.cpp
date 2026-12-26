// Purpose: Multi-band consensus and active-row verification adapted from upstream ScrollCapture.
// Entry: match.
// Thread: Capture worker.
// Ownership: Module instance.
// Dependencies: Win32, C++20.
// Failure: propagate errors at the module boundary.
#include "Stitch.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

namespace coop::capture_scroll {
namespace {
constexpr int samples=128;
using Row=std::array<int,samples>;
using Profile=std::vector<Row>;
Profile profile(const Frame& f) {
    Profile result(f.h);
    for(int y=0;y<f.h;++y) {
        for(int i=0;i<samples;++i) {
            const int x=(i+2)*f.w/(samples+4);
            const auto p=f.pixels[y*f.w+x];
            result[y][i]=int(((p>>16)&255)*3+((p>>8)&255)*6+(p&255))/10;
        }
    }
    return result;
}
struct Region {
    int left=0,right=samples;
    int mad(const Row& a,const Row& b) const {
        int sum=0;
        for(int x=left;x<right;++x) sum+=std::abs(a[x]-b[x]);
        return sum/(right-left);
    }
    bool active(const Row& a) const {
        auto [lo,hi]=std::minmax_element(a.begin()+left,a.begin()+right);
        return *hi-*lo>=10;
    }
};
}
Match match(const Frame& upper,const Frame& lower) {
    const int h=upper.h;
    if(h!=lower.h || upper.w!=lower.w || h<32) return {};
    const auto a=profile(upper), b=profile(lower);
    // Restrict matching to changing columns. Keep the full width for delivery.
    Row changed{};
    for(int y=0;y<h;++y)
        for(int x=0;x<samples;++x)
            changed[x]+=std::abs(a[y][x]-b[y][x])>7;
    Region roi;
    const int threshold=std::max(1,h/100);
    while(roi.left<samples && changed[roi.left]<threshold) ++roi.left;
    while(roi.right>roi.left && changed[roi.right-1]<threshold) --roi.right;
    if(roi.left==roi.right) return {Motion::Still};
    int top=0,end=h;
    auto same=[&](int y){return roi.mad(a[y],b[y])<=1;};
    std::vector<int> activity(h);
    for(int y=0;y<h;++y)
        for(int x=roi.left;x<roi.right;++x)
            activity[y]+=std::abs(a[y][x]-b[y][x])>9;
    // Do not extend the matching interval to an isolated caret or focus ring.
    const int floor=std::max(2,*std::max_element(activity.begin(),activity.end())/10);
    auto moving=[&](int y) {
        if(activity[y]<floor) return false;
        int movingRows=0;
        for(int j=std::max(0,y-4);j<=std::min(h-1,y+4);++j)
            movingRows+=activity[j]>=floor;
        return movingRows>=3;
    };
    while(top<h && !moving(top)) ++top;
    while(end>top && !moving(end-1)) --end;
    if(end-top<8) return {Motion::Still};
    top=std::min(top,h*48/100);
    end=std::max(end,h-h*48/100);
    const int n=end-top;
    if(n<20) return {};
    // Ten bands nominate displacements in both directions. Skip blank rows
    // when voting, so whitespace cannot outvote the moving glyphs.
    const int reach=n-std::max(10,n/7);
    std::vector<int> votes(2*reach+1);
    const int band=std::clamp(n/6,8,68);
    for(int i=0;i<10;++i) {
        const int y=top+(n-band)*i/9;
        for(int j=0;j<band;j+=std::max(1,band/6)) {
            const int r=y+j;
            if(!roi.active(a[r]) && same(r)) continue;
            for(int k=std::max(top,r-reach);k<=std::min(end-1,r+reach);++k) {
                const int error=roi.mad(a[r],b[k]);
                if(error<10) votes[r-k+reach]+=10-error;
            }
        }
    }
    std::vector<int> candidates(votes.size());
    std::iota(candidates.begin(),candidates.end(),-reach);
    const auto limit=candidates.begin()+std::min<size_t>(12,candidates.size());
    std::partial_sort(candidates.begin(),limit,candidates.end(),[&](int x,int y){
        if(votes[x+reach]!=votes[y+reach]) return votes[x+reach]>votes[y+reach];
        return std::abs(x)<std::abs(y);
    });
    double best=0;
    int delta=0;
    for(auto it=candidates.begin();it!=limit;++it) {
        const int d=*it;
        if(!votes[d+reach]) break;
        int good=0,active=0,inliers=0;
        double quality=0;
        for(int y=top+std::max(0,d);y<end+std::min(0,d);++y) {
            const int error=roi.mad(a[y],b[y-d]);
            good+=error<=7;
            if(roi.active(a[y]) || roi.active(b[y-d]) || !same(y)) {
                ++active;
                inliers+=error<=7;
                quality+=std::max(0,12-error);
            }
        }
        if(active<4 || good*100<(n-std::abs(d))*83 || inliers*100<active*78) continue;
        const double score=quality/(12*active)+0.08*good/n;
        if(score>best) {best=score;delta=d;}
    }
    if(best==0) return {};
    if(!delta) return {Motion::Still};
    if(delta<0) return {Motion::Backward};
    return {Motion::Added,delta,top,h-end};
}
}
