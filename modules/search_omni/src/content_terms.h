// Purpose: Prepare search terms for native and Rust content matching.
// Entry: ContentTerms, scan.
// Thread: Query worker, synchronous ABI calls.
// Ownership: Query retains term buffers across calls.
// Scope: Internal to search_omni.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "search.h"
#include <coop/RustContentKernel.h>
#include <algorithm>

namespace coop::search_omni {
// All byte buffers outlive the synchronous ABI calls for this query.
struct ContentTerms {
    struct Storage {
        std::vector<std::string> encoded;
        std::vector<CoopByteSlice> slices;
        void add(std::string value) {
            if(!value.empty() && std::find(encoded.begin(),encoded.end(),value)==encoded.end())
                encoded.push_back(std::move(value));
        }
        void encode(View word) {
            add(utf8(word));
            add(std::string(reinterpret_cast<const char*>(word.data()),word.size()*sizeof(wchar_t)));
            BOOL replaced{};
            std::string gbk(word.size()*2,'\0');
            const int n=WideCharToMultiByte(936,WC_NO_BEST_FIT_CHARS,word.data(),static_cast<int>(word.size()),
                gbk.data(),static_cast<int>(gbk.size()),nullptr,&replaced);
            if(n>0 && !replaced) {
                gbk.resize(n);
                add(std::move(gbk));
            }
        }
    };
    std::vector<Storage> storage;
    std::vector<CoopByteTermVariants> bytes;
    std::vector<CoopUtf16Slice> terms;
    bool sensitive;
    ContentTerms(const ContentTerms&)=delete;
    ContentTerms(const std::vector<Str>& words,bool cs):sensitive(cs) {
        if(words.size()>64) return;
        storage.resize(words.size());
        for(const auto& word:words) {
            auto& item=storage[terms.size()];
            item.encode(word);
            if(!cs) {
                item.encode(lower(word));
                Str upper=word;
                CharUpperBuffW(upper.data(),static_cast<DWORD>(upper.size()));
                item.encode(upper);
            }
            for(const auto& value:item.encoded)
                item.slices.push_back({reinterpret_cast<const uint8_t*>(value.data()),value.size()});
            const bool ascii=std::all_of(word.begin(),word.end(),[](auto c){return c<128;});
            const auto pat=item.slices.empty()?CoopByteSlice{}:item.slices.front();
            bytes.push_back({static_cast<uint8_t>(ascii),ascii?pat.ptr:nullptr,ascii?pat.len:0,
                             item.slices.data(),item.slices.size()});
            terms.push_back({reinterpret_cast<const uint16_t*>(word.data()),word.size()});
        }
    }
};
bool scan(Hit&,const ContentTerms&,Token);
}
