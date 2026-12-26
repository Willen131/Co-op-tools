// Purpose: Extract text from supported PDF command streams.
// Entry: pdf::extract.
// Thread: Search worker, cancellation via Token.
// Ownership: Borrow input and append to caller output.
// Scope: Internal to search_omni.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "search.h"
#include <algorithm>
#ifdef COOP_SEARCH_FLATE
#include <zlib.h>
#endif
namespace coop::search_omni::pdf {
using Bytes=std::string_view;
inline int hex(char c) {
    if(c>='0' && c<='9') return c-'0';
    c|=32;
    return c>='a' && c<='f'?10+c-'a':-1;
}
inline bool string(Bytes data,size_t& i,std::string& bytes) {
    bytes.clear();
    if(data[i++]=='<') {
        int high=-1;
        for(;i<data.size();++i) {
            if(data[i]=='>') {
                ++i;
                if(high>=0) bytes+=static_cast<char>(high*16);
                return true;
            }
            if(isspace(static_cast<unsigned char>(data[i]))) continue;
            auto digit=hex(data[i]);
            if(digit<0) return false;
            if(high<0) high=digit;
            else {bytes+=static_cast<char>(high*16+digit);high=-1;}
        }
        return false;
    }
    int depth=1;
    while(i<data.size()) {
        char c=data[i++];
        if(c=='(') ++depth;
        if(c==')' && --depth==0) return true;
        if(c=='\\' && i<data.size()) {
            c=data[i++];
            if(c=='\r' || c=='\n') {
                if(c=='\r' && i<data.size() && data[i]=='\n') ++i;
                continue;
            }
            auto pos="nrtbf"sv.find(c);
            if(pos!=Bytes::npos) c="\n\r\t\b\f"[pos];
            else if(c>='0' && c<='7') {
                int oct=c-'0';
                for(int n=1;n<3 && i<data.size() && data[i]>='0' && data[i]<='7';++n)
                    oct=oct*8+data[i++]-'0';
                c=static_cast<char>(oct);
            }
        }
        bytes+=c;
    }
    return false;
}
inline void append(Bytes bytes,Str& out) {
    if(bytes.starts_with("\xfe\xff") || bytes.starts_with("\xff\xfe")) {
        bool be=bytes.front()=='\xfe';
        for(size_t i=2;i+1<bytes.size();i+=2)
            out+=static_cast<wchar_t>((static_cast<unsigned char>(bytes[i+!be])<<8)|
                                      static_cast<unsigned char>(bytes[i+be]));
    } else if(!bytes.empty()) {
        int n=static_cast<int>(bytes.size());
        auto pos=out.size();
        out.resize(pos+n);
        int count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,bytes.data(),n,out.data()+pos,n);
        if(!count) count=MultiByteToWideChar(1252,0,bytes.data(),n,out.data()+pos,n);
        out.resize(pos+count);
    }
}
inline bool commands(Bytes stream,Str& out,Token token) {
    bool text=false;
    Str pending;
    std::string value;
    constexpr Bytes delim=" \t\n\r\f()[]<>/%";
    for(size_t i=0;i<stream.size();) {
        if(token.cancelled() || out.size()+pending.size()>4*1024*1024) return false;
        const auto c=stream[i];
        if(c=='%') {i=std::min(stream.size(),stream.find_first_of("\r\n",i));continue;}
        if(c=='<' && i+1<stream.size() && stream[i+1]=='<') {i+=2;continue;}
        if(c=='(' || c=='<') {
            if(!string(stream,i,value)) break;
            if(text) append(value,pending);
            continue;
        }
        if(delim.find(c)!=Bytes::npos) {++i;continue;}
        auto end=std::min(stream.size(),stream.find_first_of(delim,i));
        auto op=stream.substr(i,end-i);
        i=end;
        if(op=="BT" || op=="ET") {text=op=="BT";pending.clear();}
        else if(text && (op=="Tj" || op=="TJ" || op=="'" || op=="\"")) {
            out+=pending;
            out+=L'\n';
            pending.clear();
        }
    }
    return true;
}
inline bool extract(const std::vector<BYTE>& input,Str& out,Token token) {
    Bytes file(reinterpret_cast<const char*>(input.data()),input.size());
    if(!file.starts_with("%PDF-") || file.find("/Encrypt")!=Bytes::npos) return false;
    size_t budget=32*1024*1024;
    std::string expanded;
    for(size_t pos=0,streams=0;streams<4096 && budget && !token.cancelled();++streams) {
        auto tag=file.find("stream",pos);
        if(tag==Bytes::npos) break;
        auto dict=file.substr(pos,tag-pos);
        pos=tag+6;
        if(pos>=file.size() || (file[pos]!='\r' && file[pos]!='\n')) continue;
        if(file[pos]=='\r') ++pos;
        if(pos<file.size() && file[pos]=='\n') ++pos;
        auto end=file.find("endstream",pos);
        if(end==Bytes::npos) break;
        auto stream=file.substr(pos,end-pos);
        pos=end+9;
        if(auto start=dict.rfind("<<");start!=Bytes::npos) dict.remove_prefix(start);
        if(dict.find("/Image")!=Bytes::npos) continue;
        if(dict.find("/Filter")!=Bytes::npos) {
#ifdef COOP_SEARCH_FLATE
            if(dict.find("/FlateDecode")==Bytes::npos) continue;
            auto size=static_cast<uLongf>(std::min<size_t>(budget,8*1024*1024));
            expanded.resize(size);
            auto status=uncompress(reinterpret_cast<Bytef*>(expanded.data()),&size,
                reinterpret_cast<const Bytef*>(stream.data()),static_cast<uLong>(stream.size()));
            if(status!=Z_OK) {
                budget-=std::min<size_t>(size,budget);
                continue;
            }
            stream=Bytes(expanded.data(),size);
#else
            continue;
#endif
        }
        if(stream.size()>budget) break;
        budget-=stream.size();
        if(stream.find("BT")!=Bytes::npos && !commands(stream,out,token)) return false;
    }
    return !token.cancelled() && !out.empty() && out.size()<=4*1024*1024;
}
}
