// Purpose: Search expression and pinyin matching (SearchExpression.cpp)
// Entry: SearchExpression / PinyinEngine
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: queries own patterns, file views borrowed
// Copyright (c) 2026 yuan278501381 & contributors. GPL-3.0. Adapted for Co-op Tools.
#include "SearchExpression.h"
#include "SearchPathPrefixCoalescer.h"
#include "PinyinEngine.h"
#include "SearchRequestLimits.h"
#include <array>
#include <coop/RustContentKernel.h>
#include <algorithm>
#include <cwctype>
#include <sstream>
namespace coop::search_omni {


namespace {

using coop::search_omni::detail::RawQueryToken;
using coop::search_omni::detail::coalesceUnquotedSpacePathTokens;
using coop::search_omni::detail::expandEnvStrings;
using coop::search_omni::detail::fastTowLower;
using coop::search_omni::detail::isDrivePathStart;
using coop::search_omni::detail::isUncPathStart;
using coop::search_omni::detail::normalizeFullwidthOperatorColon;
using coop::search_omni::detail::normalizePathSeparators;
using coop::search_omni::detail::startsWithAsciiOrExactNoCase;
using coop::search_omni::detail::stripOuterQuotes;
using coop::search_omni::detail::toLowerWide;
using coop::search_omni::detail::tokenizeRawQuery;

inline bool isCaselessWideChar(wchar_t ch) noexcept {
    if (ch >= 0x2000 && ch <= 0x9FFF) {
        return true;
    }
    if (ch < 0x80) {
        return !(ch >= L'a' && ch <= L'z') && !(ch >= L'A' && ch <= L'Z');
    }
    return false;
}

inline bool computeIsCaselessPattern(std::wstring_view pat) noexcept {
    if (pat.empty()) return false;
    for (wchar_t ch : pat) {
        if (!isCaselessWideChar(ch)) {
            return false;
        }
    }
    return true;
}

} // namespace

std::wstring SearchExpression::normalize(std::wstring_view text) {
    return toLowerWide(text);
}

bool SearchExpression::matchWildcard(std::wstring_view pattern, std::wstring_view text, bool caseSensitive) {
    size_t p = 0, t = 0;
    size_t starP = std::wstring_view::npos, starT = 0;
    while (t < text.size()) {
        const wchar_t cp = (p < pattern.size())
            ? (caseSensitive ? pattern[p] : fastTowLower(pattern[p]))
            : L'\0';
        const wchar_t ct = caseSensitive ? text[t] : fastTowLower(text[t]);
        if (p < pattern.size() && (pattern[p] == L'?' || cp == ct)) {
            p++;
            t++;
        } else if (p < pattern.size() && pattern[p] == L'*') {
            starP = p++;
            starT = t;
        } else if (starP != std::wstring_view::npos) {
            p = starP + 1;
            t = ++starT;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == L'*') p++;
    return p == pattern.size();
}

namespace {

constexpr uint64_t kOneDayFileTime = 864000000000ULL;

uint64_t localSystemTimeToFileTime(const SYSTEMTIME& localSt) noexcept {
    SYSTEMTIME utcSt{};
    FILETIME ft{};
    if (TzSpecificLocalTimeToSystemTime(nullptr, &localSt, &utcSt) &&
        SystemTimeToFileTime(&utcSt, &ft)) {
        ULARGE_INTEGER uli{};
        uli.LowPart = ft.dwLowDateTime;
        uli.HighPart = ft.dwHighDateTime;
        return uli.QuadPart;
    }
    FILETIME localFt{};
    if (SystemTimeToFileTime(&localSt, &localFt) &&
        LocalFileTimeToFileTime(&localFt, &ft)) {
        ULARGE_INTEGER uli{};
        uli.LowPart = ft.dwLowDateTime;
        uli.HighPart = ft.dwHighDateTime;
        return uli.QuadPart;
    }
    return 0;
}

WORD daysInMonth(WORD year, WORD month) noexcept {
    static constexpr WORD kDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) return 31;
    if (month == 2) {
        const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
        return leap ? 29 : 28;
    }
    return kDays[month - 1];
}

bool parseExplicitDateSpan(std::wstring_view text, uint64_t& outStartFt, uint64_t& outEndFt) noexcept {
    if (text.empty()) return false;

    std::vector<int> parts;
    parts.reserve(3);
    size_t start = 0;
    while (start < text.size()) {
        size_t sep = text.find_first_of(L"-/.", start);
        if (sep == std::wstring_view::npos) sep = text.size();
        std::wstring_view segment = text.substr(start, sep - start);
        if (segment.empty()) return false;
        int val = 0;
        for (wchar_t ch : segment) {
            if (ch < L'0' || ch > L'9') return false;
            val = val * 10 + static_cast<int>(ch - L'0');
            if (val > 9999) return false;
        }
        parts.push_back(val);
        if (parts.size() > 3) return false;
        start = sep + 1;
    }

    if (parts.empty()) return false;
    const int year = parts[0];
    if (year < 1970 || year > 2100) return false;

    SYSTEMTIME startSt{};
    SYSTEMTIME endSt{};
    startSt.wYear = static_cast<WORD>(year);
    endSt.wYear = static_cast<WORD>(year);
    endSt.wHour = 23;
    endSt.wMinute = 59;
    endSt.wSecond = 59;
    endSt.wMilliseconds = 999;

    if (parts.size() == 1) {
        startSt.wMonth = 1;
        startSt.wDay = 1;
        endSt.wMonth = 12;
        endSt.wDay = 31;
    } else if (parts.size() == 2) {
        const int month = parts[1];
        if (month < 1 || month > 12) return false;
        startSt.wMonth = static_cast<WORD>(month);
        startSt.wDay = 1;
        endSt.wMonth = static_cast<WORD>(month);
        endSt.wDay = daysInMonth(static_cast<WORD>(year), static_cast<WORD>(month));
    } else {
        const int month = parts[1];
        const int day = parts[2];
        if (month < 1 || month > 12) return false;
        const WORD maxDay = daysInMonth(static_cast<WORD>(year), static_cast<WORD>(month));
        if (day < 1 || day > static_cast<int>(maxDay)) return false;
        startSt.wMonth = static_cast<WORD>(month);
        startSt.wDay = static_cast<WORD>(day);
        endSt.wMonth = static_cast<WORD>(month);
        endSt.wDay = static_cast<WORD>(day);
    }

    outStartFt = localSystemTimeToFileTime(startSt);
    outEndFt = localSystemTimeToFileTime(endSt);
    return outStartFt > 0 && outEndFt >= outStartFt;
}

void parseDateFilterClause(std::wstring s, SearchClause& clause, SearchFilterType targetType) noexcept {
    clause.filterType = targetType;
    clause.hasValidDateRange = false;
    clause.dateMinFileTime = 0;
    clause.dateMaxFileTime = UINT64_MAX;
    if (s.empty()) return;

    std::wstring lower = SearchExpression::normalize(s);

    SYSTEMTIME nowLocal{};
    GetLocalTime(&nowLocal);
    SYSTEMTIME todayStartSt = nowLocal;
    todayStartSt.wHour = 0;
    todayStartSt.wMinute = 0;
    todayStartSt.wSecond = 0;
    todayStartSt.wMilliseconds = 0;
    const uint64_t todayStartFt = localSystemTimeToFileTime(todayStartSt);
    const uint64_t nowFt = localSystemTimeToFileTime(nowLocal);

    if (lower == L"today" || lower == L"今天") {
        clause.dateMinFileTime = todayStartFt;
        clause.dateMaxFileTime = todayStartFt + kOneDayFileTime - 1;
        clause.hasValidDateRange = true;
        return;
    }
    if (lower == L"yesterday" || lower == L"昨天") {
        clause.dateMinFileTime = (todayStartFt >= kOneDayFileTime) ? (todayStartFt - kOneDayFileTime) : 1;
        clause.dateMaxFileTime = (todayStartFt > 0) ? (todayStartFt - 1) : UINT64_MAX;
        clause.hasValidDateRange = true;
        return;
    }
    if (lower == L"thisweek" || lower == L"week" || lower == L"本周") {
        const uint64_t daysSinceMonday = (nowLocal.wDayOfWeek == 0) ? 6ULL : static_cast<uint64_t>(nowLocal.wDayOfWeek - 1);
        const uint64_t weekStartFt = (todayStartFt >= daysSinceMonday * kOneDayFileTime)
            ? (todayStartFt - daysSinceMonday * kOneDayFileTime)
            : 1;
        clause.dateMinFileTime = weekStartFt;
        clause.dateMaxFileTime = weekStartFt + 7ULL * kOneDayFileTime - 1;
        clause.hasValidDateRange = true;
        return;
    }
    if (lower == L"lastweek" || lower == L"上周") {
        const uint64_t daysSinceMonday = (nowLocal.wDayOfWeek == 0) ? 6ULL : static_cast<uint64_t>(nowLocal.wDayOfWeek - 1);
        const uint64_t thisWeekStart = (todayStartFt >= daysSinceMonday * kOneDayFileTime)
            ? (todayStartFt - daysSinceMonday * kOneDayFileTime)
            : 1;
        clause.dateMinFileTime = (thisWeekStart >= 7ULL * kOneDayFileTime)
            ? (thisWeekStart - 7ULL * kOneDayFileTime)
            : 1;
        clause.dateMaxFileTime = (thisWeekStart > 0) ? (thisWeekStart - 1) : UINT64_MAX;
        clause.hasValidDateRange = true;
        return;
    }
    if (lower == L"thismonth" || lower == L"month" || lower == L"本月") {
        SYSTEMTIME monthStart = todayStartSt;
        monthStart.wDay = 1;
        SYSTEMTIME monthEnd = todayStartSt;
        monthEnd.wDay = daysInMonth(nowLocal.wYear, nowLocal.wMonth);
        monthEnd.wHour = 23;
        monthEnd.wMinute = 59;
        monthEnd.wSecond = 59;
        monthEnd.wMilliseconds = 999;
        clause.dateMinFileTime = localSystemTimeToFileTime(monthStart);
        clause.dateMaxFileTime = localSystemTimeToFileTime(monthEnd);
        clause.hasValidDateRange = clause.dateMinFileTime > 0;
        return;
    }
    if (lower == L"lastmonth" || lower == L"上月") {
        WORD prevYear = nowLocal.wYear;
        WORD prevMonth = nowLocal.wMonth;
        if (prevMonth <= 1) {
            prevMonth = 12;
            prevYear = (prevYear > 1970) ? static_cast<WORD>(prevYear - 1) : prevYear;
        } else {
            prevMonth = static_cast<WORD>(prevMonth - 1);
        }
        SYSTEMTIME mStart = todayStartSt;
        mStart.wYear = prevYear;
        mStart.wMonth = prevMonth;
        mStart.wDay = 1;
        SYSTEMTIME mEnd = mStart;
        mEnd.wDay = daysInMonth(prevYear, prevMonth);
        mEnd.wHour = 23;
        mEnd.wMinute = 59;
        mEnd.wSecond = 59;
        mEnd.wMilliseconds = 999;
        clause.dateMinFileTime = localSystemTimeToFileTime(mStart);
        clause.dateMaxFileTime = localSystemTimeToFileTime(mEnd);
        clause.hasValidDateRange = clause.dateMinFileTime > 0;
        return;
    }
    if (lower == L"thisyear" || lower == L"year" || lower == L"今年") {
        SYSTEMTIME yearStart = todayStartSt;
        yearStart.wMonth = 1;
        yearStart.wDay = 1;
        SYSTEMTIME yearEnd = todayStartSt;
        yearEnd.wMonth = 12;
        yearEnd.wDay = 31;
        yearEnd.wHour = 23;
        yearEnd.wMinute = 59;
        yearEnd.wSecond = 59;
        yearEnd.wMilliseconds = 999;
        clause.dateMinFileTime = localSystemTimeToFileTime(yearStart);
        clause.dateMaxFileTime = localSystemTimeToFileTime(yearEnd);
        clause.hasValidDateRange = clause.dateMinFileTime > 0;
        return;
    }
    if (lower == L"lastyear" || lower == L"去年") {
        const WORD prevYear = (nowLocal.wYear > 1970) ? static_cast<WORD>(nowLocal.wYear - 1) : nowLocal.wYear;
        SYSTEMTIME yStart = todayStartSt;
        yStart.wYear = prevYear;
        yStart.wMonth = 1;
        yStart.wDay = 1;
        SYSTEMTIME yEnd = yStart;
        yEnd.wMonth = 12;
        yEnd.wDay = 31;
        yEnd.wHour = 23;
        yEnd.wMinute = 59;
        yEnd.wSecond = 59;
        yEnd.wMilliseconds = 999;
        clause.dateMinFileTime = localSystemTimeToFileTime(yStart);
        clause.dateMaxFileTime = localSystemTimeToFileTime(yEnd);
        clause.hasValidDateRange = clause.dateMinFileTime > 0;
        return;
    }
    if (lower == L"last7days" || lower == L"past7days" || lower == L"pastweek" || lower == L"7d" || lower == L"近7天") {
        clause.dateMinFileTime = (nowFt >= 7ULL * kOneDayFileTime) ? (nowFt - 7ULL * kOneDayFileTime) : 1;
        clause.dateMaxFileTime = UINT64_MAX;
        clause.hasValidDateRange = true;
        return;
    }
    if (lower == L"last30days" || lower == L"past30days" || lower == L"pastmonth" || lower == L"30d" || lower == L"近30天") {
        clause.dateMinFileTime = (nowFt >= 30ULL * kOneDayFileTime) ? (nowFt - 30ULL * kOneDayFileTime) : 1;
        clause.dateMaxFileTime = UINT64_MAX;
        clause.hasValidDateRange = true;
        return;
    }

    // Range syntax: dm:2026-09-01..2026-09-30 or dm:2026-09-01~2026-09-30
    size_t rangePos = lower.find(L"..");
    size_t rangeSepLen = 2;
    if (rangePos == std::wstring::npos) {
        rangePos = lower.find(L'~');
        rangeSepLen = 1;
    }
    if (rangePos != std::wstring::npos) {
        uint64_t start1 = 0, end1 = 0, start2 = 0, end2 = 0;
        const bool okLeft = parseExplicitDateSpan(std::wstring_view(lower).substr(0, rangePos), start1, end1);
        const bool okRight = parseExplicitDateSpan(std::wstring_view(lower).substr(rangePos + rangeSepLen), start2, end2);
        if (okLeft && okRight && end2 >= start1) {
            clause.dateMinFileTime = start1;
            clause.dateMaxFileTime = end2;
            clause.hasValidDateRange = true;
        }
        return;
    }

    SearchClause::SizeOp op = SearchClause::SizeOp::Equal;
    std::wstring_view rest(lower);
    if (rest.starts_with(L">=")) {
        op = SearchClause::SizeOp::GreaterEqual;
        rest.remove_prefix(2);
    } else if (rest.starts_with(L"<=")) {
        op = SearchClause::SizeOp::LessEqual;
        rest.remove_prefix(2);
    } else if (rest.starts_with(L">")) {
        op = SearchClause::SizeOp::Greater;
        rest.remove_prefix(1);
    } else if (rest.starts_with(L"<")) {
        op = SearchClause::SizeOp::Less;
        rest.remove_prefix(1);
    } else if (rest.starts_with(L"=")) {
        op = SearchClause::SizeOp::Equal;
        rest.remove_prefix(1);
    }

    uint64_t spanStart = 0, spanEnd = 0;
    if (!parseExplicitDateSpan(rest, spanStart, spanEnd)) {
        return;
    }

    clause.hasValidDateRange = true;
    switch (op) {
        case SearchClause::SizeOp::Equal:
            clause.dateMinFileTime = spanStart;
            clause.dateMaxFileTime = spanEnd;
            break;
        case SearchClause::SizeOp::Greater:
            clause.dateMinFileTime = spanEnd + 1;
            clause.dateMaxFileTime = UINT64_MAX;
            break;
        case SearchClause::SizeOp::GreaterEqual:
            clause.dateMinFileTime = spanStart;
            clause.dateMaxFileTime = UINT64_MAX;
            break;
        case SearchClause::SizeOp::Less:
            clause.dateMinFileTime = 1;
            clause.dateMaxFileTime = (spanStart > 0) ? (spanStart - 1) : 0;
            break;
        case SearchClause::SizeOp::LessEqual:
            clause.dateMinFileTime = 1;
            clause.dateMaxFileTime = spanEnd;
            break;
    }
}

void parseNumericComparisonClause(std::wstring s, SearchClause& clause, SearchFilterType targetType) noexcept {
    clause.filterType = targetType;
    clause.sizeOp = SearchClause::SizeOp::Equal;
    clause.sizeBytes = 0;
    clause.sizeMaxBytes = UINT64_MAX;
    auto parseU64 = [](std::wstring_view sv) noexcept -> uint64_t {
        uint64_t v = 0;
        for (wchar_t ch : sv) {
            if (ch < L'0' || ch > L'9') break;
            v = v * 10ULL + static_cast<uint64_t>(ch - L'0');
        }
        return v;
    };
    const size_t rangeDots = s.find(L"..");
    const size_t rangeDash = (rangeDots == std::wstring::npos && s.size() > 1 && s[0] != L'-')
        ? s.find(L'-', 1)
        : std::wstring::npos;
    if (rangeDots != std::wstring::npos || rangeDash != std::wstring::npos) {
        const size_t splitPos = (rangeDots != std::wstring::npos) ? rangeDots : rangeDash;
        const size_t sepLen = (rangeDots != std::wstring::npos) ? 2 : 1;
        clause.sizeOp = SearchClause::SizeOp::Range;
        clause.sizeBytes = parseU64(std::wstring_view(s).substr(0, splitPos));
        clause.sizeMaxBytes = parseU64(std::wstring_view(s).substr(splitPos + sepLen));
        if (clause.sizeMaxBytes < clause.sizeBytes) {
            std::swap(clause.sizeBytes, clause.sizeMaxBytes);
        }
        return;
    }
    std::wstring_view sv(s);
    if (sv.starts_with(L">=")) {
        clause.sizeOp = SearchClause::SizeOp::GreaterEqual;
        sv.remove_prefix(2);
    } else if (sv.starts_with(L"<=")) {
        clause.sizeOp = SearchClause::SizeOp::LessEqual;
        sv.remove_prefix(2);
    } else if (sv.starts_with(L">")) {
        clause.sizeOp = SearchClause::SizeOp::Greater;
        sv.remove_prefix(1);
    } else if (sv.starts_with(L"<")) {
        clause.sizeOp = SearchClause::SizeOp::Less;
        sv.remove_prefix(1);
    } else if (sv.starts_with(L"=")) {
        clause.sizeOp = SearchClause::SizeOp::Equal;
        sv.remove_prefix(1);
    }
    clause.sizeBytes = parseU64(sv);
}

inline bool evalNumericComparison(uint64_t actual, const SearchClause& clause) noexcept {
    switch (clause.sizeOp) {
        case SearchClause::SizeOp::Equal:        return actual == clause.sizeBytes;
        case SearchClause::SizeOp::Greater:      return actual > clause.sizeBytes;
        case SearchClause::SizeOp::GreaterEqual: return actual >= clause.sizeBytes;
        case SearchClause::SizeOp::Less:         return actual < clause.sizeBytes;
        case SearchClause::SizeOp::LessEqual:    return actual <= clause.sizeBytes;
        case SearchClause::SizeOp::Range:        return actual >= clause.sizeBytes && actual <= clause.sizeMaxBytes;
    }
    return false;
}

inline bool isWordBoundaryChar(wchar_t ch) noexcept {
    return (ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9');
}

bool matchWholeWordInName(std::wstring_view name, std::wstring_view needle, bool caseSensitive) noexcept {
    if (needle.empty() || needle.size() > name.size()) return false;
    const size_t maxStart = name.size() - needle.size();
    for (size_t i = 0; i <= maxStart; ++i) {
        const bool leftOk = (i == 0) || !isWordBoundaryChar(name[i - 1]);
        if (!leftOk) continue;
        const size_t endPos = i + needle.size();
        const bool rightOk = (endPos == name.size()) || !isWordBoundaryChar(name[endPos]);
        if (!rightOk) continue;
        bool eq = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            const wchar_t a = caseSensitive ? name[i + j] : fastTowLower(name[i + j]);
            const wchar_t b = caseSensitive ? needle[j] : fastTowLower(needle[j]);
            if (a != b) {
                eq = false;
                break;
            }
        }
        if (eq) return true;
    }
    return false;
}

bool matchStartsWithName(std::wstring_view name, std::wstring_view prefix, bool caseSensitive) noexcept {
    if (prefix.empty() || prefix.size() > name.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        const wchar_t a = caseSensitive ? name[i] : fastTowLower(name[i]);
        const wchar_t b = caseSensitive ? prefix[i] : fastTowLower(prefix[i]);
        if (a != b) return false;
    }
    return true;
}

bool matchEndsWithName(std::wstring_view name, std::wstring_view suffix, bool caseSensitive) noexcept {
    if (suffix.empty()) return false;
    auto checkTail = [&](std::wstring_view target) noexcept -> bool {
        if (suffix.size() > target.size()) return false;
        const size_t off = target.size() - suffix.size();
        for (size_t i = 0; i < suffix.size(); ++i) {
            const wchar_t a = caseSensitive ? target[off + i] : fastTowLower(target[off + i]);
            const wchar_t b = caseSensitive ? suffix[i] : fastTowLower(suffix[i]);
            if (a != b) return false;
        }
        return true;
    };
    if (checkTail(name)) return true;
    // 同时允许按不含扩展名的主干名匹配（如 endwith:_v2 命中 report_v2.pdf）
    const size_t dot = name.rfind(L'.');
    if (dot != std::wstring_view::npos && dot > 0) {
        return checkTail(name.substr(0, dot));
    }
    return false;
}

bool isDirectoryEmptyOnDisk(const std::wstring& dirPath) noexcept {
    if (dirPath.empty()) return false;
    std::wstring query = dirPath;
    if (query.back() != L'\\' && query.back() != L'/') {
        query.push_back(L'\\');
    }
    query.push_back(L'*');
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileExW(
        query.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (hFind == INVALID_HANDLE_VALUE) {
        return false;
    }
    bool empty = true;
    do {
        if (!(fd.cFileName[0] == L'.' &&
              (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0')))) {
            empty = false;
            break;
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return empty;
}

uint64_t computePathDepth(std::wstring_view fullPath) noexcept {
    uint64_t depth = 0;
    for (size_t i = 0; i < fullPath.size(); ++i) {
        if (fullPath[i] == L'\\' || fullPath[i] == L'/') {
            if (i + 1 < fullPath.size()) {
                ++depth;
            }
        }
    }
    return depth;
}

struct CategoryMacroSpec {
    std::wstring_view canonicalId;
    const std::wstring_view* aliases;
    size_t aliasCount;
    const std::wstring_view* extensions;
    size_t extensionCount;
};

constexpr std::wstring_view kDocMacroAliases[] = {L"doc:", L"docs:", L"document:", L"文档:"};
constexpr std::wstring_view kDocMacroExtensions[] = {
    L"doc", L"docx", L"docm", L"dot", L"dotx", L"dotm",
    L"xls", L"xlsx", L"xlsm", L"xlsb", L"xlt", L"xltx", L"xltm", L"xlam",
    L"ppt", L"pptx", L"pptm", L"pot", L"potx", L"potm", L"pps", L"ppsx", L"ppsm", L"sldx", L"sldm",
    L"pdf", L"txt", L"md", L"markdown", L"rtf", L"csv", L"tsv", L"wri",
    L"wps", L"wpt", L"et", L"ett", L"dps", L"dpt",
    L"ofd", L"xps", L"odt", L"ods", L"odp", L"ott", L"ots", L"otp", L"fodt", L"fods", L"fodp", L"wpd",
    L"vsd", L"vsdx", L"pub",
    L"pages", L"numbers", L"key",
    L"epub", L"mobi", L"azw", L"azw3", L"djvu", L"fb2", L"chm",
    L"mht", L"mhtml", L"eml", L"msg", L"one", L"xmind", L"mmap", L"opml",
    L"tex", L"bib", L"rst", L"adoc", L"org"
};

constexpr std::wstring_view kPicMacroAliases[] = {L"pic:", L"img:", L"image:", L"图片:"};
constexpr std::wstring_view kPicMacroExtensions[] = {
    L"jpg", L"jpeg", L"png", L"webp", L"gif", L"bmp", L"svg", L"ico", L"tif", L"tiff",
    L"avif", L"heic", L"heif", L"jxl",
    L"raw", L"dng", L"cr2", L"cr3", L"nef", L"arw", L"orf", L"rw2", L"raf",
    L"psd", L"psb", L"ai", L"eps", L"cdr", L"xcf", L"sketch", L"fig",
    L"tga", L"dds", L"exr", L"hdr", L"cur"
};

constexpr std::wstring_view kVideoMacroAliases[] = {L"video:", L"vid:", L"视频:"};
constexpr std::wstring_view kVideoMacroExtensions[] = {
    L"mp4", L"mkv", L"avi", L"mov", L"wmv", L"flv", L"webm", L"m4v",
    L"mpg", L"mpeg", L"m2ts", L"rm", L"rmvb", L"3gp", L"vob",
    L"asf", L"f4v", L"ogv", L"mp2", L"divx"
};

constexpr std::wstring_view kAudioMacroAliases[] = {L"audio:", L"音频:"};
constexpr std::wstring_view kAudioMacroExtensions[] = {
    L"mp3", L"wav", L"flac", L"aac", L"m4a", L"ogg", L"opus", L"wma",
    L"ape", L"alac", L"aiff", L"aif", L"amr", L"mid", L"midi", L"wv",
    L"dsf", L"dff", L"mka", L"ac3", L"m4b"
};

constexpr std::wstring_view kArchiveMacroAliases[] = {L"archive:", L"zip:", L"压缩包:"};
constexpr std::wstring_view kArchiveMacroExtensions[] = {
    L"zip", L"rar", L"7z", L"tar", L"gz", L"tgz", L"bz2", L"xz", L"zst", L"lz4",
    L"cab", L"iso", L"img", L"dmg", L"wim", L"esd",
    L"jar", L"war", L"ear", L"apk", L"ipa", L"crx", L"xpi", L"deb"
};

constexpr std::wstring_view kCodeMacroAliases[] = {L"code:", L"代码:"};
constexpr std::wstring_view kCodeMacroExtensions[] = {
    L"cpp", L"c", L"h", L"hpp", L"hxx", L"cc", L"cxx", L"inl", L"cs",
    L"rs", L"go", L"zig", L"v", L"nim", L"odin", L"d",
    L"java", L"kt", L"kts", L"scala", L"groovy", L"dart", L"swift", L"m", L"mm",
    L"ts", L"tsx", L"mts", L"cts", L"js", L"jsx", L"mjs", L"cjs",
    L"vue", L"svelte", L"astro", L"html", L"htm", L"css", L"scss", L"sass", L"less",
    L"py", L"pyw", L"pyi", L"rb", L"php", L"pl", L"pm", L"lua",
    L"sh", L"bash", L"zsh", L"ps1", L"psm1", L"psd1", L"bat", L"cmd", L"vbs", L"ahk", L"au3",
    L"sql", L"prc", L"fnc", L"trg", L"pks", L"pkb", L"pls", L"ch", L"pld", L"abap",
    L"asm", L"s", L"glsl", L"hlsl", L"wgsl",
    L"json", L"jsonc", L"json5", L"yaml", L"yml", L"toml", L"xml", L"xaml",
    L"ini", L"cfg", L"conf", L"proto", L"graphql", L"gql", L"cmake", L"gradle", L"diff", L"patch"
};

constexpr std::wstring_view kShortcutMacroAliases[] = {L"lnk:", L"shortcut:", L"shortcuts:", L"快捷方式:"};
constexpr std::wstring_view kShortcutMacroExtensions[] = {
    L"lnk", L"url", L"appref-ms", L"desklink"
};

constexpr CategoryMacroSpec kCategoryMacros[] = {
    {L"doc", kDocMacroAliases, std::size(kDocMacroAliases), kDocMacroExtensions, std::size(kDocMacroExtensions)},
    {L"image", kPicMacroAliases, std::size(kPicMacroAliases), kPicMacroExtensions, std::size(kPicMacroExtensions)},
    {L"video", kVideoMacroAliases, std::size(kVideoMacroAliases), kVideoMacroExtensions, std::size(kVideoMacroExtensions)},
    {L"audio", kAudioMacroAliases, std::size(kAudioMacroAliases), kAudioMacroExtensions, std::size(kAudioMacroExtensions)},
    {L"archive", kArchiveMacroAliases, std::size(kArchiveMacroAliases), kArchiveMacroExtensions, std::size(kArchiveMacroExtensions)},
    {L"code", kCodeMacroAliases, std::size(kCodeMacroAliases), kCodeMacroExtensions, std::size(kCodeMacroExtensions)},
    {L"shortcut", kShortcutMacroAliases, std::size(kShortcutMacroAliases), kShortcutMacroExtensions, std::size(kShortcutMacroExtensions)},
};

const CategoryMacroSpec* matchCategoryMacroToken(std::wstring_view token, size_t& outPrefixLen) noexcept {
    for (const auto& spec : kCategoryMacros) {
        for (size_t i = 0; i < spec.aliasCount; ++i) {
            const std::wstring_view alias = spec.aliases[i];
            if (startsWithAsciiOrExactNoCase(token, alias)) {
                outPrefixLen = alias.size();
                return &spec;
            }
        }
    }
    return nullptr;
}

void populateClausePinyinPattern(SearchClause& clause) {
    clause.pinyinPattern.clear();
    clause.pinyinPattern.reserve(clause.pattern.size());
    clause.isAsciiOnly = !clause.pattern.empty();
    bool hasAlpha = false;
    for (wchar_t ch : clause.pattern) {
        if (ch >= L'a' && ch <= L'z') {
            hasAlpha = true;
            clause.pinyinPattern.push_back(ch);
        } else if (ch == L'\'') {
            // 忽略拼音音节分隔符 (如 tong'xi -> tongxi)，保留连字符 '-' 以避免 e-mail / xykj-cg 失真
            continue;
        } else if (ch == L'*' || ch == L'?' || ch == L'.' || ch == L'_' || ch == L'-' ||
                   (ch >= L'0' && ch <= L'9')) {
            clause.pinyinPattern.push_back(ch);
        } else {
            clause.isAsciiOnly = false;
        }
    }
    if (!hasAlpha || clause.pinyinPattern.empty()) {
        clause.isAsciiOnly = false;
    }
}

SearchClause parseSingleToken(const RawQueryToken& rawTok, const SearchParseOptions& options) {
    SearchClause clause;
    std::wstring token = rawTok.text;
    if (token.empty()) return clause;

    if (rawTok.quotedLiteral) {
        if (isDrivePathStart(token) || isUncPathStart(token)) {
            clause.filterType = SearchFilterType::Path;
            token = normalizePathSeparators(token);
            clause.rawPattern = token;
            clause.pattern = SearchExpression::normalize(token);
            clause.hasWildcard = clause.pattern.find(L'*') != std::wstring::npos ||
                                 clause.pattern.find(L'?') != std::wstring::npos;
            populateClausePinyinPattern(clause);
            return clause;
        }
        if (token.find(L'/') != std::wstring::npos || token.find(L'\\') != std::wstring::npos) {
            token = normalizePathSeparators(token);
        }
        clause.rawPattern = token;
        clause.pattern = SearchExpression::normalize(token);
        clause.hasWildcard = clause.pattern.find(L'*') != std::wstring::npos ||
                             clause.pattern.find(L'?') != std::wstring::npos;
        populateClausePinyinPattern(clause);
        return clause;
    }

    if (!rawTok.quotedLiteral) {
        normalizeFullwidthOperatorColon(token);
    }

    if (token.front() == L'!' && token.size() > 1) {
        clause.isNegated = true;
        token.erase(0, 1);
        if (token.size() >= 2 && token.front() == L'"' && token.back() == L'"') {
            stripOuterQuotes(token);
            token = normalizePathSeparators(token);
            clause.rawPattern = token;
            clause.pattern = SearchExpression::normalize(token);
            clause.hasWildcard = clause.pattern.find(L'*') != std::wstring::npos ||
                                 clause.pattern.find(L'?') != std::wstring::npos;
            populateClausePinyinPattern(clause);
            return clause;
        }
    }

    auto startsWithNoCase = [](const std::wstring& str, const std::wstring& prefix) -> bool {
        if (str.size() < prefix.size()) return false;
        for (size_t i = 0; i < prefix.size(); ++i) {
            if (std::towlower(str[i]) != std::towlower(prefix[i])) return false;
        }
        return true;
    };

    if (token.size() >= 2 && std::iswalpha(token[0]) && token[1] == L':') {
        if (token.size() == 2) {
            clause.filterType = SearchFilterType::Drive;
            clause.driveLetter = static_cast<wchar_t>(std::towupper(token[0]));
            return clause;
        } else if (token[2] == L'\\' || token[2] == L'/') {
            clause.filterType = SearchFilterType::Path;
            stripOuterQuotes(token);
            token = normalizePathSeparators(token);
            clause.rawPattern = token;
            clause.pattern = SearchExpression::normalize(token);
            clause.hasWildcard = clause.pattern.find(L'*') != std::wstring::npos || clause.pattern.find(L'?') != std::wstring::npos;
            return clause;
        }
    }

    if (isUncPathStart(token)) {
        clause.filterType = SearchFilterType::Path;
        stripOuterQuotes(token);
        token = normalizePathSeparators(token);
        clause.rawPattern = token;
        clause.pattern = SearchExpression::normalize(token);
        clause.hasWildcard = clause.pattern.find(L'*') != std::wstring::npos || clause.pattern.find(L'?') != std::wstring::npos;
        return clause;
    }

    if (startsWithNoCase(token, L"file:") || startsWithNoCase(token, L"文件:")) {
        clause.filterType = SearchFilterType::FileOnly;
        token = token.substr(startsWithNoCase(token, L"file:") ? 5 : 3);
        stripOuterQuotes(token);
    } else if (startsWithNoCase(token, L"folder:") || startsWithNoCase(token, L"dir:") ||
               startsWithNoCase(token, L"文件夹:") || startsWithNoCase(token, L"目录:")) {
        clause.filterType = SearchFilterType::FolderOnly;
        if (startsWithNoCase(token, L"folder:")) token = token.substr(7);
        else if (startsWithNoCase(token, L"dir:")) token = token.substr(4);
        else if (startsWithNoCase(token, L"文件夹:")) token = token.substr(4);
        else token = token.substr(3);
        stripOuterQuotes(token);
    } else if (startsWithNoCase(token, L"ext:") || startsWithNoCase(token, L"后缀:")) {
        clause.filterType = SearchFilterType::Extension;
        std::wstring exts = token.substr(startsWithNoCase(token, L"ext:") ? 4 : 3);
        stripOuterQuotes(exts);
        size_t start = 0;
        while (start < exts.size()) {
            size_t end = exts.find_first_of(L";,|", start);
            if (end == std::wstring::npos) end = exts.size();
            std::wstring ext = SearchExpression::normalize(exts.substr(start, end - start));
            if (!ext.empty()) {
                if (ext.front() == L'.') ext.erase(0, 1);
                if (!ext.empty()) clause.extList.push_back(std::move(ext));
            }
            start = end + 1;
        }
        return clause;
    } else if (size_t macroPrefixLen = 0; const CategoryMacroSpec* macroSpec = matchCategoryMacroToken(token, macroPrefixLen)) {
        clause.filterType = SearchFilterType::Extension;
        clause.extList.reserve(macroSpec->extensionCount);
        for (size_t mi = 0; mi < macroSpec->extensionCount; ++mi) {
            clause.extList.emplace_back(macroSpec->extensions[mi]);
        }
        return clause;
    } else if (startsWithNoCase(token, L"path:") || startsWithNoCase(token, L"路径:")) {
        clause.filterType = SearchFilterType::Path;
        token = token.substr(startsWithNoCase(token, L"path:") ? 5 : 3);
        stripOuterQuotes(token);
    } else if (startsWithNoCase(token, L"parent:") || startsWithNoCase(token, L"p:")) {
        clause.filterType = SearchFilterType::Parent;
        std::wstring sub = token.substr((token[0] == L'p' || token[0] == L'P') && token[1] == L':' ? 2 : 7);
        stripOuterQuotes(sub);
        token = normalizePathSeparators(sub);
        while (!token.empty() && token.back() == L'\\') {
            token.pop_back();
        }
        if (token.size() == 2 && std::iswalpha(token[0]) && token[1] == L':') {
            clause.parentDriveRootOnly = true;
        }
    } else if (startsWithNoCase(token, L"regex:") || startsWithNoCase(token, L"r:")) {
        clause.filterType = SearchFilterType::Regex;
        token = token.substr((token[0] == L'r' || token[0] == L'R') && token[1] == L':' ? 2 : 6);
        stripOuterQuotes(token);
        if (token.size() > coop::search_omni::search_limits::MaxRegexCharacters) {
            clause.rawPattern = token;
            clause.linearRegex.reset();
            clause.regexInvalid = true;
            return clause;
        }
        // Primary (`HIGH-14`): compile into Rust linear-time O(N) Thompson NFA engine
        // (`coop_rs_regex_compile`), immune to catastrophic backtracking ReDoS and stack overflow.
        uint32_t compileStatus = 0;
        if (!token.empty()) {
            CoopRegexHandle* rawHandle = coop_rs_regex_compile(
                reinterpret_cast<const uint16_t*>(token.data()),
                token.size(),
                options.caseSensitive ? 1u : 0u,
                &compileStatus);
            if (rawHandle != nullptr) {
                clause.linearRegex = std::shared_ptr<CoopRegexHandle>(
                    rawHandle,
                    [](CoopRegexHandle* h) noexcept {
                        if (h != nullptr) {
                            coop_rs_regex_free(h);
                        }
                    });
            }
        }
        clause.regexInvalid = !clause.linearRegex;
        clause.rawPattern = token;
        return clause;
    } else if (startsWithNoCase(token, L"exact:") || startsWithNoCase(token, L"wfn:") ||
               startsWithNoCase(token, L"wholefilename:")) {
        clause.filterType = SearchFilterType::Exact;
        const size_t colonPos = token.find(L':');
        token = (colonPos != std::wstring::npos) ? token.substr(colonPos + 1) : std::wstring();
        stripOuterQuotes(token);
    } else if (startsWithNoCase(token, L"ww:") || startsWithNoCase(token, L"wholeword:")) {
        clause.filterType = SearchFilterType::WholeWord;
        const size_t colonPos = token.find(L':');
        token = (colonPos != std::wstring::npos) ? token.substr(colonPos + 1) : std::wstring();
        stripOuterQuotes(token);
    } else if (startsWithNoCase(token, L"startwith:")) {
        clause.filterType = SearchFilterType::StartsWith;
        token = token.substr(10);
        stripOuterQuotes(token);
    } else if (startsWithNoCase(token, L"endwith:")) {
        clause.filterType = SearchFilterType::EndsWith;
        token = token.substr(8);
        stripOuterQuotes(token);
    } else if (startsWithNoCase(token, L"empty:")) {
        clause.filterType = SearchFilterType::Empty;
        token = token.substr(6);
        stripOuterQuotes(token);
        return clause;
    } else if (startsWithNoCase(token, L"len:")) {
        std::wstring spec = token.substr(4);
        stripOuterQuotes(spec);
        parseNumericComparisonClause(std::move(spec), clause, SearchFilterType::NameLength);
        return clause;
    } else if (startsWithNoCase(token, L"depth:") || startsWithNoCase(token, L"parents:")) {
        const size_t colonPos = token.find(L':');
        std::wstring spec = (colonPos != std::wstring::npos) ? token.substr(colonPos + 1) : std::wstring();
        stripOuterQuotes(spec);
        parseNumericComparisonClause(std::move(spec), clause, SearchFilterType::PathDepth);
        return clause;
    } else if (startsWithNoCase(token, L"content:") || startsWithNoCase(token, L"内容:") ||
               startsWithNoCase(token, L"文档内容:") ||
               (startsWithNoCase(token, L"c:") && token.size() > 2 && token[2] != L'\\' && token[2] != L'/')) {
        clause.filterType = SearchFilterType::Content;
        if (startsWithNoCase(token, L"content:")) token = token.substr(8);
        else if (startsWithNoCase(token, L"文档内容:")) token = token.substr(5);
        else if (startsWithNoCase(token, L"内容:")) token = token.substr(3);
        else token = token.substr(2);
        stripOuterQuotes(token);
        clause.rawPattern = token;
        clause.pattern = SearchExpression::normalize(token);
        clause.hasWildcard = clause.pattern.find(L'*') != std::wstring::npos || clause.pattern.find(L'?') != std::wstring::npos;
        return clause;
    } else if (startsWithNoCase(token, L"case:") || startsWithNoCase(token, L"cs:")) {
        clause.filterType = SearchFilterType::CaseSensitive;
        std::wstring sub = token.substr((token[0] == L'c' || token[0] == L'C') && (token[1] == L's' || token[1] == L'S') ? 3 : 5);
        stripOuterQuotes(sub);
        token = normalizePathSeparators(sub);
        clause.rawPattern = token;
        clause.pattern = SearchExpression::normalize(token);
        clause.hasWildcard = token.find(L'*') != std::wstring::npos || token.find(L'?') != std::wstring::npos;
        return clause;
    } else if (startsWithNoCase(token, L"pinyin:") || startsWithNoCase(token, L"py:")) {
        clause.filterType = SearchFilterType::PinyinOnly;
        token = token.substr((token[0] == L'p' || token[0] == L'P') && (token[1] == L'y' || token[1] == L'Y') ? 3 : 7);
        stripOuterQuotes(token);
    } else if (startsWithNoCase(token, L"nopy:")) {
        clause.filterType = SearchFilterType::NoPinyin;
        token = token.substr(5);
        stripOuterQuotes(token);
    } else if (startsWithNoCase(token, L"dm:") || startsWithNoCase(token, L"datemodified:") ||
               startsWithNoCase(token, L"date:") || startsWithNoCase(token, L"modified:") ||
               startsWithNoCase(token, L"日期:") || startsWithNoCase(token, L"修改日期:")) {
        const size_t colonPos = token.find(L':');
        std::wstring spec = (colonPos != std::wstring::npos) ? token.substr(colonPos + 1) : std::wstring();
        stripOuterQuotes(spec);
        parseDateFilterClause(std::move(spec), clause, SearchFilterType::DateModified);
        return clause;
    } else if (startsWithNoCase(token, L"dc:") || startsWithNoCase(token, L"datecreated:") ||
               startsWithNoCase(token, L"创建日期:")) {
        const size_t colonPos = token.find(L':');
        std::wstring spec = (colonPos != std::wstring::npos) ? token.substr(colonPos + 1) : std::wstring();
        stripOuterQuotes(spec);
        parseDateFilterClause(std::move(spec), clause, SearchFilterType::DateCreated);
        return clause;
    } else if (startsWithNoCase(token, L"size:") || startsWithNoCase(token, L"大小:")) {
        clause.filterType = SearchFilterType::Size;
        const size_t colonPos = token.find(L':');
        std::wstring s = (colonPos != std::wstring::npos) ? token.substr(colonPos + 1) : std::wstring();
        stripOuterQuotes(s);
        const auto parseSizeValue = [](const std::wstring& expr) -> uint64_t {
            std::wstring clean = SearchExpression::normalize(expr);
            if (clean == L"empty" || clean == L"0") return 0ULL;
            if (clean == L"tiny") return 10ULL * 1024ULL;
            if (clean == L"small") return 100ULL * 1024ULL;
            if (clean == L"medium") return 1024ULL * 1024ULL;
            if (clean == L"large") return 16ULL * 1024ULL * 1024ULL;
            if (clean == L"huge" || clean == L"gigantic") return 128ULL * 1024ULL * 1024ULL;
            double num = 0.0;
            size_t idx = 0;
            try {
                num = std::stod(clean, &idx);
            } catch (...) {
                num = 0.0;
            }
            std::wstring unit = SearchExpression::normalize(clean.substr(idx));
            uint64_t multiplier = 1ULL;
            if (unit == L"kb" || unit == L"k") {
                multiplier = 1024ULL;
            } else if (unit == L"mb" || unit == L"m") {
                multiplier = 1024ULL * 1024ULL;
            } else if (unit == L"gb" || unit == L"g") {
                multiplier = 1024ULL * 1024ULL * 1024ULL;
            } else if (unit == L"tb" || unit == L"t") {
                multiplier = 1024ULL * 1024ULL * 1024ULL * 1024ULL;
            }
            return static_cast<uint64_t>(num * static_cast<double>(multiplier));
        };

        const size_t rangeDots = s.find(L"..");
        const size_t rangeDash = (rangeDots == std::wstring::npos && s.size() > 2 && s[0] != L'-')
            ? s.find(L'-', 1)
            : std::wstring::npos;
        if (rangeDots != std::wstring::npos || rangeDash != std::wstring::npos) {
            const size_t splitPos = (rangeDots != std::wstring::npos) ? rangeDots : rangeDash;
            const size_t sepLen = (rangeDots != std::wstring::npos) ? 2 : 1;
            clause.sizeOp = SearchClause::SizeOp::Range;
            clause.sizeBytes = parseSizeValue(s.substr(0, splitPos));
            clause.sizeMaxBytes = parseSizeValue(s.substr(splitPos + sepLen));
            if (clause.sizeMaxBytes < clause.sizeBytes) {
                std::swap(clause.sizeBytes, clause.sizeMaxBytes);
            }
            return clause;
        }

        if (s.starts_with(L">=")) {
            clause.sizeOp = SearchClause::SizeOp::GreaterEqual;
            s = s.substr(2);
        } else if (s.starts_with(L"<=")) {
            clause.sizeOp = SearchClause::SizeOp::LessEqual;
            s = s.substr(2);
        } else if (s.starts_with(L">")) {
            clause.sizeOp = SearchClause::SizeOp::Greater;
            s = s.substr(1);
        } else if (s.starts_with(L"<")) {
            clause.sizeOp = SearchClause::SizeOp::Less;
            s = s.substr(1);
        } else if (s.starts_with(L"=")) {
            clause.sizeOp = SearchClause::SizeOp::Equal;
            s = s.substr(1);
        } else {
            const std::wstring cleanPreset = SearchExpression::normalize(s);
            if (cleanPreset == L"empty") {
                clause.sizeOp = SearchClause::SizeOp::Equal;
                clause.sizeBytes = 0ULL;
                return clause;
            }
            if (cleanPreset == L"tiny") {
                clause.sizeOp = SearchClause::SizeOp::Range;
                clause.sizeBytes = 1ULL;
                clause.sizeMaxBytes = 10ULL * 1024ULL;
                return clause;
            }
            if (cleanPreset == L"small") {
                clause.sizeOp = SearchClause::SizeOp::Range;
                clause.sizeBytes = 10ULL * 1024ULL;
                clause.sizeMaxBytes = 100ULL * 1024ULL;
                return clause;
            }
            if (cleanPreset == L"medium") {
                clause.sizeOp = SearchClause::SizeOp::Range;
                clause.sizeBytes = 100ULL * 1024ULL;
                clause.sizeMaxBytes = 16ULL * 1024ULL * 1024ULL;
                return clause;
            }
            if (cleanPreset == L"large") {
                clause.sizeOp = SearchClause::SizeOp::Range;
                clause.sizeBytes = 16ULL * 1024ULL * 1024ULL;
                clause.sizeMaxBytes = 128ULL * 1024ULL * 1024ULL;
                return clause;
            }
            if (cleanPreset == L"huge" || cleanPreset == L"gigantic") {
                clause.sizeOp = SearchClause::SizeOp::GreaterEqual;
                clause.sizeBytes = 128ULL * 1024ULL * 1024ULL;
                return clause;
            }
            clause.sizeOp = SearchClause::SizeOp::Equal;
        }

        clause.sizeBytes = parseSizeValue(s);
        return clause;
    }

    stripOuterQuotes(token);
    token = normalizePathSeparators(token);
    clause.rawPattern = token;
    clause.pattern = SearchExpression::normalize(token);
    clause.hasWildcard = clause.pattern.find(L'*') != std::wstring::npos || clause.pattern.find(L'?') != std::wstring::npos;
    populateClausePinyinPattern(clause);
    return clause;
}

bool groupRequiresDiskStat(const SearchOrGroup& group) noexcept {
    for (const auto& clause : group.clauses) {
        if (clause.filterType == SearchFilterType::Size ||
            clause.filterType == SearchFilterType::DateModified ||
            clause.filterType == SearchFilterType::DateCreated ||
            clause.filterType == SearchFilterType::Empty) {
            return true;
        }
    }
    return false;
}

bool isPureSuffixWildcardPattern(std::wstring_view pat) noexcept {
    if (pat.size() < 3 || pat[0] != L'*' || pat[1] != L'.') {
        return false;
    }
    for (size_t i = 2; i < pat.size(); ++i) {
        const wchar_t c = pat[i];
        if (c == L'*' || c == L'?' || c == L'\\' || c == L'/' || c == L':') {
            return false;
        }
    }
    return true;
}

bool isPositivePureExtensionClause(const SearchClause& clause) noexcept {
    if (clause.isNegated) return false;
    if (clause.filterType == SearchFilterType::Extension) {
        return !clause.extList.empty();
    }
    if (clause.filterType == SearchFilterType::None ||
        clause.filterType == SearchFilterType::FileOnly ||
        clause.filterType == SearchFilterType::CaseSensitive ||
        clause.filterType == SearchFilterType::NoPinyin) {
        return isPureSuffixWildcardPattern(clause.rawPattern);
    }
    return false;
}

bool isClauseSeparableForDir(const SearchClause& clause) noexcept {
    if (!clause.matchFullPath || clause.pattern.empty() || clause.hasWildcard || clause.hasPathSeparator) {
        return false;
    }
    if (clause.rawPattern.find(L':') != std::wstring::npos) {
        return false;
    }
    switch (clause.filterType) {
        case SearchFilterType::Path:
        case SearchFilterType::None:
        case SearchFilterType::NoPinyin:
        case SearchFilterType::CaseSensitive:
        case SearchFilterType::FileOnly:
        case SearchFilterType::FolderOnly:
            return true;
        default:
            return false;
    }
}

bool isClauseRecordLocalOnly(const SearchClause& clause) noexcept {
    switch (clause.filterType) {
        case SearchFilterType::Extension:
        case SearchFilterType::Drive:
        case SearchFilterType::Exact:
        case SearchFilterType::WholeWord:
        case SearchFilterType::StartsWith:
        case SearchFilterType::EndsWith:
        case SearchFilterType::NameLength:
        case SearchFilterType::Content:
            return true;
        case SearchFilterType::PinyinOnly:
            return !clause.matchFullPath && !clause.hasPathSeparator;
        case SearchFilterType::FileOnly:
        case SearchFilterType::FolderOnly:
            return clause.pattern.empty() || !clause.matchFullPath || isPureSuffixWildcardPattern(clause.rawPattern);
        case SearchFilterType::None:
        case SearchFilterType::NoPinyin:
        case SearchFilterType::CaseSensitive:
            return !clause.matchFullPath || isPureSuffixWildcardPattern(clause.rawPattern);
        case SearchFilterType::Regex:
            return !clause.matchFullPath;
        default:
            return false;
    }
}

} // namespace

#include "expression_plan.inc"
#include "expression_match.inc"

}
