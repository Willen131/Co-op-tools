// Purpose: Search expression and pinyin matching (expression_match.inc)
// Entry: SearchExpression / PinyinEngine
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: queries own patterns, file views borrowed
// Copyright (c) 2026 yuan278501381 & contributors. GPL-3.0. Adapted for Co-op Tools.
template <typename PathSupplier, typename AttrSupplier>
static bool matchSingleClauseLazy(const SearchClause& clause, const FileRecord& record,
                                  wchar_t driveLetter, PathSupplier&& getPath,
                                  AttrSupplier&& getAttr, bool allowFullPathFallback,
                                  bool pinyinEnabled, bool caseSensitive,
                                  bool hasPureExtensionGroup = false,
                                  uint64_t dirClauseMask = 0,
                                  bool hasDirMask = false,
                                  bool allowDirectorySize = false) {
    bool matched = false;
    const bool allowFullPath = allowFullPathFallback && clause.matchFullPath;
    const bool stripExt = hasPureExtensionGroup && !record.isDirectory &&
                          !clause.hasWildcard && clause.pattern.find(L'.') == std::wstring::npos;
    const std::wstring_view effFileName   = stripExt ? stripLeafExtension(record.fileName) : record.fileName;
    const std::wstring_view effNormName   = stripExt ? stripLeafExtension(record.normalizedName) : record.normalizedName;
    const std::wstring_view effPyInit     = stripExt ? stripLeafExtension(record.pinyinInitials) : record.pinyinInitials;
    const std::wstring_view rawEffPyFull  = stripExt ? stripLeafExtension(record.pinyinFull) : record.pinyinFull;

    std::wstring lazyEffPyFullBuf;
    bool lazyEffPyFullBuilt = false;
    auto getEffPyFull = [&]() -> std::wstring_view {
        if (!rawEffPyFull.empty()) return rawEffPyFull;
        if (!lazyEffPyFullBuilt) {
            PinyinEngine::BuildNormalizedFull(effFileName, lazyEffPyFullBuf);
            lazyEffPyFullBuilt = true;
        }
        return lazyEffPyFullBuf;
    };

    std::wstring lazyRawPyFullBuf;
    bool lazyRawPyFullBuilt = false;
    auto getRawPyFull = [&]() -> std::wstring_view {
        if (!record.pinyinFull.empty()) return record.pinyinFull;
        if (!lazyRawPyFullBuilt) {
            PinyinEngine::BuildNormalizedFull(record.fileName, lazyRawPyFullBuf);
            lazyRawPyFullBuilt = true;
        }
        return lazyRawPyFullBuf;
    };

    switch (clause.filterType) {
        case SearchFilterType::FileOnly:
            if (record.isDirectory) matched = false;
            else if (clause.pattern.empty()) matched = true;
            else {
                matched = matchTextSegment(effFileName, effNormName, clause, caseSensitive);
                if (!matched && pinyinEnabled && !caseSensitive && clause.isAsciiOnly &&
                    !isPureSuffixWildcardPattern(clause.rawPattern) &&
                    recordSupportsPinyinFallback(record.fileName, record.pinyinInitials)) {
                    const auto& pat = clause.pinyinPattern.empty() ? clause.pattern : clause.pinyinPattern;
                    matched = clause.hasWildcard
                        ? ((!effPyInit.empty() && SearchExpression::matchWildcard(pat, effPyInit)) ||
                           SearchExpression::matchWildcard(pat, getEffPyFull()))
                        : ((!effPyInit.empty() && containsIgnoreCase(effPyInit, pat)) ||
                           containsIgnoreCase(getEffPyFull(), pat));
                }
                if (!matched && allowFullPath && !isPureSuffixWildcardPattern(clause.rawPattern) &&
                    canPossiblyMatchSlashClause(clause, effFileName, effPyInit, rawEffPyFull, dirClauseMask, hasDirMask)) {
                    const std::wstring& fullP = getPath();
                    matched = matchPathSegment(
                        stripExt ? stripLeafExtension(fullP) : std::wstring_view(fullP),
                        clause, caseSensitive, pinyinEnabled && !caseSensitive);
                }
            }
            break;

        case SearchFilterType::FolderOnly:
            if (!record.isDirectory) matched = false;
            else if (clause.pattern.empty()) matched = true;
            else {
                matched = matchTextSegment(record.fileName, record.normalizedName, clause, caseSensitive);
                if (!matched && pinyinEnabled && !caseSensitive && clause.isAsciiOnly &&
                    recordSupportsPinyinFallback(record.fileName, record.pinyinInitials)) {
                    const auto& pat = clause.pinyinPattern.empty() ? clause.pattern : clause.pinyinPattern;
                    matched = clause.hasWildcard
                        ? ((!record.pinyinInitials.empty() && SearchExpression::matchWildcard(pat, record.pinyinInitials)) ||
                           SearchExpression::matchWildcard(pat, getRawPyFull()))
                        : ((!record.pinyinInitials.empty() && containsIgnoreCase(record.pinyinInitials, pat)) ||
                           containsIgnoreCase(getRawPyFull(), pat));
                }
                if (!matched && allowFullPath &&
                    canPossiblyMatchSlashClause(clause, record.fileName, record.pinyinInitials, record.pinyinFull, dirClauseMask, hasDirMask)) {
                    matched = matchPathSegment(getPath(), clause, caseSensitive, pinyinEnabled && !caseSensitive);
                }
            }
            break;

        case SearchFilterType::Extension: {
            if (record.isDirectory) {
                matched = false;
                break;
            }
            const auto dotPos = record.fileName.rfind(L'.');
            if (dotPos == std::wstring_view::npos) {
                matched = false;
                break;
            }
            std::wstring_view fileExt = record.fileName.substr(dotPos + 1);
            for (const auto& ext : clause.extList) {
                if (equalsIgnoreCase(fileExt, ext)) {
                    matched = true;
                    break;
                }
            }
            break;
        }

        case SearchFilterType::Drive:
            matched = (std::towupper(driveLetter) == std::towupper(clause.driveLetter));
            break;

        case SearchFilterType::Path:
            if (!allowFullPath) {
                matched = matchTextSegment(record.fileName, record.normalizedName, clause, caseSensitive);
                if (!matched && pinyinEnabled && !caseSensitive && clause.isAsciiOnly &&
                    recordSupportsPinyinFallback(record.fileName, record.pinyinInitials)) {
                    const auto& pat = clause.pinyinPattern.empty() ? clause.pattern : clause.pinyinPattern;
                    matched = clause.hasWildcard
                        ? ((!record.pinyinInitials.empty() && SearchExpression::matchWildcard(pat, record.pinyinInitials)) ||
                           SearchExpression::matchWildcard(pat, getRawPyFull()))
                        : ((!record.pinyinInitials.empty() && containsIgnoreCase(record.pinyinInitials, pat)) ||
                           containsIgnoreCase(getRawPyFull(), pat));
                }
            } else if (canPossiblyMatchSlashClause(clause, record.fileName, record.pinyinInitials, record.pinyinFull, dirClauseMask, hasDirMask)) {
                matched = matchPathSegment(getPath(), clause, caseSensitive, pinyinEnabled && !caseSensitive);
            }
            break;

        case SearchFilterType::Parent: {
            if (!canPossiblyMatchSlashClause(clause, {}, {}, {}, dirClauseMask, hasDirMask)) {
                matched = false;
                break;
            }
            const std::wstring slashPath = normalizePathSeparators(getPath());
            const auto slashPos = slashPath.rfind(L'\\');
            if (slashPos != std::wstring::npos) {
                std::wstring parentPath = slashPath.substr(0, slashPos);
                while (parentPath.size() > 2 && parentPath.back() == L'\\') {
                    parentPath.pop_back();
                }
                if (clause.parentDriveRootOnly) {
                    matched = equalsIgnoreCase(parentPath, clause.pattern);
                } else if (clause.hasWildcard) {
                    if (caseSensitive) {
                        std::wstring pat = clause.rawPattern;
                        if (parentPath.size() >= 2 && std::iswalpha(parentPath[0]) && parentPath[1] == L':' &&
                            pat.size() >= 2 && std::iswalpha(pat[0]) && pat[1] == L':') {
                            parentPath[0] = static_cast<wchar_t>(std::towupper(parentPath[0]));
                            pat[0] = static_cast<wchar_t>(std::towupper(pat[0]));
                        }
                        matched = SearchExpression::matchWildcard(pat, parentPath, true);
                    } else {
                        matched = SearchExpression::matchWildcard(clause.pattern, parentPath, false);
                        if (!matched && pinyinEnabled && patternHasAsciiLowerAlpha(clause.pattern) &&
                            textHasCjkOrHighBmp(parentPath)) {
                            const std::wstring cleanPat = (clause.pattern.find(L'\'') != std::wstring::npos)
                                ? stripAsciiApostrophes(clause.pattern)
                                : clause.pattern;
                            std::wstring pyInitParent, pyFullParent;
                            buildDualPinyinForms(parentPath, pyInitParent, pyFullParent);
                            matched = SearchExpression::matchWildcard(cleanPat, pyInitParent, false) ||
                                      SearchExpression::matchWildcard(cleanPat, pyFullParent, false) ||
                                      matchMultiRepPathSegments(parentPath, cleanPat, true, false);
                        }
                    }
                } else if (clause.pattern.find(L'\\') != std::wstring::npos) {
                    const bool hasDrivePrefix = clause.rawPattern.size() >= 2 &&
                                                std::iswalpha(clause.rawPattern[0]) &&
                                                clause.rawPattern[1] == L':';
                    if (hasDrivePrefix) {
                        if (caseSensitive) {
                            matched = (parentPath.size() == clause.rawPattern.size()) &&
                                      (std::towupper(parentPath[0]) == std::towupper(clause.rawPattern[0])) &&
                                      (std::wstring_view(parentPath).substr(1) == std::wstring_view(clause.rawPattern).substr(1));
                        } else {
                            matched = equalsIgnoreCase(parentPath, clause.pattern);
                            if (!matched && pinyinEnabled && patternHasAsciiLowerAlpha(clause.pattern) &&
                                textHasCjkOrHighBmp(parentPath)) {
                                const std::wstring cleanPat = (clause.pattern.find(L'\'') != std::wstring::npos)
                                    ? stripAsciiApostrophes(clause.pattern)
                                    : clause.pattern;
                                std::wstring pyInitParent, pyFullParent;
                                buildDualPinyinForms(parentPath, pyInitParent, pyFullParent);
                                matched = equalsIgnoreCase(pyInitParent, cleanPat) ||
                                          equalsIgnoreCase(pyFullParent, cleanPat) ||
                                          matchMultiRepPathSegments(parentPath, cleanPat, false, true);
                            }
                        }
                    } else {
                        matched = caseSensitive
                            ? (parentPath.find(clause.rawPattern) != std::wstring::npos)
                            : containsIgnoreCase(parentPath, clause.pattern);
                        if (!matched && pinyinEnabled && !caseSensitive &&
                            patternHasAsciiLowerAlpha(clause.pattern) && textHasCjkOrHighBmp(parentPath)) {
                            const std::wstring cleanPat = (clause.pattern.find(L'\'') != std::wstring::npos)
                                ? stripAsciiApostrophes(clause.pattern)
                                : clause.pattern;
                            std::wstring pyInitParent, pyFullParent;
                            buildDualPinyinForms(parentPath, pyInitParent, pyFullParent);
                            matched = containsIgnoreCase(pyInitParent, cleanPat) ||
                                      containsIgnoreCase(pyFullParent, cleanPat) ||
                                      matchMultiRepPathSegments(parentPath, cleanPat, false, false);
                        }
                    }
                } else {
                    const auto parentSlash = parentPath.rfind(L'\\');
                    const std::wstring_view directParent = (parentSlash != std::wstring::npos)
                        ? std::wstring_view(parentPath).substr(parentSlash + 1)
                        : std::wstring_view{};
                    if (caseSensitive) {
                        matched = !directParent.empty() && directParent.find(clause.rawPattern) != std::wstring_view::npos;
                    } else {
                        matched = !directParent.empty() && containsIgnoreCase(directParent, clause.pattern);
                        if (!matched && pinyinEnabled && !directParent.empty() &&
                            patternHasAsciiLowerAlpha(clause.pattern) && textHasCjkOrHighBmp(directParent)) {
                            const std::wstring cleanPat = (clause.pattern.find(L'\'') != std::wstring::npos)
                                ? stripAsciiApostrophes(clause.pattern)
                                : clause.pattern;
                            std::wstring pyInitDir, pyFullDir;
                            buildDualPinyinForms(directParent, pyInitDir, pyFullDir);
                            matched = containsIgnoreCase(pyInitDir, cleanPat) ||
                                      containsIgnoreCase(pyFullDir, cleanPat);
                        }
                    }
                }
            }
            break;
        }

        case SearchFilterType::Exact:
            if (clause.hasWildcard) {
                matched = SearchExpression::matchWildcard(clause.rawPattern, record.fileName, caseSensitive);
            } else {
                matched = caseSensitive
                    ? (record.fileName == clause.rawPattern)
                    : equalsIgnoreCase(record.fileName, clause.pattern);
            }
            break;

        case SearchFilterType::WholeWord:
            matched = matchWholeWordInName(
                record.fileName, caseSensitive ? clause.rawPattern : clause.pattern, caseSensitive);
            break;

        case SearchFilterType::StartsWith:
            matched = matchStartsWithName(
                record.fileName, caseSensitive ? clause.rawPattern : clause.pattern, caseSensitive);
            break;

        case SearchFilterType::EndsWith:
            matched = matchEndsWithName(
                record.fileName, caseSensitive ? clause.rawPattern : clause.pattern, caseSensitive);
            break;

        case SearchFilterType::NameLength:
            matched = evalNumericComparison(static_cast<uint64_t>(record.fileName.size()), clause);
            break;

        case SearchFilterType::PathDepth: {
            const std::wstring& fullP = getPath();
            matched = !fullP.empty() && evalNumericComparison(computePathDepth(fullP), clause);
            break;
        }

        case SearchFilterType::Empty:
            if (record.isDirectory) {
                const std::wstring& fullP = getPath();
                matched = isDirectoryEmptyOnDisk(fullP);
            } else {
                uint64_t effectiveSize = record.fileSize;
                if (effectiveSize == 0) {
                    if (const WIN32_FILE_ATTRIBUTE_DATA* attr = getAttr()) {
                        if ((attr->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                            effectiveSize = (static_cast<uint64_t>(attr->nFileSizeHigh) << 32) | attr->nFileSizeLow;
                        }
                    }
                }
                matched = (effectiveSize == 0);
            }
            break;

        case SearchFilterType::Regex:
            if (clause.linearRegex) {
                matched = coop_rs_regex_is_match(
                    clause.linearRegex.get(),
                    reinterpret_cast<const uint16_t*>(record.fileName.data()),
                    record.fileName.size());
                if (!matched && allowFullPath) {
                    const std::wstring slashPath = normalizePathSeparators(getPath());
                    matched = coop_rs_regex_is_match(
                        clause.linearRegex.get(),
                        reinterpret_cast<const uint16_t*>(slashPath.data()),
                        slashPath.size());
                }
            }
            break;

        case SearchFilterType::CaseSensitive:
            matched = matchTextSegment(effFileName, effNormName, clause, true);
            if (!matched && allowFullPath &&
                canPossiblyMatchSlashClause(clause, effFileName, {}, {}, dirClauseMask, hasDirMask)) {
                const std::wstring& fullP = getPath();
                matched = matchPathSegment(stripExt ? stripLeafExtension(fullP) : std::wstring_view(fullP), clause, true, false);
            }
            break;

        case SearchFilterType::PinyinOnly:
            if (!clause.hasPathSeparator) {
                if (recordSupportsPinyinFallback(record.fileName, record.pinyinInitials)) {
                    const auto& pat = clause.pinyinPattern.empty() ? clause.pattern : clause.pinyinPattern;
                    if (clause.hasWildcard) {
                        matched = (!effPyInit.empty() && SearchExpression::matchWildcard(pat, effPyInit)) ||
                                  SearchExpression::matchWildcard(pat, getEffPyFull());
                    } else {
                        matched = (!effPyInit.empty() && containsIgnoreCase(effPyInit, pat)) ||
                                  containsIgnoreCase(getEffPyFull(), pat);
                    }
                }
            } else if (allowFullPath &&
                       canPossiblyMatchSlashClause(clause, effFileName, effPyInit, rawEffPyFull, dirClauseMask, hasDirMask)) {
                const std::wstring& fullP = getPath();
                matched = matchPathSegment(
                    stripExt ? stripLeafExtension(fullP) : std::wstring_view(fullP),
                    clause, false, /*allowPinyin=*/true);
            }
            break;

        case SearchFilterType::NoPinyin:
            matched = matchTextSegment(effFileName, effNormName, clause, caseSensitive);
            if (!matched && allowFullPath &&
                canPossiblyMatchSlashClause(clause, effFileName, {}, {}, dirClauseMask, hasDirMask)) {
                const std::wstring& fullP = getPath();
                matched = matchPathSegment(stripExt ? stripLeafExtension(fullP) : std::wstring_view(fullP), clause, caseSensitive, false);
            }
            break;

        case SearchFilterType::Size:
            if (record.isDirectory && !allowDirectorySize) {
                matched = false;
            } else {
                uint64_t effectiveSize = record.fileSize;
                if (effectiveSize == 0 && !record.isDirectory) {
                    if (const WIN32_FILE_ATTRIBUTE_DATA* attr = getAttr()) {
                        if ((attr->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                            effectiveSize = (static_cast<uint64_t>(attr->nFileSizeHigh) << 32) | attr->nFileSizeLow;
                        }
                    }
                }
                switch (clause.sizeOp) {
                    case SearchClause::SizeOp::Equal:
                        matched = (effectiveSize == clause.sizeBytes);
                        break;
                    case SearchClause::SizeOp::Greater:
                        matched = (effectiveSize > clause.sizeBytes);
                        break;
                    case SearchClause::SizeOp::GreaterEqual:
                        matched = (effectiveSize >= clause.sizeBytes);
                        break;
                    case SearchClause::SizeOp::Less:
                        matched = (effectiveSize < clause.sizeBytes);
                        break;
                    case SearchClause::SizeOp::LessEqual:
                        matched = (effectiveSize <= clause.sizeBytes);
                        break;
                    case SearchClause::SizeOp::Range:
                        matched = (effectiveSize >= clause.sizeBytes && effectiveSize <= clause.sizeMaxBytes);
                        break;
                }
            }
            break;

        case SearchFilterType::DateModified:
            if (!clause.hasValidDateRange) {
                matched = true;
            } else {
                uint64_t effectiveWriteTime = record.lastWriteTime;
                if (effectiveWriteTime == 0) {
                    if (const WIN32_FILE_ATTRIBUTE_DATA* attr = getAttr()) {
                        ULARGE_INTEGER uli{};
                        uli.LowPart = attr->ftLastWriteTime.dwLowDateTime;
                        uli.HighPart = attr->ftLastWriteTime.dwHighDateTime;
                        effectiveWriteTime = uli.QuadPart;
                    }
                }
                matched = (effectiveWriteTime > 0 &&
                           effectiveWriteTime >= clause.dateMinFileTime &&
                           effectiveWriteTime <= clause.dateMaxFileTime);
            }
            break;

        case SearchFilterType::DateCreated:
            if (!clause.hasValidDateRange) {
                matched = true;
            } else {
                uint64_t effectiveCreateTime = record.creationTime;
                if (effectiveCreateTime == 0) {
                    if (const WIN32_FILE_ATTRIBUTE_DATA* attr = getAttr()) {
                        ULARGE_INTEGER uli{};
                        uli.LowPart = attr->ftCreationTime.dwLowDateTime;
                        uli.HighPart = attr->ftCreationTime.dwHighDateTime;
                        effectiveCreateTime = uli.QuadPart;
                    }
                }
                matched = (effectiveCreateTime > 0 &&
                           effectiveCreateTime >= clause.dateMinFileTime &&
                           effectiveCreateTime <= clause.dateMaxFileTime);
            }
            break;

        case SearchFilterType::Content:
            // Content 过滤在内存初筛阶段始终放行候选文件，后续由内容解析引擎穿透
            matched = true;
            break;

        case SearchFilterType::None:
        default: {
            // 1. 优先在文件名中匹配 (零路径回溯，极致毫秒级热路径)
            matched = matchTextSegment(effFileName, effNormName, clause, caseSensitive);
            if (!matched && pinyinEnabled && clause.isAsciiOnly &&
                !isPureSuffixWildcardPattern(clause.rawPattern) &&
                recordSupportsPinyinFallback(record.fileName, record.pinyinInitials)) {
                const auto& pat = clause.pinyinPattern.empty() ? clause.pattern : clause.pinyinPattern;
                const bool allowPinyinFallback = !caseSensitive ||
                    (clause.rawPattern == clause.pattern &&
                     !(clause.hasWildcard
                       ? SearchExpression::matchWildcard(clause.pattern, effFileName, false)
                       : containsIgnoreCase(effFileName, clause.pattern)));
                if (allowPinyinFallback) {
                    if (clause.hasWildcard) {
                        matched = (!effPyInit.empty() && SearchExpression::matchWildcard(pat, effPyInit)) ||
                                  SearchExpression::matchWildcard(pat, getEffPyFull());
                    } else {
                        matched = (!effPyInit.empty() && containsIgnoreCase(effPyInit, pat)) ||
                                  containsIgnoreCase(getEffPyFull(), pat);
                    }
                }
            }

            // 2. 仅当该子句自身启用全路径匹配（如开启 matchPath、含斜杠、跨路径通配、取反或 path: 前缀）且文件名未命中时，才兜底在路径中匹配
            if (!matched && allowFullPath && !isPureSuffixWildcardPattern(clause.rawPattern) &&
                canPossiblyMatchSlashClause(clause, effFileName, effPyInit, rawEffPyFull, dirClauseMask, hasDirMask)) {
                const std::wstring& fullP = getPath();
                matched = matchPathSegment(
                    stripExt ? stripLeafExtension(fullP) : std::wstring_view(fullP),
                    clause, caseSensitive, pinyinEnabled && !caseSensitive);
            }
            break;
        }
    }

    return clause.isNegated ? !matched : matched;
}

uint64_t SearchExpression::computeDirectorySegmentMask(std::wstring_view dirSegmentName,
                                                       std::wstring_view pinyinInitials,
                                                       std::wstring_view pinyinFull) const noexcept {
    if (((m_separableGroupMask | m_slashPredicateMask) == 0) || dirSegmentName.empty()) {
        return 0;
    }

    std::wstring lazyDirPyFullBuf;
    bool lazyDirPyFullBuilt = false;
    auto getDirPyFull = [&]() -> std::wstring_view {
        if (!pinyinFull.empty()) return pinyinFull;
        if (!lazyDirPyFullBuilt) {
            PinyinEngine::BuildNormalizedFull(dirSegmentName, lazyDirPyFullBuf);
            lazyDirPyFullBuilt = true;
        }
        return lazyDirPyFullBuf;
    };

    uint64_t mask = 0;
    if (m_separableGroupMask != 0) {
        const size_t groupCount = std::min<size_t>(m_orGroups.size(), 64);
        for (size_t g = 0; g < groupCount; ++g) {
            const uint64_t bit = (1ULL << g);
            if ((m_separableGroupMask & bit) == 0) {
                continue;
            }
            const auto& group = m_orGroups[g];
            for (const auto& clause : group.clauses) {
                if (!isClauseSeparableForDir(clause)) {
                    continue;
                }
                const bool effCaseSensitive =
                    m_caseSensitive || (clause.filterType == SearchFilterType::CaseSensitive);
                bool segMatched = matchTextSegment(dirSegmentName, {}, clause, effCaseSensitive);
                if (!segMatched && m_pinyinEnabled && !effCaseSensitive && clause.isAsciiOnly &&
                    (clause.filterType == SearchFilterType::None ||
                     clause.filterType == SearchFilterType::Path ||
                     clause.filterType == SearchFilterType::FileOnly ||
                     clause.filterType == SearchFilterType::FolderOnly) &&
                    recordSupportsPinyinFallback(dirSegmentName, pinyinInitials)) {
                    const auto& pat = clause.pinyinPattern.empty() ? clause.pattern : clause.pinyinPattern;
                    segMatched = (!pinyinInitials.empty() && containsIgnoreCase(pinyinInitials, pat)) ||
                                 containsIgnoreCase(getDirPyFull(), pat);
                }
                if (segMatched) {
                    mask |= bit;
                    break;
                }
            }
        }
    }

    if (!m_slashDirPredicates.empty()) {
        wchar_t rootDriveBuf[2] = {L'\0', L':'};
        std::wstring_view slashSeg = dirSegmentName;
        if (dirSegmentName.size() == 1 && std::iswalpha(dirSegmentName[0]) && pinyinInitials.empty()) {
            rootDriveBuf[0] = dirSegmentName[0];
            slashSeg = std::wstring_view(rootDriveBuf, 2);
        }
        const bool hasCjkDirPinyin =
            !pinyinInitials.empty() && pinyinInitials.data() != dirSegmentName.data();

        auto evalSegOp = [](DirSegMatchOp op,
                            std::wstring_view candidate,
                            std::wstring_view needle,
                            bool cs) noexcept -> bool {
            switch (op) {
                case DirSegMatchOp::Contains:
                    return cs
                        ? (candidate.find(needle) != std::wstring_view::npos)
                        : containsIgnoreCase(candidate, needle);
                case DirSegMatchOp::Prefix:
                    return startsWithText(candidate, needle, cs);
                case DirSegMatchOp::Suffix:
                    return endsWithText(candidate, needle, cs);
                case DirSegMatchOp::Exact:
                    return cs ? (candidate == needle) : equalsIgnoreCase(candidate, needle);
            }
            return false;
        };

        for (const auto& pred : m_slashDirPredicates) {
            bool hit = evalSegOp(pred.op, slashSeg, pred.needle, pred.caseSensitive);
            if (!hit && hasCjkDirPinyin && pred.allowPinyin && (m_pinyinEnabled || pred.forcePinyin)) {
                if (pred.needle.find(L'\'') != std::wstring::npos) {
                    const std::wstring cleanNeedle = stripAsciiApostrophes(pred.needle);
                    hit = evalSegOp(pred.op, pinyinInitials, cleanNeedle, false) ||
                          evalSegOp(pred.op, getDirPyFull(), cleanNeedle, false);
                } else {
                    hit = evalSegOp(pred.op, pinyinInitials, pred.needle, false) ||
                          evalSegOp(pred.op, getDirPyFull(), pred.needle, false);
                }
            }
            if (hit) {
                mask |= (1ULL << pred.bitIndex);
            }
        }
    }
    return mask;
}

bool SearchExpression::matchesSeparable(const FileRecord& record, wchar_t driveLetter,
                                        uint64_t dirClauseMask) const noexcept {
    if (m_orGroups.empty()) return true;
    if ((dirClauseMask & m_negatedSeparableGroupMask) != 0) {
        return false;
    }

    const uint64_t dirSatisfiedMask =
        dirClauseMask & (record.isDirectory ? m_dirFolderSatisfiedMask : m_dirFileSatisfiedMask);

    static const std::wstring kEmptyPath;
    auto getNoPath = []() noexcept -> const std::wstring& { return kEmptyPath; };
    auto getNoAttr = []() noexcept -> const WIN32_FILE_ATTRIBUTE_DATA* { return nullptr; };

    for (size_t g = m_orGroups.size(); g-- > 0;) {
        if (g < 64 && ((dirSatisfiedMask >> g) & 1ULL) != 0) {
            continue;
        }
        const auto& group = m_orGroups[g];
        bool groupPassed = false;
        for (const auto& clause : group.clauses) {
            if (matchSingleClauseLazy(clause, record, driveLetter, getNoPath, getNoAttr,
                                      /*requiresFullPath=*/false, m_pinyinEnabled, m_caseSensitive,
                                      m_hasPureExtensionGroup, dirClauseMask, /*hasDirMask=*/true,
                                      m_hasFolderOnlyFilter)) {
                groupPassed = true;
                break;
            }
        }
        if (!groupPassed) return false;
    }
    return true;
}

SearchExpression::InMemoryMatchStatus SearchExpression::evaluateInMemoryWithDirMask(
    const FileRecord& record,
    wchar_t driveLetter,
    uint64_t dirClauseMask,
    bool isMetadataHydrated,
    const PathGetter& getFullPath) const {
    if (m_orGroups.empty()) {
        return InMemoryMatchStatus::Matched;
    }
    if ((dirClauseMask & m_negatedSeparableGroupMask) != 0) {
        return InMemoryMatchStatus::Rejected;
    }

    const uint64_t dirSatisfiedMask =
        dirClauseMask & (record.isDirectory ? m_dirFolderSatisfiedMask : m_dirFileSatisfiedMask);

    std::wstring cachedFullPath;
    bool pathLoaded = false;
    auto getOrFetchPath = [&]() -> const std::wstring& {
        if (!pathLoaded) {
            if (getFullPath) {
                cachedFullPath = getFullPath();
            }
            pathLoaded = true;
        }
        return cachedFullPath;
    };
    auto getNoAttr = []() noexcept -> const WIN32_FILE_ATTRIBUTE_DATA* { return nullptr; };

    bool hasDiskStatGroups = false;
    const size_t groupCount = m_orGroups.size();
    for (size_t g = 0; g < groupCount; ++g) {
        const auto& group = m_orGroups[g];
        if (groupRequiresDiskStat(group)) {
            hasDiskStatGroups = true;
            continue;
        }

        if (g < 64) {
            const uint64_t bit = (1ULL << g);
            if ((dirSatisfiedMask & bit) != 0) {
                continue;
            }
            if ((m_separableGroupMask & bit) != 0) {
                bool groupPassed = false;
                for (const auto& clause : group.clauses) {
                    if (matchSingleClauseLazy(clause, record, driveLetter, getOrFetchPath, getNoAttr,
                                              /*requiresFullPath=*/false, m_pinyinEnabled, m_caseSensitive,
                                              m_hasPureExtensionGroup, dirClauseMask, /*hasDirMask=*/true,
                                              m_hasFolderOnlyFilter)) {
                        groupPassed = true;
                        break;
                    }
                }
                if (!groupPassed) {
                    return InMemoryMatchStatus::Rejected;
                }
                continue;
            }
        }

        bool groupPassed = false;
        for (const auto& clause : group.clauses) {
            if (matchSingleClauseLazy(clause, record, driveLetter, getOrFetchPath, getNoAttr,
                                      /*allowFullPathFallback=*/true, m_pinyinEnabled, m_caseSensitive,
                                      m_hasPureExtensionGroup, dirClauseMask, /*hasDirMask=*/true,
                                      m_hasFolderOnlyFilter)) {
                groupPassed = true;
                break;
            }
        }
        if (!groupPassed) {
            return InMemoryMatchStatus::Rejected;
        }
    }

    if (!hasDiskStatGroups) {
        return InMemoryMatchStatus::Matched;
    }

    bool anyGroupNeedsStat = false;
    for (const auto& group : m_orGroups) {
        if (!groupRequiresDiskStat(group)) {
            continue;
        }
        bool groupPassed = false;
        bool hasIndeterminateClause = false;
        for (const auto& clause : group.clauses) {
            if (clause.filterType == SearchFilterType::Size &&
                !record.isDirectory && !isMetadataHydrated && record.fileSize == 0) {
                hasIndeterminateClause = true;
                continue;
            }
            if (clause.filterType == SearchFilterType::DateModified &&
                clause.hasValidDateRange && !isMetadataHydrated && record.lastWriteTime == 0) {
                hasIndeterminateClause = true;
                continue;
            }
            if (clause.filterType == SearchFilterType::DateCreated &&
                clause.hasValidDateRange && !isMetadataHydrated && record.creationTime == 0) {
                hasIndeterminateClause = true;
                continue;
            }
            if (clause.filterType == SearchFilterType::Empty &&
                (record.isDirectory || (!isMetadataHydrated && record.fileSize == 0))) {
                hasIndeterminateClause = true;
                continue;
            }
            if (matchSingleClauseLazy(clause, record, driveLetter, getOrFetchPath, getNoAttr,
                                      /*allowFullPathFallback=*/true, m_pinyinEnabled, m_caseSensitive,
                                      m_hasPureExtensionGroup, dirClauseMask, /*hasDirMask=*/true,
                                      m_hasFolderOnlyFilter)) {
                groupPassed = true;
                break;
            }
        }
        if (!groupPassed) {
            if (!hasIndeterminateClause) {
                return InMemoryMatchStatus::Rejected;
            }
            anyGroupNeedsStat = true;
        }
    }

    return anyGroupNeedsStat
        ? InMemoryMatchStatus::NeedsDiskStat
        : InMemoryMatchStatus::Matched;
}

bool SearchExpression::matchesWithDirMask(const FileRecord& record, wchar_t driveLetter,
                                          uint64_t dirClauseMask,
                                          const PathGetter& getFullPath,
                                          const StatHydrateCallback& onStatHydrated) const {
    if (m_orGroups.empty()) return true;

    // 快速短路：若任何单子句取反可分离组已在祖先目录命中（如 !.git / !node_modules），单条位指令直接淘汰
    if ((dirClauseMask & m_negatedSeparableGroupMask) != 0) {
        return false;
    }

    const uint64_t dirSatisfiedMask =
        dirClauseMask & (record.isDirectory ? m_dirFolderSatisfiedMask : m_dirFileSatisfiedMask);

    std::wstring cachedFullPath;
    bool pathLoaded = false;
    auto getOrFetchPath = [&]() -> const std::wstring& {
        if (!pathLoaded) {
            if (getFullPath) {
                cachedFullPath = getFullPath();
            }
            pathLoaded = true;
        }
        return cachedFullPath;
    };

    WIN32_FILE_ATTRIBUTE_DATA cachedAttrData{};
    bool attrLoaded = false;
    bool attrValid = false;
    auto getOrFetchAttr = [&]() -> const WIN32_FILE_ATTRIBUTE_DATA* {
        if (!attrLoaded) {
            attrLoaded = true;
            const std::wstring& fullPath = getOrFetchPath();
            if (!fullPath.empty()) {
                attrValid = (GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard, &cachedAttrData) != FALSE);
                if (attrValid && onStatHydrated && record.fileReferenceNumber != 0) {
                    const uint64_t fSize =
                        (static_cast<uint64_t>(cachedAttrData.nFileSizeHigh) << 32) |
                        static_cast<uint64_t>(cachedAttrData.nFileSizeLow);
                    ULARGE_INTEGER cTime{};
                    cTime.LowPart = cachedAttrData.ftCreationTime.dwLowDateTime;
                    cTime.HighPart = cachedAttrData.ftCreationTime.dwHighDateTime;
                    ULARGE_INTEGER mTime{};
                    mTime.LowPart = cachedAttrData.ftLastWriteTime.dwLowDateTime;
                    mTime.HighPart = cachedAttrData.ftLastWriteTime.dwHighDateTime;
                    onStatHydrated(record.fileReferenceNumber, fSize, cTime.QuadPart, mTime.QuadPart);
                }
            }
        }
        return attrValid ? &cachedAttrData : nullptr;
    };

    bool hasDiskStatGroups = false;
    const size_t groupCount = m_orGroups.size();
    for (size_t g = 0; g < groupCount; ++g) {
        const auto& group = m_orGroups[g];
        if (groupRequiresDiskStat(group)) {
            hasDiskStatGroups = true;
            continue;
        }

        if (g < 64) {
            const uint64_t bit = (1ULL << g);
            if ((dirSatisfiedMask & bit) != 0) {
                continue;
            }
            if ((m_separableGroupMask & bit) != 0) {
                bool groupPassed = false;
                for (const auto& clause : group.clauses) {
                    if (matchSingleClauseLazy(clause, record, driveLetter, getOrFetchPath, getOrFetchAttr,
                                              /*requiresFullPath=*/false, m_pinyinEnabled, m_caseSensitive,
                                              m_hasPureExtensionGroup, dirClauseMask, /*hasDirMask=*/true,
                                              m_hasFolderOnlyFilter)) {
                        groupPassed = true;
                        break;
                    }
                }
                if (!groupPassed) return false;
                continue;
            }
        }

        bool groupPassed = false;
        for (const auto& clause : group.clauses) {
            if (matchSingleClauseLazy(clause, record, driveLetter, getOrFetchPath, getOrFetchAttr,
                                      /*allowFullPathFallback=*/true, m_pinyinEnabled, m_caseSensitive,
                                      m_hasPureExtensionGroup, dirClauseMask, /*hasDirMask=*/true,
                                      m_hasFolderOnlyFilter)) {
                groupPassed = true;
                break;
            }
        }
        if (!groupPassed) return false;
    }

    if (hasDiskStatGroups) {
        for (const auto& group : m_orGroups) {
            if (!groupRequiresDiskStat(group)) continue;
            bool groupPassed = false;
            for (const auto& clause : group.clauses) {
                if (matchSingleClauseLazy(clause, record, driveLetter, getOrFetchPath, getOrFetchAttr,
                                          /*allowFullPathFallback=*/true, m_pinyinEnabled, m_caseSensitive,
                                          m_hasPureExtensionGroup, dirClauseMask, /*hasDirMask=*/true,
                                          m_hasFolderOnlyFilter)) {
                    groupPassed = true;
                    break;
                }
            }
            if (!groupPassed) return false;
        }
    }
    return true;
}

bool SearchExpression::matchesWithLazyPath(const FileRecord& record, wchar_t driveLetter,
                                           const PathGetter& getFullPath,
                                           const StatHydrateCallback& onStatHydrated) const {
    if (m_orGroups.empty()) return true;

    std::wstring cachedFullPath;
    bool pathLoaded = false;
    auto getOrFetchPath = [&]() -> const std::wstring& {
        if (!pathLoaded) {
            if (getFullPath) {
                cachedFullPath = getFullPath();
            }
            pathLoaded = true;
        }
        return cachedFullPath;
    };

    WIN32_FILE_ATTRIBUTE_DATA cachedAttrData{};
    bool attrLoaded = false;
    bool attrValid = false;
    auto getOrFetchAttr = [&]() -> const WIN32_FILE_ATTRIBUTE_DATA* {
        if (!attrLoaded) {
            attrLoaded = true;
            const std::wstring& fullPath = getOrFetchPath();
            if (!fullPath.empty()) {
                attrValid = (GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard, &cachedAttrData) != FALSE);
                if (attrValid && onStatHydrated && record.fileReferenceNumber != 0) {
                    const uint64_t fSize =
                        (static_cast<uint64_t>(cachedAttrData.nFileSizeHigh) << 32) |
                        static_cast<uint64_t>(cachedAttrData.nFileSizeLow);
                    ULARGE_INTEGER cTime{};
                    cTime.LowPart = cachedAttrData.ftCreationTime.dwLowDateTime;
                    cTime.HighPart = cachedAttrData.ftCreationTime.dwHighDateTime;
                    ULARGE_INTEGER mTime{};
                    mTime.LowPart = cachedAttrData.ftLastWriteTime.dwLowDateTime;
                    mTime.HighPart = cachedAttrData.ftLastWriteTime.dwHighDateTime;
                    onStatHydrated(record.fileReferenceNumber, fSize, cTime.QuadPart, mTime.QuadPart);
                }
            }
        }
        return attrValid ? &cachedAttrData : nullptr;
    };

    // Pass 1: 优先执行不需要磁盘元数据探测 (Size / DateModified) 的纯内存过滤组，纳秒级淘汰 99.9% 的无关记录
    bool hasDiskStatGroups = false;
    for (const auto& group : m_orGroups) {
        if (groupRequiresDiskStat(group)) {
            hasDiskStatGroups = true;
            continue;
        }
        bool groupPassed = false;
        for (const auto& clause : group.clauses) {
            if (matchSingleClauseLazy(clause, record, driveLetter, getOrFetchPath, getOrFetchAttr,
                                      /*allowFullPathFallback=*/true, m_pinyinEnabled, m_caseSensitive,
                                      m_hasPureExtensionGroup, 0, false, m_hasFolderOnlyFilter)) {
                groupPassed = true;
                break;
            }
        }
        if (!groupPassed) return false;
    }

    // Pass 2: 仅对通过内存过滤的候选记录执行 Size / DateModified 过滤（若内存记录未缓存文件大小或修改时间则按需单次调用 GetFileAttributesExW）
    if (hasDiskStatGroups) {
        for (const auto& group : m_orGroups) {
            if (!groupRequiresDiskStat(group)) continue;
            bool groupPassed = false;
            for (const auto& clause : group.clauses) {
                if (matchSingleClauseLazy(clause, record, driveLetter, getOrFetchPath, getOrFetchAttr,
                                          /*allowFullPathFallback=*/true, m_pinyinEnabled, m_caseSensitive,
                                          m_hasPureExtensionGroup, 0, false, m_hasFolderOnlyFilter)) {
                    groupPassed = true;
                    break;
                }
            }
            if (!groupPassed) return false;
        }
    }
    return true;
}

bool SearchExpression::matches(const FileRecord& record, wchar_t driveLetter,
                               const std::wstring& fullPath) const {
    return matchesWithLazyPath(record, driveLetter, [&fullPath]() {
        return fullPath;
    });
}

int SearchExpression::calculateRank(const FileRecord& record) const {
    if (m_hasContentFilter && !m_contentQuery.empty()) {
        if (m_caseSensitive) {
            return record.fileName.find(m_contentQuery) != std::wstring_view::npos ? 0 : 1;
        }
        std::wstring normContentQuery = normalize(m_contentQuery);
        if (containsIgnoreCase(record.fileName, normContentQuery)) {
            return 0;
        }
        return 1;
    }
    const std::wstring& targetQuery = m_rankingQuery.empty() ? m_normalizedQuery : m_rankingQuery;
    if (targetQuery.empty()) return 6;

    const std::wstring_view stem = record.isDirectory
        ? record.fileName
        : stripLeafExtension(record.fileName);
    const std::wstring_view pyInitStem = record.isDirectory
        ? record.pinyinInitials
        : stripLeafExtension(record.pinyinInitials);
    const bool hasCjkRecord = recordSupportsPinyinFallback(record.fileName, record.pinyinInitials);
    const bool allowRecordPinyinRank = m_pinyinEnabled && hasCjkRecord;

    std::wstring lazyPyFullStemBuf;
    bool lazyPyFullStemBuilt = false;
    auto getPyFullStem = [&]() -> std::wstring_view {
        if (!record.pinyinFull.empty()) {
            return record.isDirectory
                ? record.pinyinFull
                : stripLeafExtension(record.pinyinFull);
        }
        if (!hasCjkRecord) {
            return stem;
        }
        if (!lazyPyFullStemBuilt) {
            PinyinEngine::BuildNormalizedFull(stem, lazyPyFullStemBuf);
            lazyPyFullStemBuilt = true;
        }
        return lazyPyFullStemBuf;
    };

    if (equalsIgnoreCase(record.fileName, targetQuery)) return 0;

    if (m_rankingTerms.size() >= 2) {
        if (equalsIgnoreCase(stem, targetQuery)) return 0;

        // 提取文件扩展名（仅当查询中不含独立纯后缀过滤组如 *.log / ext:pdf 时，扩展名参与多词匹配打分）
        const std::wstring_view ext =
            (!record.isDirectory && !m_hasPureExtensionGroup &&
             stem.size() + 1 < record.fileName.size() &&
             record.fileName[stem.size()] == L'.')
                ? record.fileName.substr(stem.size() + 1)
                : std::wstring_view{};

        auto matchesExtExact = [&](std::wstring_view term) noexcept -> bool {
            if (ext.empty() || term.empty()) return false;
            if (term.front() == L'.') {
                term.remove_prefix(1);
                if (term.empty()) return false;
            }
            return equalsIgnoreCase(ext, term);
        };

        const size_t termCount = m_rankingTerms.size();

        // 1. 精确「主干 + 扩展名」全匹配（如搜 "chrome exe" / "chrome .exe" / "exe chrome" / "wx exe" 命中 "chrome.exe" / "微信.exe"）
        if (!ext.empty()) {
            if (matchesExtExact(m_rankingTerms.back()) &&
                targetQuery.size() > m_rankingTerms.back().size() + 1) {
                const size_t prefixLen = targetQuery.size() - m_rankingTerms.back().size() - 1;
                const std::wstring_view stemQuery(targetQuery.data(), prefixLen);
                if (equalsIgnoreCase(stem, stemQuery) ||
                    (allowRecordPinyinRank &&
                     ((!pyInitStem.empty() && equalsIgnoreCase(pyInitStem, stemQuery)) ||
                      equalsIgnoreCase(getPyFullStem(), stemQuery)))) {
                    return 0;
                }
            }
            if (termCount == 2 && matchesExtExact(m_rankingTerms[0])) {
                const std::wstring_view stemQuery = m_rankingTerms[1];
                if (equalsIgnoreCase(stem, stemQuery) ||
                    (allowRecordPinyinRank &&
                     ((!pyInitStem.empty() && equalsIgnoreCase(pyInitStem, stemQuery)) ||
                      equalsIgnoreCase(getPyFullStem(), stemQuery)))) {
                    return 0;
                }
            }
        }

        if (startsWithIgnoreCase(stem, targetQuery)) return 1;

        size_t stemMatchedCount = 0;
        size_t fileNameMatchedCount = 0;
        bool hasStemPrefixMatch = false;
        bool hasExactStemTerm = false;

        for (size_t i = 0; i < termCount; ++i) {
            const auto& term = m_rankingTerms[i];
            const bool isExtExact = matchesExtExact(term);

            bool hitStem = containsIgnoreCase(stem, term);
            bool hitStemPinyin = false;
            if (!hitStem && allowRecordPinyinRank) {
                hitStemPinyin = (!pyInitStem.empty() && containsIgnoreCase(pyInitStem, term)) ||
                                containsIgnoreCase(getPyFullStem(), term);
                hitStem = hitStemPinyin;
            }

            bool hitFullName = hitStem;
            if (!hitFullName && !record.isDirectory && !m_hasPureExtensionGroup) {
                hitFullName = isExtExact || containsIgnoreCase(record.fileName, term);
            }

            if (hitStem) {
                ++stemMatchedCount;
                if (!hitStemPinyin && equalsIgnoreCase(stem, term)) {
                    hasExactStemTerm = true;
                }
                if (i == 0 || (termCount == 2 && i == 1 && matchesExtExact(m_rankingTerms[0]))) {
                    if (startsWithIgnoreCase(stem, term) ||
                        (allowRecordPinyinRank &&
                         ((!pyInitStem.empty() && startsWithIgnoreCase(pyInitStem, term)) ||
                          startsWithIgnoreCase(getPyFullStem(), term)))) {
                        hasStemPrefixMatch = true;
                    }
                }
            }
            if (hitFullName) {
                ++fileNameMatchedCount;
            }
        }

        // 2. 全部关键词均命中完整文件名（含扩展名）：显著高于任何目录拼凑命中
        if (fileNameMatchedCount == termCount) {
            if (hasExactStemTerm || hasStemPrefixMatch) {
                return 1;
            }
            return 2;
        }

        // 3. 部分关键词命中文件名（多见于开启 matchPath 时的目录 + 文件名拼凑命中）
        if (fileNameMatchedCount > 0) {
            if (stemMatchedCount > 0) {
                const size_t missing = termCount - fileNameMatchedCount;
                return 3 + static_cast<int>(std::min<size_t>(missing, 2));
            }
            // 主干零命中、仅靠扩展名蹭中（如 Chrome\Application\elevation_service.exe 匹配 "chrome exe"）
            return 6;
        }

        // 4. 文件名零命中，纯父目录路径命中
        return 7;
    }

    if (!m_slashLeafRankHint.empty()) {
        if (equalsIgnoreCase(record.fileName, m_slashLeafRankHint) ||
            equalsIgnoreCase(stem, m_slashLeafRankHint)) {
            return 1;
        }
        if (allowRecordPinyinRank && ((!pyInitStem.empty() && equalsIgnoreCase(pyInitStem, m_slashLeafRankHint)) ||
                                      equalsIgnoreCase(getPyFullStem(), m_slashLeafRankHint))) {
            return 2;
        }
        if (startsWithIgnoreCase(stem, m_slashLeafRankHint) ||
            (allowRecordPinyinRank && ((!pyInitStem.empty() && startsWithIgnoreCase(pyInitStem, m_slashLeafRankHint)) ||
                                       startsWithIgnoreCase(getPyFullStem(), m_slashLeafRankHint)))) {
            return 3;
        }
        if (containsIgnoreCase(stem, m_slashLeafRankHint) ||
            (allowRecordPinyinRank && ((!pyInitStem.empty() && containsIgnoreCase(pyInitStem, m_slashLeafRankHint)) ||
                                       containsIgnoreCase(getPyFullStem(), m_slashLeafRankHint)))) {
            return 5;
        }
    }

    if (startsWithIgnoreCase(stem, targetQuery)) return 1;
    if (allowRecordPinyinRank && m_isAsciiQuery) {
        const auto& q = m_cleanAsciiQuery.empty() ? targetQuery : m_cleanAsciiQuery;
        const std::wstring_view pyFullStem = getPyFullStem();
        if (startsWithIgnoreCase(pyFullStem, q)) return 2;
        if (!pyInitStem.empty() && startsWithIgnoreCase(pyInitStem, q)) return 3;
        if (containsIgnoreCase(stem, targetQuery)) return 4;
        if (containsIgnoreCase(pyFullStem, q)) return 5;
        if (!pyInitStem.empty() && containsIgnoreCase(pyInitStem, q)) return 6;
    } else {
        if (containsIgnoreCase(stem, targetQuery)) return 4;
    }
    return 7;
}

bool SearchExpression::isDirectoryFallbackRank(int rank) const noexcept {
    if (m_hasContentFilter) {
        return false;
    }
    if (m_rankingTerms.size() >= 2) {
        return rank >= 3;
    }
    return rank >= 7;
}

bool SearchExpression::isExactStemMatch(const FileRecord& record) const noexcept {
    if (m_hasContentFilter) {
        return false;
    }
    const std::wstring& targetQuery = m_rankingQuery.empty() ? m_normalizedQuery : m_rankingQuery;
    if (targetQuery.empty()) {
        return false;
    }
    const std::wstring_view stem = record.isDirectory
        ? record.fileName
        : stripLeafExtension(record.fileName);
    if (m_rankingTerms.size() == 1) {
        return equalsIgnoreCase(stem, m_rankingTerms[0]) ||
               equalsIgnoreCase(record.fileName, m_rankingTerms[0]);
    }
    if (m_rankingTerms.size() >= 2) {
        if (equalsIgnoreCase(record.fileName, targetQuery) || equalsIgnoreCase(stem, targetQuery)) {
            return true;
        }
        const std::wstring_view ext =
            (!record.isDirectory && !m_hasPureExtensionGroup &&
             stem.size() + 1 < record.fileName.size() &&
             record.fileName[stem.size()] == L'.')
                ? record.fileName.substr(stem.size() + 1)
                : std::wstring_view{};
        if (!ext.empty()) {
            auto matchesExtExact = [&](std::wstring_view term) noexcept -> bool {
                if (term.empty()) return false;
                if (term.front() == L'.') {
                    term.remove_prefix(1);
                    if (term.empty()) return false;
                }
                return equalsIgnoreCase(ext, term);
            };
            if (matchesExtExact(m_rankingTerms.back()) &&
                targetQuery.size() > m_rankingTerms.back().size() + 1) {
                const size_t prefixLen = targetQuery.size() - m_rankingTerms.back().size() - 1;
                if (equalsIgnoreCase(stem, std::wstring_view(targetQuery.data(), prefixLen))) {
                    return true;
                }
            }
            if (m_rankingTerms.size() == 2 && matchesExtExact(m_rankingTerms[0]) &&
                equalsIgnoreCase(stem, m_rankingTerms[1])) {
                return true;
            }
        }
        return false;
    }
    if (!m_slashLeafRankHint.empty()) {
        return equalsIgnoreCase(record.fileName, m_slashLeafRankHint) ||
               equalsIgnoreCase(stem, m_slashLeafRankHint);
    }
    return equalsIgnoreCase(stem, targetQuery) || equalsIgnoreCase(record.fileName, targetQuery);
}
