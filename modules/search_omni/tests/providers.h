// Purpose: Sandbox fixtures for full text and offline favicon queries
// Entry: providers
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: scoped handles and copied request data
// License: GPL-3.0
#pragma once
#include <winsqlite/winsqlite3.h>
#include <wincrypt.h>
inline void providers(Engine& e,Request r) {
    constexpr char encoded[]=
#include "document.inc"
    ;
    BYTE bytes[2048]{};
    DWORD size=sizeof(bytes);
    CHECK(CryptStringToBinaryA(encoded,0,CRYPT_STRING_BASE64,bytes,&size,nullptr,nullptr));
    std::ofstream("data/docs/valid.docx",std::ios::binary).write(reinterpret_cast<const char*>(bytes),size);
    std::ofstream("data/docs/bad.docx")<<"PK\x03\x04sandboxtoken";
    std::ofstream("data/docs/bad.pdf")<<"sandboxtoken";
    std::ofstream("data/docs/plain.pdf",std::ios::binary)
        <<"%PDF-1.4\n1 0 obj\n<<>>\nstream\nBT [(sand) -12 (box\\164oken)] TJ ET\nendstream\nendobj\n%%EOF";
    std::ofstream("data/docs/locked.pdf",std::ios::binary)
        <<"%PDF-1.4\n<< /Encrypt 1 0 R >>\nstream\nBT (sandboxtoken) Tj ET\nendstream";
#ifdef COOP_SEARCH_FLATE
    constexpr char compressed[]="\x78\x9c\x73\x0a\x51\x88\xd6\x28\x4e\xcc\x4b\xd1\x54\x30\x35\x50\xd0\x48\xca\xaf"
        "\x28\xc9\xcf\x4e\xcd\xd3\x8c\x55\x08\xf1\x52\x70\x0d\x01\x00\x92\x45\x09\x3d";
    std::ofstream("data/docs/flate.pdf",std::ios::binary)
        .write("%PDF-1.5\n",9)<<"<< /Filter /FlateDecode >>\nstream\n"
        <<std::string(compressed,sizeof(compressed)-1)<<"\nendstream\n%%EOF";
#endif
    constexpr wchar_t utf16[]=L"\ufefffirst\nMiXeD中文";
    std::ofstream("data/docs/utf16.txt",std::ios::binary)
        .write(reinterpret_cast<const char*>(utf16),sizeof(utf16)-2);
    std::ofstream("data/docs/notes.md")<<"title\nsecond sandboxtoken hit";
    std::ofstream("data/docs/gbk.txt",std::ios::binary)<<"\xd6\xd0\xce\xc4";
    std::ofstream("data/docs/.env.txt")<<"sandboxtoken";
    std::ofstream("data/docs/secrets.json")<<"sandboxtoken";
    fs::create_directories("data/docs/.ssh");
    std::ofstream("data/docs/.ssh/private.txt")<<"sandboxtoken";
    r.query=L"sandboxtoken"; r.op=L"content";
    auto result=e.run(r,{});
    CHECK(result.find("notes.md")!=std::string::npos && result.find("\"line\":2")!=std::string::npos);
    CHECK(result.find("valid.docx")!=std::string::npos);
    CHECK(result.find("bad.")==std::string::npos && result.find("private")==std::string::npos);
    CHECK(result.find("secrets.json")==std::string::npos && result.find(".env")==std::string::npos);
    CHECK(result.find("plain.pdf")!=result.npos && result.find("locked.pdf")==result.npos);
#ifdef COOP_SEARCH_FLATE
    CHECK(result.find("flate.pdf")!=result.npos);
#endif
    CHECK(result.find(R"("match_offset":7,"match_len":12)")!=result.npos);
    r.query=L"mixed中文";
    CHECK(e.run(r,{}).find("utf16.txt")!=result.npos);
    r.query=L"中文";
    CHECK(e.run(r,{}).find("gbk.txt")!=std::string::npos);
    r.op=L"launcher";r.query=L"=2*(3+4)^2";
    CHECK(e.run(r,{}).find("\"98\"")!=std::string::npos);
    r.query=L"1/0";
    CHECK(e.run(r,{}).find("calculation")==std::string::npos);
    r.query=L"devmgmt";
    CHECK(e.run(r,{}).find("devmgmt")!=std::string::npos);
    fs::create_directories("data/browser");
    std::ofstream("data/browser/Bookmarks")<<R"json({"roots":{"bar":{"children":[{"name":"Sandbox","url":"https://example.invalid/"},{"name":"Sandbox shell","url":"javascript:alert(0)"}]}}})json";
    sqlite3* db{};
    CHECK(sqlite3_open("data/browser/Favicons",&db)==SQLITE_OK);
    CHECK(sqlite3_exec(db,"DROP TABLE IF EXISTS icon_mapping;DROP TABLE IF EXISTS favicon_bitmaps;"
        "CREATE TABLE icon_mapping(page_url TEXT,icon_id INT);"
        "CREATE TABLE favicon_bitmaps(icon_id INT,width INT,image_data BLOB);"
        "INSERT INTO icon_mapping VALUES('https://example.invalid/',7);"
        "INSERT INTO favicon_bitmaps VALUES(7,1,x'89504E470D0A1A0A0000000D4948445200000001000000010804000000B51C0C020000000B4944415478DA6364F80F00010501012718E3660000000049454E44AE426082');",
        nullptr,nullptr,nullptr)==SQLITE_OK);
    CHECK(sqlite3_close(db)==SQLITE_OK);
    Results marks;
    bookmarks(extended(fs::absolute("data/browser").native()),L"sandbox",marks,20,{},false);
    CHECK(marks.size()==1 && marks.front().icon.starts_with(L"data:image/png;base64,iVBOR"));
}
