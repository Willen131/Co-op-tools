// Purpose: Pure transformation regression suite
// Entry: checkClean
// Layer: L4 dev_inspector
// Thread: UI thread
// Ownership: Module scoped, no persistent data
// License: GPL-3.0
#pragma once
#include "../src/internal.h"
#include <cstdlib>
#include <cstdio>
#define CHECK(c)                                                                                                  \
    do {                                                                                                          \
        if (!(c)) {                                                                                               \
            std::fprintf(stderr, "FAIL %s:%d\n", __FILE__, __LINE__);                                             \
            std::abort();                                                                                         \
        }                                                                                                         \
    } while (false)
inline void checkClean() {
    using coop::dev_inspector::clean;
    CHECK(clean("utm", "https://a/?utm_x=1&a=b&%55TM_medium=t#p\nhttp://b?UTM_=2") ==
          "https://a/?a=b#p\nhttp://b");
    CHECK(clean("utm", "http://a/#?utm_a=1") == "http://a/#?utm_a=1");
    CHECK(clean("utm", "https://a/?%73PM=7&spm_id_from=2&fbcl%69d=t&gclid&dclid=x&msclkid=z&twclid=0"
                       "&igshid=123&mc_cid=a&mc_eid=z&yclid=0&_hsenc=x&_hsmi=z&mkt_tok=w&%75TM_x=a"
                       "&q=a%26b%3D&spm_id=keep&fbclid2=v&q=%f0%80#?utm_x=b") ==
          "https://a/?q=a%26b%3D&spm_id=keep&fbclid2=v&q=%f0%80#?utm_x=b");
    CHECK(clean("utm", "http://x?gclid=a&spm=3#keep https://y?gcli%ZZd=1") ==
          "http://x#keep https://y?gcli%ZZd=1");
    CHECK(clean("plain", "https://a/?utm_x=1") == "https://a/?utm_x=1");
    CHECK(clean("timestamp", "0") == "1970-01-01T00:00:00.000Z");
    CHECK(clean("timestamp", "1700000000123") == "2023-11-14T22:13:20.123Z");
    CHECK(clean("base64", "Zm9v") == "foo");
    CHECK(clean("encode", "f") == "Zg==");
    CHECK(clean("base64", *clean("encode", "纯净")) == "纯净");
    CHECK(!clean("base64", "Zh==") && !clean("base64", "AA==") && !clean("base64", "/w=="));
    CHECK(clean("json", R"({"a":1234567890123456789})") == "{\r\n  \"a\": 1234567890123456789\r\n}");
    CHECK(clean("json", R"([true,false,null,"a\"b",1.2e-5,{}])"));
    for (auto bad : {"[1,]", "[01]", "{}[]", "{\"x\":}", "truee", "\"\\q\"", "[+1]"})
        CHECK(!clean("json", bad));
    CHECK(!clean("json", std::string(66, '[') + std::string(66, ']')));
    CHECK(!clean("plain", std::string(1048577, 'x')));
    CHECK(clean("plain", std::string(1048576, 'x'))->size() == 1048576);
}
