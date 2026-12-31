// Purpose: Lossless FRN, attribute and filename storage for USN snapshots
// Entry: JournalPool::append, JournalPool::read
// Layer: L4 search
// Thread: Worker-Pool, guarded by the owning drive's lock
// Ownership: immutable records, caller-owned decode buffers
// License: GPL-3.0
#pragma once
#include "search.h"
#include <algorithm>
#include <array>
#include <cstring>

namespace coop::search_omni {
class JournalPool {
    // Three unsigned varints, then length in UTF-16 units and a 15-bit
    // backward byte distance to a standalone name. The high bit selects
    // UTF-16 instead of Latin-1 for the middle (or the entire name).
    std::vector<uint8_t> bytes;
    size_t units{}; // Keep the original pool limit in UTF-16 units, including length words.
    static constexpr unsigned wideBit=0x8000;
    static uint64_t number(const uint8_t*& p) noexcept {
        uint64_t value{};
        unsigned shift{};
        for(;;) {
            const auto part=*p++;
            value|=uint64_t(part&127)<<shift;
            if(part<128) return value;
            shift+=7;
        }
    }
    void put(uint64_t value) {
        while(value>=128) {
            bytes.push_back(static_cast<uint8_t>(value|128));
            value>>=7;
        }
        bytes.push_back(static_cast<uint8_t>(value));
    }
    static unsigned tag(const uint8_t* p) noexcept {
        return p[1]+(unsigned(p[2])<<8);
    }
    static void unpack(wchar_t* dst,const uint8_t* src,size_t count,unsigned flags) noexcept {
        if(flags&wideBit) std::memcpy(dst,src,count*sizeof(wchar_t));
        else for(size_t i=0;i<count;++i) dst[i]=src[i];
    }
public:
    static constexpr uint64_t missing=UINT64_MAX;
    struct Anchor { size_t start{}; View name; };
    struct Row {
        uint64_t id,parent;
        DWORD attributes;
        size_t length,used;
        wchar_t chars[255];
        View name() const & noexcept { return {chars,length}; }
        View name() const && =delete;
    };
    size_t size() const noexcept { return bytes.size(); }
    void trim() {
        const auto target=size()+size()/64;
        if(bytes.capacity()<=target) return;
        std::vector<uint8_t> dense;
        dense.reserve(target);
        dense.insert(dense.end(),bytes.begin(),bytes.end());
        bytes.swap(dense);
    }
    uint64_t id(uint64_t offset) const noexcept {
        auto p=bytes.data()+offset;
        return number(p);
    }
    void read(uint64_t offset,Row& row) const noexcept {
        auto p=bytes.data()+offset;
        row.id=number(p);
        row.parent=number(p);
        row.attributes=static_cast<DWORD>(number(p));
        row.length=*p;
        const auto flags=tag(p);
        const auto distance=flags&(wideBit-1);
        size_t prefix{},suffix{};
        if(distance) {
            const auto anchor=p-distance;
            const auto anchorFlags=tag(anchor);
            // Two short lengths share a byte. 0xff escapes to two
            // full bytes, including the 255-unit identical-name case.
            const auto lengths=p[3];
            if(lengths==255) {
                prefix=p[4];
                suffix=p[5];
                p+=2;
            } else {
                prefix=lengths>>4;
                suffix=lengths&15;
            }
            unpack(row.chars,anchor+3,prefix,anchorFlags);
            const auto skip=(*anchor-suffix)*((anchorFlags&wideBit)?2:1);
            unpack(row.chars+row.length-suffix,anchor+3+skip,suffix,anchorFlags);
            ++p;
        }
        p+=3;
        const auto middle=row.length-prefix-suffix;
        unpack(row.chars+prefix,p,middle,flags);
        row.used=static_cast<size_t>(p-(bytes.data()+offset))+middle*((flags&wideBit)?2:1);
    }
    Str get(uint64_t offset) const {
        Row row;
        read(offset,row);
        return Str(row.name());
    }
    // Deltas are standalone. Anchors remain readable after their owning
    // slot is deleted or reused, until the next whole-pool replacement.
    uint64_t append(uint64_t idValue,uint64_t parent,DWORD attributes,View name,Anchor* group=nullptr) {
        if(name.empty() || name.size()>255 || units+name.size()+1>=UINT32_MAX)
            throw std::length_error("journal name");
        units+=name.size()+1;
        const auto offset=size();
        put(idValue);
        put(parent);
        put(attributes);
        size_t prefix{},suffix{},distance{};
        if(group && group->name.empty()) {
            *group={size(),name};
        } else if(group && size()-group->start<wideBit) {
            const auto base=group->name;
            const auto limit=std::min(name.size(),base.size());
            while(prefix<limit && name[prefix]==base[prefix]) ++prefix;
            while(prefix+suffix<limit && name[name.size()-1-suffix]==base[base.size()-1-suffix]) ++suffix;
            if(prefix+suffix>1) distance=size()-group->start;
            else prefix=suffix=0;
        }
        const View middle=name.substr(prefix,name.size()-prefix-suffix);
        const bool wide=std::any_of(middle.begin(),middle.end(),[](wchar_t c){return c>255;});
        bytes.push_back(static_cast<uint8_t>(name.size()));
        bytes.push_back(static_cast<uint8_t>(distance));
        bytes.push_back(static_cast<uint8_t>((distance>>8)|(wide?128:0)));
        if(distance) {
            if(prefix<16 && suffix<16 && prefix+suffix<30) {
                bytes.push_back(static_cast<uint8_t>(prefix*16+suffix));
            } else {
                bytes.push_back(255);
                bytes.push_back(static_cast<uint8_t>(prefix));
                bytes.push_back(static_cast<uint8_t>(suffix));
            }
        }
        if(wide) {
            const auto start=size();
            bytes.resize(start+middle.size()*sizeof(wchar_t));
            std::memcpy(bytes.data()+start,middle.data(),middle.size()*sizeof(wchar_t));
        } else for(auto ch:middle) bytes.push_back(static_cast<uint8_t>(ch));
        return offset;
    }
};
}
