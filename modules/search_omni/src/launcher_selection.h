// Purpose: Launcher app ranking and page selection
// Entry: launcher_detail::appRank, launcher_detail::selectPage, launcher_detail::selectVerifiedPage
// Layer: L4 search
// Thread: Query worker, no shared mutable state
// Ownership: copied query ranks and in-place hit selection
// Failure: Unmatched apps return nullopt; allocation failures propagate to the caller
// License: GPL-3.0
#pragma once
#include "search.h"
#include "PinyinEngine.h"
#include <algorithm>

namespace coop::search_omni::launcher_detail {
template<class Fold=decltype(&lower),class Initials=decltype(&PinyinEngine::GetInitials),
         class Full=decltype(&PinyinEngine::GetFullPinyin)>
std::optional<int> appRank(View q,View name,int base,Fold fold=lower,
                           Initials initials=PinyinEngine::GetInitials,Full full=PinyinEngine::GetFullPinyin) {
    auto folded=fold(name);
    if(folded.find(q)==Str::npos) {
        // For ASCII display names both pinyin forms are identical to the folded name.
        if(std::none_of(name.begin(),name.end(),[](wchar_t c){return c>0x7f;})) return std::nullopt;
        if(initials(name).find(q)==Str::npos && full(name).find(q)==Str::npos) return std::nullopt;
    }
    if(folded.ends_with(L".exe")) folded.resize(folded.size()-4);
    return base+(folded==q?-4:folded.starts_with(q)?0:4);
}

// The retained hits become a heap for bookmark collection; their initial order is immaterial.
template<class Compare>
size_t partitionPage(Results& hits,size_t capacity,const Hit* after,Compare compare) {
    if(after) std::erase_if(hits,[&](const Hit& h){return !compare(*after,h);});
    const auto keep=std::min(capacity,hits.size());
    if(keep && keep<hits.size())
        std::nth_element(hits.begin(),hits.begin()+static_cast<ptrdiff_t>(keep),hits.end(),compare);
    return keep;
}
template<class Compare=decltype(&earlier)>
void selectPage(Results& hits,size_t capacity,const Hit* after,Compare compare=earlier) {
    const auto keep=partitionPage(hits,capacity,after,compare);
    hits.erase(hits.begin()+static_cast<ptrdiff_t>(keep),hits.end());
}

// Validate only registry apps in the selected page. If any are stale, pull the next
// best candidates from the untouched tail. Retain validate so the Engine checks again.
template<class Verify>
void selectVerifiedPage(Results& hits,size_t capacity,const Hit* after,Token token,Verify verify) {
    const auto keep=partitionPage(hits,capacity,after,earlier);
    size_t write{};
    auto retain=[&](size_t i){
        auto& hit=hits[i];
        if(hit.validate && !verify(hit)) return;
        if(write!=i) hits[write]=std::move(hit);
        ++write;
    };
    for(size_t i=0;i<keep && !token.cancelled();++i) retain(i);
    auto first=hits.begin()+static_cast<ptrdiff_t>(keep),last=hits.end();
    if(write<keep && first!=last && !token.cancelled()) {
        // A min-heap of the tail is needed only when a selected entry is invalid.
        auto later=[](const Hit& a,const Hit& b){return earlier(b,a);};
        std::make_heap(first,last,later);
        while(write<keep && first!=last && !token.cancelled()) {
            std::pop_heap(first,last,later);
            --last;
            retain(static_cast<size_t>(last-hits.begin()));
        }
    }
    hits.erase(hits.begin()+static_cast<ptrdiff_t>(write),hits.end());
}
}
