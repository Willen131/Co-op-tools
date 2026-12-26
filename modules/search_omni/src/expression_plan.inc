// Purpose: Search expression and pinyin matching (expression_plan.inc)
// Entry: SearchExpression / PinyinEngine
// Layer: L4 search
// Thread: Worker-Pool
// Ownership: queries own patterns, file views borrowed
// Copyright (c) 2026 yuan278501381 & contributors. GPL-3.0. Adapted for Co-op Tools.
void SearchExpression::recomputePathRequirement(const SearchParseOptions& options) {
    m_requiresFullPath = options.matchPath;
    m_hasRegexClause = false;

    for (auto& group : m_orGroups) {
        for (auto& clause : group.clauses) {
            clause.matchFullPath = false;
            clause.hasSlashPreFilter = false;
            clause.slashAllowBranchA = false;
            clause.slashAllowBranchB = false;
            clause.slashLeafCaseSensitive = false;
            clause.slashLeafAllowPinyin = false;
            clause.slashBranchADirMask = 0;
            clause.slashBranchBDirMask = 0;
            clause.slashLeafPrefix.clear();
            clause.slashLeafSuffix.clear();
            clause.slashLeafContains.clear();

            if (clause.filterType == SearchFilterType::Regex) {
                m_hasRegexClause = true;
                // 正则表达式中单个 '\' 多为转义符（如 \d、\.），仅连续 "\\" 或 '/' 视为路径分隔符
                clause.hasPathSeparator =
                    (clause.rawPattern.find(L"\\\\") != std::wstring::npos) ||
                    (clause.rawPattern.find(L'/') != std::wstring::npos);
            } else {
                clause.hasPathSeparator =
                    (clause.rawPattern.find(L'\\') != std::wstring::npos) ||
                    (clause.rawPattern.find(L'/') != std::wstring::npos);
            }
            clause.isCaselessPattern =
                !clause.hasWildcard && computeIsCaselessPattern(clause.pattern);

            if (clause.filterType == SearchFilterType::Content ||
                clause.filterType == SearchFilterType::Extension ||
                clause.filterType == SearchFilterType::Drive ||
                clause.filterType == SearchFilterType::Exact ||
                clause.filterType == SearchFilterType::WholeWord ||
                clause.filterType == SearchFilterType::StartsWith ||
                clause.filterType == SearchFilterType::EndsWith ||
                clause.filterType == SearchFilterType::NameLength) {
                continue;
            }
            if (clause.filterType == SearchFilterType::Size ||
                clause.filterType == SearchFilterType::DateModified ||
                clause.filterType == SearchFilterType::DateCreated ||
                clause.filterType == SearchFilterType::Empty ||
                clause.filterType == SearchFilterType::PathDepth) {
                // 磁盘属性/路径深度过滤仅在需要时回溯完整路径，绝不污染其他普通词子的路径匹配语义
                m_requiresFullPath = true;
                continue;
            }
            if (clause.filterType == SearchFilterType::Path ||
                clause.filterType == SearchFilterType::Parent) {
                clause.matchFullPath = true;
                m_requiresFullPath = true;
                continue;
            }
            if (clause.filterType == SearchFilterType::PinyinOnly) {
                if (clause.hasPathSeparator) {
                    clause.matchFullPath = true;
                    m_requiresFullPath = true;
                }
                continue;
            }
            if (clause.filterType == SearchFilterType::Regex) {
                if (options.matchPath || clause.hasPathSeparator ||
                    (clause.isNegated && !clause.rawPattern.empty())) {
                    clause.matchFullPath = true;
                    m_requiresFullPath = true;
                }
                continue;
            }

            const bool pureSuffixWildcard = isPureSuffixWildcardPattern(clause.rawPattern);
            if (pureSuffixWildcard || clause.pattern.empty()) {
                // 纯后缀通配符（如 *.exe、!*.log）或空过滤词（如裸 file:/folder:）仅作用于叶节点，不触发全路径匹配
                continue;
            }

            // 严格遵守 options.matchPath（对齐 Everything 规范，彻底修复 #122）：
            // 多词空格查询在 matchPath == false 时绝不强行提升为全路径匹配；
            // 仅当显式开启 matchPath、含路径分隔符、含跨路径通配符或为取反排除词（仅作用于该子句自身）时开启。
            if (options.matchPath ||
                clause.hasPathSeparator ||
                clause.hasWildcard ||
                clause.isNegated) {
                clause.matchFullPath = true;
                m_requiresFullPath = true;
            }
        }
    }

    m_hasPureExtensionGroup = false;
    m_hasFolderOnlyFilter = false;
    for (const auto& grp : m_orGroups) {
        for (const auto& c : grp.clauses) {
            if (!c.isNegated && c.filterType == SearchFilterType::FolderOnly) {
                m_hasFolderOnlyFilter = true;
                break;
            }
        }
        if (m_hasFolderOnlyFilter) break;
    }
    if (m_orGroups.size() >= 2) {
        for (const auto& grp : m_orGroups) {
            if (grp.clauses.empty()) continue;
            bool allPureExt = true;
            for (const auto& c : grp.clauses) {
                if (!isPositivePureExtensionClause(c)) {
                    allPureExt = false;
                    break;
                }
            }
            if (allPureExt) {
                m_hasPureExtensionGroup = true;
                break;
            }
        }
    }

    m_separableGroupMask = 0;
    m_negatedSeparableGroupMask = 0;
    m_dirFileSatisfiedMask = 0;
    m_dirFolderSatisfiedMask = 0;
    m_slashDirPredicates.clear();
    m_slashPredicateMask = 0;
    m_fullySeparable = false;

    const size_t groupCount = std::min<size_t>(m_orGroups.size(), 64);
    for (size_t g = 0; g < groupCount; ++g) {
        const auto& group = m_orGroups[g];
        if (group.clauses.empty() || groupRequiresDiskStat(group)) {
            continue;
        }
        const uint64_t bit = (1ULL << g);
        if (group.clauses.size() == 1) {
            const auto& c = group.clauses[0];
            if (isClauseSeparableForDir(c)) {
                if (c.isNegated) {
                    if (c.filterType == SearchFilterType::None ||
                        c.filterType == SearchFilterType::Path ||
                        c.filterType == SearchFilterType::NoPinyin ||
                        c.filterType == SearchFilterType::CaseSensitive) {
                        m_separableGroupMask |= bit;
                        m_negatedSeparableGroupMask |= bit;
                    }
                } else {
                    m_separableGroupMask |= bit;
                    if (c.filterType != SearchFilterType::FolderOnly) {
                        m_dirFileSatisfiedMask |= bit;
                    }
                    if (c.filterType != SearchFilterType::FileOnly) {
                        m_dirFolderSatisfiedMask |= bit;
                    }
                }
            } else if (isClauseRecordLocalOnly(c)) {
                m_separableGroupMask |= bit;
            }
        } else {
            bool allPositiveSeparableOrLocal = true;
            bool hasSeparable = false;
            for (const auto& c : group.clauses) {
                if (c.isNegated) {
                    allPositiveSeparableOrLocal = false;
                    break;
                }
                if (isClauseSeparableForDir(c)) {
                    if (c.filterType == SearchFilterType::FolderOnly ||
                        c.filterType == SearchFilterType::FileOnly) {
                        // 多子句 OR 组共享单一 group bit，若包含仅限文件或仅限目录的路径子句，回退至逐子句精确匹配以防跨类型串位
                        allPositiveSeparableOrLocal = false;
                        break;
                    }
                    hasSeparable = true;
                } else if (!isClauseRecordLocalOnly(c)) {
                    allPositiveSeparableOrLocal = false;
                    break;
                }
            }
            if (allPositiveSeparableOrLocal) {
                m_separableGroupMask |= bit;
                if (hasSeparable) {
                    m_dirFileSatisfiedMask |= bit;
                    m_dirFolderSatisfiedMask |= bit;
                }
            }
        }
    }

    // `U-05`: Precompile slash-separated path fragment clauses (`A\B\C`, `gzml\user`, `*gzml*\*user*`,
    // `parent:src\service`, etc.) into ancestor directory bitmask predicates + leaf name
    // prefix/suffix/contains checks (with CJK Pinyin awareness) so non-matching records are rejected
    // in O(1) without `buildFullPath`.
    if (m_requiresFullPath) {
        size_t nextPredBit = groupCount;
        auto isAsciiAlphaCandidate = [](std::wstring_view s) noexcept {
            bool hasAlpha = false;
            for (wchar_t ch : s) {
                if (ch >= 0x80) return false;
                if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z')) {
                    hasAlpha = true;
                }
            }
            return hasAlpha;
        };

        auto allocDirPred = [&](DirSegMatchOp op,
                                std::wstring_view needle,
                                bool cs,
                                bool allowPy,
                                bool forcePy,
                                uint64_t& outMask) -> bool {
            if (needle.empty()) {
                return true;
            }
            const bool isDriveToken =
                needle.size() == 2 && std::iswalpha(needle[0]) && needle[1] == L':';
            const bool effectiveCs = isDriveToken ? false : cs;
            std::wstring storedNeedle = effectiveCs ? std::wstring(needle) : normalize(needle);
            const bool effectiveAllowPy =
                !effectiveCs && !isDriveToken && allowPy && isAsciiAlphaCandidate(storedNeedle);
            const bool effectiveForcePy = effectiveAllowPy && forcePy;
            for (const auto& existing : m_slashDirPredicates) {
                if (existing.op == op &&
                    existing.caseSensitive == effectiveCs &&
                    existing.allowPinyin == effectiveAllowPy &&
                    existing.forcePinyin == effectiveForcePy &&
                    existing.needle == storedNeedle) {
                    outMask |= (1ULL << existing.bitIndex);
                    return true;
                }
            }
            if (nextPredBit >= 64) {
                return false;
            }
            const uint8_t bitIdx = static_cast<uint8_t>(nextPredBit++);
            m_slashDirPredicates.push_back(DirSegmentPredicate{
                op,
                effectiveCs,
                effectiveAllowPy,
                effectiveForcePy,
                bitIdx,
                std::move(storedNeedle),
            });
            const uint64_t bitMask = (1ULL << bitIdx);
            m_slashPredicateMask |= bitMask;
            outMask |= bitMask;
            return true;
        };

        auto splitBackslashSegments = [](std::wstring_view pat) {
            std::vector<std::wstring_view> segs;
            segs.reserve(4);
            size_t start = 0;
            while (true) {
                const size_t pos = pat.find(L'\\', start);
                if (pos == std::wstring_view::npos) {
                    segs.push_back(pat.substr(start));
                    break;
                }
                segs.push_back(pat.substr(start, pos - start));
                start = pos + 1;
            }
            return segs;
        };

        auto extractWildcardFreeRuns = [](std::wstring_view seg) {
            std::vector<std::wstring_view> runs;
            size_t i = 0;
            while (i < seg.size()) {
                while (i < seg.size() && (seg[i] == L'*' || seg[i] == L'?')) ++i;
                const size_t start = i;
                while (i < seg.size() && seg[i] != L'*' && seg[i] != L'?') ++i;
                if (i > start) {
                    runs.push_back(seg.substr(start, i - start));
                }
            }
            return runs;
        };

        auto extractLongestWildcardFreeRun = [&](std::wstring_view seg) -> std::wstring_view {
            std::wstring_view best{};
            for (std::wstring_view run : extractWildcardFreeRuns(seg)) {
                if (run.size() > best.size()) {
                    best = run;
                }
            }
            return best;
        };

        for (auto& group : m_orGroups) {
            for (auto& clause : group.clauses) {
                const bool effCs =
                    m_caseSensitive || (clause.filterType == SearchFilterType::CaseSensitive);
                const std::wstring_view effPat = effCs
                    ? std::wstring_view(clause.rawPattern)
                    : std::wstring_view(clause.pattern);
                const bool clauseForcePy = (clause.filterType == SearchFilterType::PinyinOnly);
                const bool clauseAllowPy =
                    !effCs &&
                    clause.filterType != SearchFilterType::NoPinyin &&
                    clause.filterType != SearchFilterType::CaseSensitive &&
                    (m_pinyinEnabled || clauseForcePy);

                if (clause.filterType == SearchFilterType::Parent &&
                    !clause.parentDriveRootOnly &&
                    !effPat.empty() && effPat.find(L'/') == std::wstring_view::npos) {
                    if (!clause.hasWildcard) {
                        if (effPat.find(L'\\') == std::wstring_view::npos) {
                            uint64_t mask = 0;
                            if (allocDirPred(DirSegMatchOp::Contains, effPat, effCs, clauseAllowPy, clauseForcePy, mask) && mask != 0) {
                                clause.hasSlashPreFilter = true;
                                clause.slashAllowBranchA = true;
                                clause.slashAllowBranchB = false;
                                clause.slashBranchADirMask = mask;
                                clause.slashLeafCaseSensitive = effCs;
                            }
                        } else {
                            const auto segs = splitBackslashSegments(effPat);
                            bool validMiddle = segs.size() >= 2;
                            for (size_t i = 1; validMiddle && i + 1 < segs.size(); ++i) {
                                if (segs[i].empty()) validMiddle = false;
                            }
                            if (validMiddle) {
                                uint64_t mask = 0;
                                bool ok = allocDirPred(DirSegMatchOp::Suffix, segs.front(), effCs, clauseAllowPy, clauseForcePy, mask);
                                for (size_t i = 1; ok && i + 1 < segs.size(); ++i) {
                                    ok = allocDirPred(DirSegMatchOp::Exact, segs[i], effCs, clauseAllowPy, clauseForcePy, mask);
                                }
                                if (ok) {
                                    ok = allocDirPred(DirSegMatchOp::Prefix, segs.back(), effCs, clauseAllowPy, clauseForcePy, mask);
                                }
                                if (ok && mask != 0) {
                                    clause.hasSlashPreFilter = true;
                                    clause.slashAllowBranchA = true;
                                    clause.slashAllowBranchB = false;
                                    clause.slashBranchADirMask = mask;
                                    clause.slashLeafCaseSensitive = effCs;
                                }
                            }
                        }
                    } else {
                        uint64_t mask = 0;
                        bool ok = true;
                        for (std::wstring_view seg : splitBackslashSegments(effPat)) {
                            for (std::wstring_view run : extractWildcardFreeRuns(seg)) {
                                if (!ok) break;
                                ok = allocDirPred(DirSegMatchOp::Contains, run, effCs, clauseAllowPy, clauseForcePy, mask);
                            }
                            if (!ok) break;
                        }
                        if (ok && mask != 0) {
                            clause.hasSlashPreFilter = true;
                            clause.slashAllowBranchA = true;
                            clause.slashAllowBranchB = false;
                            clause.slashBranchADirMask = mask;
                            clause.slashLeafCaseSensitive = effCs;
                        }
                    }
                    continue;
                }

                const bool supportsSlashPath =
                    clause.hasPathSeparator &&
                    (clause.filterType == SearchFilterType::None ||
                     clause.filterType == SearchFilterType::Path ||
                     clause.filterType == SearchFilterType::FileOnly ||
                     clause.filterType == SearchFilterType::FolderOnly ||
                     clause.filterType == SearchFilterType::PinyinOnly ||
                     clause.filterType == SearchFilterType::NoPinyin ||
                     clause.filterType == SearchFilterType::CaseSensitive);
                if (!supportsSlashPath ||
                    effPat.find(L'\\') == std::wstring_view::npos ||
                    effPat.find(L'/') != std::wstring_view::npos) {
                    continue;
                }

                const auto segs = splitBackslashSegments(effPat);
                if (segs.size() < 2) {
                    continue;
                }

                if (!clause.hasWildcard) {
                    bool validMiddle = true;
                    for (size_t i = 1; i + 1 < segs.size(); ++i) {
                        if (segs[i].empty()) {
                            validMiddle = false;
                            break;
                        }
                    }
                    if (!validMiddle) {
                        continue;
                    }
                    uint64_t prefixMask = 0;
                    bool ok = allocDirPred(DirSegMatchOp::Suffix, segs.front(), effCs, clauseAllowPy, clauseForcePy, prefixMask);
                    for (size_t i = 1; ok && i + 1 < segs.size(); ++i) {
                        ok = allocDirPred(DirSegMatchOp::Exact, segs[i], effCs, clauseAllowPy, clauseForcePy, prefixMask);
                    }
                    uint64_t branchAMask = prefixMask;
                    if (ok && !segs.back().empty()) {
                        ok = allocDirPred(DirSegMatchOp::Prefix, segs.back(), effCs, clauseAllowPy, clauseForcePy, branchAMask);
                    }
                    if (ok) {
                        clause.hasSlashPreFilter = true;
                        clause.slashAllowBranchA = true;
                        clause.slashAllowBranchB = true;
                        clause.slashBranchADirMask = branchAMask;
                        clause.slashBranchBDirMask = prefixMask;
                        clause.slashLeafPrefix = std::wstring(segs.back());
                        clause.slashLeafCaseSensitive = effCs;
                        clause.slashLeafAllowPinyin = clauseAllowPy && isAsciiAlphaCandidate(segs.back());
                    }
                } else {
                    uint64_t prefixMask = 0;
                    bool ok = true;
                    for (size_t i = 0; ok && i + 1 < segs.size(); ++i) {
                        if (segs[i].empty()) continue;
                        if (segs[i].find_first_of(L"*?") == std::wstring_view::npos) {
                            ok = allocDirPred(
                                i == 0 ? DirSegMatchOp::Suffix : DirSegMatchOp::Exact,
                                segs[i], effCs, clauseAllowPy, clauseForcePy, prefixMask);
                        } else {
                            for (std::wstring_view run : extractWildcardFreeRuns(segs[i])) {
                                if (!ok) break;
                                ok = allocDirPred(
                                    DirSegMatchOp::Contains,
                                    run, effCs, clauseAllowPy, clauseForcePy, prefixMask);
                            }
                        }
                    }
                    const std::wstring_view lastSeg = segs.back();
                    const size_t lastWild = lastSeg.find_last_of(L"*?");
                    const std::wstring_view tailLit = (lastWild == std::wstring_view::npos)
                        ? lastSeg
                        : lastSeg.substr(lastWild + 1);
                    const std::wstring_view coreLit = extractLongestWildcardFreeRun(lastSeg);
                    const bool endsWithStar = !lastSeg.empty() && lastSeg.back() == L'*';

                    if (ok && endsWithStar && !coreLit.empty()) {
                        uint64_t branchAMask = prefixMask;
                        const bool branchAOk = allocDirPred(
                            DirSegMatchOp::Contains, coreLit, effCs, clauseAllowPy, clauseForcePy, branchAMask);
                        if (branchAOk) {
                            clause.hasSlashPreFilter = true;
                            clause.slashAllowBranchA = true;
                            clause.slashAllowBranchB = true;
                            clause.slashBranchADirMask = branchAMask;
                            clause.slashBranchBDirMask = prefixMask;
                            clause.slashLeafContains = std::wstring(coreLit);
                            clause.slashLeafSuffix = std::wstring(tailLit);
                            clause.slashLeafCaseSensitive = effCs;
                            clause.slashLeafAllowPinyin = clauseAllowPy && isAsciiAlphaCandidate(coreLit);
                        }
                    } else if (ok && (prefixMask != 0 || !tailLit.empty() || !coreLit.empty())) {
                        clause.hasSlashPreFilter = true;
                        clause.slashAllowBranchA = false;
                        clause.slashAllowBranchB = true;
                        clause.slashBranchBDirMask = prefixMask;
                        clause.slashLeafContains = std::wstring(coreLit);
                        clause.slashLeafSuffix = std::wstring(tailLit);
                        clause.slashLeafCaseSensitive = effCs;
                        clause.slashLeafAllowPinyin = clauseAllowPy &&
                            (isAsciiAlphaCandidate(coreLit) || isAsciiAlphaCandidate(tailLit));
                    }
                }
            }
        }
    }

    if (!m_orGroups.empty() && m_orGroups.size() <= 64) {
        bool allSep = true;
        for (size_t g = 0; g < m_orGroups.size(); ++g) {
            if (groupRequiresDiskStat(m_orGroups[g]) || ((m_separableGroupMask >> g) & 1ULL) == 0) {
                allSep = false;
                break;
            }
        }
        m_fullySeparable = allSep;
    }
}

SearchExpression SearchExpression::parse(const std::wstring& query, const SearchParseOptions& options) {
    std::wstring workingQuery = expandEnvStrings(query);
    SearchExpression expr;
    expr.m_rawQuery = query;
    expr.m_normalizedQuery = normalize(workingQuery);
    expr.m_pinyinEnabled = options.pinyinEnabled;
    expr.m_caseSensitive = options.caseSensitive;

    std::vector<RawQueryToken> rawTokens = tokenizeRawQuery(workingQuery);

    // 含空格裸路径前缀智能贪婪合并（真实磁盘目录优先 + 离线反斜杠路径段语法兜底）
    coalesceUnquotedSpacePathTokens(rawTokens);

    // 展开非引号、非 ext:/regex: 词元中的紧凑管道符 '|' (如 "苏州|无锡" 或 "folder:A|B")
    {
        auto isInternalPipePrefix = [](const std::wstring& s) noexcept {
            std::wstring_view sv(s);
            if (!sv.empty() && sv.front() == L'!') sv.remove_prefix(1);
            auto startsWithI = [](std::wstring_view text, std::wstring_view prefix) noexcept {
                if (text.size() < prefix.size()) return false;
                for (size_t k = 0; k < prefix.size(); ++k) {
                    if (std::towlower(text[k]) != prefix[k]) return false;
                }
                return true;
            };
            return startsWithI(sv, L"ext:") || startsWithI(sv, L"regex:") || startsWithI(sv, L"r:");
        };

        std::vector<RawQueryToken> expandedTokens;
        expandedTokens.reserve(rawTokens.size());
        for (auto& tok : rawTokens) {
            const bool isWildcardList =
                tok.text.starts_with(L"*.") &&
                (tok.text.find(L';') != std::wstring::npos || tok.text.find(L',') != std::wstring::npos);
            if (tok.quotedLiteral || tok.text == L"|" ||
                (tok.text.find(L'|') == std::wstring::npos && !isWildcardList) ||
                isInternalPipePrefix(tok.text)) {
                expandedTokens.push_back(std::move(tok));
                continue;
            }
            size_t segStart = 0;
            bool inQuotes = false;
            for (size_t pos = 0; pos < tok.text.size(); ++pos) {
                const wchar_t ch = tok.text[pos];
                if (ch == L'"') {
                    inQuotes = !inQuotes;
                } else if (!inQuotes && (ch == L'|' || (isWildcardList && (ch == L';' || ch == L',')))) {
                    if (pos > segStart) {
                        expandedTokens.push_back(RawQueryToken{tok.text.substr(segStart, pos - segStart), false});
                    }
                    expandedTokens.push_back(RawQueryToken{L"|", false});
                    segStart = pos + 1;
                }
            }
            if (segStart < tok.text.size()) {
                expandedTokens.push_back(RawQueryToken{tok.text.substr(segStart), false});
            }
        }
        rawTokens = std::move(expandedTokens);
    }

    // 展开紧贴分类语义宏的关键词（如 `doc:合同`、`文档：合同`、`code:update` -> `doc:` + `合同`），
    // 同时保持独立分类宏 `doc: 合同` 与 `!doc:` 取反语义完全一致。
    {
        std::vector<RawQueryToken> splitMacroTokens;
        splitMacroTokens.reserve(rawTokens.size());
        for (auto& tok : rawTokens) {
            if (!tok.quotedLiteral && !tok.text.empty()) {
                std::wstring normalized = tok.text;
                normalizeFullwidthOperatorColon(normalized);
                const bool hasNeg = normalized.front() == L'!';
                const std::wstring_view body = hasNeg ? std::wstring_view(normalized).substr(1) : std::wstring_view(normalized);
                size_t macroLen = 0;
                if (matchCategoryMacroToken(body, macroLen) != nullptr && macroLen < body.size()) {
                    std::wstring macroPart;
                    if (hasNeg) macroPart.push_back(L'!');
                    macroPart.append(body.substr(0, macroLen));
                    std::wstring remainder(body.substr(macroLen));
                    splitMacroTokens.push_back(RawQueryToken{std::move(macroPart), false});
                    if (!remainder.empty()) {
                        const bool remQuoted = remainder.size() >= 2 && remainder.front() == L'"' && remainder.back() == L'"';
                        if (remQuoted) {
                            stripOuterQuotes(remainder);
                        }
                        splitMacroTokens.push_back(RawQueryToken{std::move(remainder), remQuoted});
                    }
                    continue;
                }
            }
            splitMacroTokens.push_back(std::move(tok));
        }
        rawTokens = std::move(splitMacroTokens);
    }

    bool nextIsOr = false;
    bool inContentMode = false;
    bool awaitingContentOperand = false;

    auto appendContentTerm = [&](const std::wstring& term) {
        if (term.empty()) return;
        expr.m_contentTerms.push_back(term);
        if (expr.m_contentQuery.empty()) {
            expr.m_contentQuery = term;
        } else {
            expr.m_contentQuery += L" " + term;
        }
    };

    for (size_t idx = 0; idx < rawTokens.size(); ++idx) {
        const auto& rawTok = rawTokens[idx];
        const auto& token = rawTok.text;
        if (!rawTok.quotedLiteral && (token == L"|" || token == L"OR" || token == L"or")) {
            nextIsOr = true;
            inContentMode = false;
            awaitingContentOperand = false;
            continue;
        }
        const std::wstring lowerToken = normalize(token);
        if (!rawTok.quotedLiteral && (lowerToken.starts_with(L"sort:") || lowerToken.starts_with(L"orderby:"))) {
            continue;
        }

        SearchClause clause = parseSingleToken(rawTok, options);
        if (clause.filterType == SearchFilterType::Content) {
            inContentMode = true;
            expr.m_hasContentFilter = true;
            if (!clause.rawPattern.empty()) {
                appendContentTerm(clause.rawPattern);
                awaitingContentOperand = false;
            } else {
                // Space after colon (e.g. "content: 合同" or "内容: 合同"): absorb the next plain operand
                awaitingContentOperand = true;
            }
        } else if (inContentMode && clause.filterType == SearchFilterType::None && !clause.isNegated &&
                   (awaitingContentOperand ||
                    (token.find(L'\\') == std::wstring::npos && !clause.hasWildcard))) {
            // Absorb plain non-operator words following content: (e.g. "content: 架构", "content:星云 部署手册")
            appendContentTerm(token);
            clause.rawPattern = token;
            clause.pattern = normalize(token);
            clause.filterType = SearchFilterType::Content;
            awaitingContentOperand = false;
        } else {
            if (clause.filterType != SearchFilterType::None && !awaitingContentOperand) {
                inContentMode = false;
            }
        }

        // 收集用于文件名相关性排序的纯净关键词（剥离 ext:/size:/dm:/c: 等过滤算子）
        if (!clause.isNegated && !clause.pattern.empty() && !clause.hasWildcard &&
            clause.pattern.find(L'\\') == std::wstring::npos &&
            clause.pattern.find(L'/') == std::wstring::npos &&
            (clause.filterType == SearchFilterType::None ||
             clause.filterType == SearchFilterType::FileOnly ||
             clause.filterType == SearchFilterType::FolderOnly ||
             clause.filterType == SearchFilterType::Exact ||
             clause.filterType == SearchFilterType::CaseSensitive ||
             clause.filterType == SearchFilterType::PinyinOnly ||
             clause.filterType == SearchFilterType::NoPinyin)) {
            if (!expr.m_rankingQuery.empty()) {
                expr.m_rankingQuery += L' ';
            }
            expr.m_rankingQuery += clause.pattern;
            expr.m_rankingTerms.push_back(clause.pattern);
        }

        if (nextIsOr && !expr.m_orGroups.empty()) {
            expr.m_orGroups.back().clauses.push_back(std::move(clause));
            nextIsOr = false;
        } else {
            SearchOrGroup newGroup;
            newGroup.clauses.push_back(std::move(clause));
            expr.m_orGroups.push_back(std::move(newGroup));
            nextIsOr = false;
        }
    }

    // 互斥后缀智能并集归并 (Smart Multi-Extension Union Coalescing):
    // 当用户输入空格分隔的多个正向纯后缀词元（如 "*.log *.txt"、"同心 *.log *.txt" 或 "ext:log ext:txt"）时，
    // 由于单个文件末尾不可能同时拥有两个互斥后缀（AND 交集恒为空集），自动将其归并入同一 OR 组 (*.log | *.txt)。
    if (expr.m_orGroups.size() >= 2) {
        size_t firstPureExtGroup = std::wstring::npos;
        std::vector<SearchOrGroup> coalescedGroups;
        coalescedGroups.reserve(expr.m_orGroups.size());
        for (auto& grp : expr.m_orGroups) {
            const bool isSinglePureExt =
                (grp.clauses.size() == 1) && isPositivePureExtensionClause(grp.clauses[0]);
            if (isSinglePureExt) {
                if (firstPureExtGroup == std::wstring::npos) {
                    firstPureExtGroup = coalescedGroups.size();
                    coalescedGroups.push_back(std::move(grp));
                } else {
                    coalescedGroups[firstPureExtGroup].clauses.push_back(std::move(grp.clauses[0]));
                }
            } else {
                coalescedGroups.push_back(std::move(grp));
            }
        }
        expr.m_orGroups = std::move(coalescedGroups);
    }

    expr.recomputePathRequirement(options);

    // 提取斜杠路径子句的末尾非通配目标名提示（例如 gzml\user -> "user"），使目标文件夹本身及相关主干名优先排前
    if (expr.m_rankingQuery.empty()) {
        for (const auto& grp : expr.m_orGroups) {
            for (const auto& c : grp.clauses) {
                if (!c.isNegated && c.hasPathSeparator && !c.hasWildcard && !c.pattern.empty()) {
                    const size_t lastSlash = c.pattern.rfind(L'\\');
                    if (lastSlash != std::wstring::npos && lastSlash + 1 < c.pattern.size()) {
                        expr.m_slashLeafRankHint = c.pattern.substr(lastSlash + 1);
                        break;
                    }
                }
            }
            if (!expr.m_slashLeafRankHint.empty()) break;
        }
    }

    const std::wstring& effectiveRankBasis = expr.m_rankingQuery.empty() ? expr.m_normalizedQuery : expr.m_rankingQuery;
    expr.m_isAsciiQuery = !effectiveRankBasis.empty() &&
        std::all_of(effectiveRankBasis.begin(), effectiveRankBasis.end(),
                    [](wchar_t c) { return static_cast<unsigned int>(c) < 128; });
    if (expr.m_isAsciiQuery) {
        expr.m_cleanAsciiQuery.reserve(effectiveRankBasis.size());
        for (wchar_t ch : effectiveRankBasis) {
            if (ch != L'\'') expr.m_cleanAsciiQuery.push_back(ch);
        }
    }

    return expr;
}

ContentSearchPlan SearchExpression::buildContentPlan(
    const std::wstring& query,
    bool implicitContentMode,
    const SearchParseOptions& options
) {
    ContentSearchPlan plan;
    SearchExpression expr = SearchExpression::parse(query, options);
    plan.caseSensitive = options.caseSensitive;

    if (expr.hasContentFilter()) {
        plan.hasExplicitContentSyntax = true;
        plan.contentTerms = expr.getContentTerms();
        plan.fileFilterExpr = std::move(expr);
        return plan;
    }

    if (!implicitContentMode) {
        plan.fileFilterExpr = std::move(expr);
        return plan;
    }

    // Implicit content mode (searchMode == "content" or content leg of "both" without explicit content: prefix):
    // Keep file-scope filters (ext:, Drive, Path, Parent, Size, DateModified, FileOnly, FolderOnly, Regex, Exact,
    // wildcards like *.pdf, and negated exclusions like !temp / !node_modules) as candidate file filters, while
    // converting plain positive free terms / quoted phrases into contentTerms for document body matching.
    expr.m_hasContentFilter = true;
    expr.m_contentQuery.clear();
    expr.m_contentTerms.clear();

    for (auto& group : expr.m_orGroups) {
        for (auto& clause : group.clauses) {
            const bool isPlainFreeTerm =
                !clause.isNegated &&
                !clause.hasWildcard &&
                clause.rawPattern.find(L'\\') == std::wstring::npos &&
                (clause.filterType == SearchFilterType::None ||
                 clause.filterType == SearchFilterType::CaseSensitive ||
                 clause.filterType == SearchFilterType::PinyinOnly ||
                 clause.filterType == SearchFilterType::NoPinyin);

            if (isPlainFreeTerm) {
                if (clause.filterType == SearchFilterType::CaseSensitive) {
                    plan.caseSensitive = true;
                }
                if (!clause.rawPattern.empty()) {
                    plan.contentTerms.push_back(clause.rawPattern);
                    expr.m_contentTerms.push_back(clause.rawPattern);
                    if (expr.m_contentQuery.empty()) {
                        expr.m_contentQuery = clause.rawPattern;
                    } else {
                        expr.m_contentQuery += L" " + clause.rawPattern;
                    }
                }
                clause.filterType = SearchFilterType::Content;
            }
        }
    }

    expr.recomputePathRequirement(options);
    plan.fileFilterExpr = std::move(expr);
    return plan;
}

namespace {

inline bool containsIgnoreCase(std::wstring_view haystack, std::wstring_view needle) noexcept {
    if (needle.empty()) return true;
    if (haystack.size() < needle.size()) return false;
    const size_t maxPos = haystack.size() - needle.size();
    const wchar_t firstNeedle = fastTowLower(needle[0]);
    if (isCaselessWideChar(firstNeedle)) {
        size_t pos = haystack.find(firstNeedle);
        while (pos != std::wstring_view::npos && pos <= maxPos) {
            bool match = true;
            for (size_t j = 1; j < needle.size(); ++j) {
                if (fastTowLower(haystack[pos + j]) != fastTowLower(needle[j])) {
                    match = false;
                    break;
                }
            }
            if (match) return true;
            pos = haystack.find(firstNeedle, pos + 1);
        }
        return false;
    }
    for (size_t i = 0; i <= maxPos; ++i) {
        if (fastTowLower(haystack[i]) == firstNeedle) {
            bool match = true;
            for (size_t j = 1; j < needle.size(); ++j) {
                if (fastTowLower(haystack[i + j]) != fastTowLower(needle[j])) {
                    match = false;
                    break;
                }
            }
            if (match) return true;
        }
    }
    return false;
}

inline bool equalsIgnoreCase(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (fastTowLower(a[i]) != fastTowLower(b[i])) return false;
    }
    return true;
}

inline bool startsWithIgnoreCase(std::wstring_view str, std::wstring_view prefix) noexcept {
    if (str.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (fastTowLower(str[i]) != fastTowLower(prefix[i])) return false;
    }
    return true;
}

bool matchTextSegment(std::wstring_view text, std::wstring_view normalizedText,
                      const SearchClause& clause, bool caseSensitive) {
    if (clause.hasWildcard && isPureSuffixWildcardPattern(clause.rawPattern)) {
        if (caseSensitive) {
            const std::wstring_view suffix = std::wstring_view(clause.rawPattern).substr(1);
            return text.size() >= suffix.size() &&
                   text.substr(text.size() - suffix.size()) == suffix;
        }
        const std::wstring_view target = normalizedText.empty() ? text : normalizedText;
        const std::wstring_view suffix = std::wstring_view(clause.pattern).substr(1);
        return target.size() >= suffix.size() &&
               equalsIgnoreCase(target.substr(target.size() - suffix.size()), suffix);
    }
    if (caseSensitive) {
        return clause.hasWildcard
            ? SearchExpression::matchWildcard(clause.rawPattern, text, true)
            : (text.find(clause.rawPattern) != std::wstring_view::npos);
    }
    const std::wstring_view target = normalizedText.empty() ? text : normalizedText;
    if (clause.hasWildcard) {
        return SearchExpression::matchWildcard(clause.pattern, target, false);
    }
    if (clause.isCaselessPattern) {
        return target.find(clause.pattern) != std::wstring_view::npos;
    }
    return containsIgnoreCase(target, clause.pattern);
}

inline bool startsWithText(std::wstring_view str, std::wstring_view prefix, bool caseSensitive) noexcept {
    if (str.size() < prefix.size()) return false;
    return caseSensitive
        ? (str.substr(0, prefix.size()) == prefix)
        : startsWithIgnoreCase(str, prefix);
}

inline bool endsWithText(std::wstring_view str, std::wstring_view suffix, bool caseSensitive) noexcept {
    if (str.size() < suffix.size()) return false;
    const std::wstring_view tail = str.substr(str.size() - suffix.size());
    return caseSensitive ? (tail == suffix) : equalsIgnoreCase(tail, suffix);
}

inline bool textHasCjkOrHighBmp(std::wstring_view text) noexcept {
    for (wchar_t ch : text) {
        if (static_cast<uint16_t>(ch) >= 0x3400) {
            return true;
        }
    }
    return false;
}

inline bool textHasCjkIdeograph(std::wstring_view text) noexcept {
    for (wchar_t ch : text) {
        const auto code = static_cast<uint16_t>(ch);
        if ((code >= 0x4E00 && code <= 0x9FFF) || (code >= 0x3400 && code <= 0x4DBF)) {
            return true;
        }
    }
    return false;
}

inline bool recordSupportsPinyinFallback(std::wstring_view rawName, std::wstring_view pyInit) noexcept {
    if (rawName.empty()) return false;
    if (!pyInit.empty()) {
        return pyInit.data() != rawName.data();
    }
    return textHasCjkIdeograph(rawName);
}

inline bool patternHasAsciiLowerAlpha(std::wstring_view pat) noexcept {
    for (wchar_t ch : pat) {
        if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z')) {
            return true;
        }
    }
    return false;
}

inline std::wstring stripAsciiApostrophes(std::wstring_view pat) {
    std::wstring out;
    out.reserve(pat.size());
    for (wchar_t ch : pat) {
        if (ch != L'\'') {
            out.push_back(fastTowLower(ch));
        }
    }
    return out;
}

void buildDualPinyinForms(std::wstring_view text, std::wstring& outPyInit, std::wstring& outPyFull) {
    outPyInit.clear();
    outPyFull.clear();
    outPyInit.reserve(text.size());
    outPyFull.reserve(text.size() * 3);
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t ch = text[i];
        if (ch <= 0x7F) {
            const wchar_t low = fastTowLower(ch);
            outPyInit.push_back(low);
            outPyFull.push_back(low);
            continue;
        }
        if (ch >= static_cast<wchar_t>(0xD800) && ch <= static_cast<wchar_t>(0xDBFF) &&
            i + 1 < text.size() &&
            text[i + 1] >= static_cast<wchar_t>(0xDC00) && text[i + 1] <= static_cast<wchar_t>(0xDFFF)) {
            const wchar_t lo = text[++i];
            outPyInit.push_back(ch);
            outPyInit.push_back(lo);
            outPyFull.push_back(ch);
            outPyFull.push_back(lo);
            continue;
        }
        const char* py = PinyinEngine::LookupSyllableAscii(ch);
        if (py != nullptr && py[0] != '\0') {
            outPyInit.push_back(static_cast<wchar_t>(static_cast<unsigned char>(py[0])));
            while (*py) {
                outPyFull.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*py++)));
            }
        } else {
            const wchar_t low = fastTowLower(ch);
            outPyInit.push_back(low);
            outPyFull.push_back(low);
        }
    }
}

struct MultiRepSegment {
    std::wstring raw;
    std::wstring pyInit;
    std::wstring pyFull;
    bool hasPinyin = false;
};

inline bool segMatchesExact(const MultiRepSegment& seg, std::wstring_view pat) noexcept {
    if (equalsIgnoreCase(seg.raw, pat)) return true;
    return seg.hasPinyin && (equalsIgnoreCase(seg.pyInit, pat) || equalsIgnoreCase(seg.pyFull, pat));
}

inline bool segMatchesPrefix(const MultiRepSegment& seg, std::wstring_view pat) noexcept {
    if (startsWithIgnoreCase(seg.raw, pat)) return true;
    return seg.hasPinyin && (startsWithIgnoreCase(seg.pyInit, pat) || startsWithIgnoreCase(seg.pyFull, pat));
}

inline bool segMatchesSuffix(const MultiRepSegment& seg, std::wstring_view pat) noexcept {
    if (endsWithText(seg.raw, pat, false)) return true;
    return seg.hasPinyin && (endsWithText(seg.pyInit, pat, false) || endsWithText(seg.pyFull, pat, false));
}

inline bool segMatchesContains(const MultiRepSegment& seg, std::wstring_view pat) noexcept {
    if (containsIgnoreCase(seg.raw, pat)) return true;
    return seg.hasPinyin && (containsIgnoreCase(seg.pyInit, pat) || containsIgnoreCase(seg.pyFull, pat));
}

inline bool segMatchesWildcard(const MultiRepSegment& seg, std::wstring_view pat) noexcept {
    if (SearchExpression::matchWildcard(pat, seg.raw, false)) return true;
    return seg.hasPinyin &&
           (SearchExpression::matchWildcard(pat, seg.pyInit, false) ||
            SearchExpression::matchWildcard(pat, seg.pyFull, false));
}

bool matchMultiRepPathSegments(std::wstring_view slashNormPath,
                               std::wstring_view cleanPat,
                               bool hasWildcard,
                               bool exactWholePath = false) {
    if (slashNormPath.empty() || cleanPat.empty()) return false;

    std::vector<MultiRepSegment> segs;
    segs.reserve(10);
    {
        size_t start = 0;
        while (true) {
            const size_t pos = slashNormPath.find(L'\\', start);
            const std::wstring_view slice = (pos == std::wstring_view::npos)
                ? slashNormPath.substr(start)
                : slashNormPath.substr(start, pos - start);
            MultiRepSegment item;
            item.raw.assign(slice.data(), slice.size());
            if (textHasCjkOrHighBmp(slice)) {
                item.hasPinyin = true;
                buildDualPinyinForms(slice, item.pyInit, item.pyFull);
            }
            segs.push_back(std::move(item));
            if (pos == std::wstring_view::npos) break;
            start = pos + 1;
        }
    }

    std::vector<std::wstring_view> patSegs;
    patSegs.reserve(6);
    {
        size_t start = 0;
        while (true) {
            const size_t pos = cleanPat.find(L'\\', start);
            if (pos == std::wstring_view::npos) {
                patSegs.push_back(cleanPat.substr(start));
                break;
            }
            patSegs.push_back(cleanPat.substr(start, pos - start));
            start = pos + 1;
        }
    }

    const size_t N = segs.size();
    const size_t M = patSegs.size();

    if (!hasWildcard) {
        if (exactWholePath) {
            if (N != M) return false;
            for (size_t k = 0; k < M; ++k) {
                if (!segMatchesExact(segs[k], patSegs[k])) return false;
            }
            return true;
        }
        if (M == 1) {
            for (const auto& s : segs) {
                if (segMatchesContains(s, patSegs[0])) return true;
            }
            return false;
        }
        if (N < M) return false;
        for (size_t start = 0; start + M <= N; ++start) {
            if (!patSegs.front().empty() && !segMatchesSuffix(segs[start], patSegs.front())) {
                continue;
            }
            bool midOk = true;
            for (size_t k = 1; k + 1 < M; ++k) {
                if (!segMatchesExact(segs[start + k], patSegs[k])) {
                    midOk = false;
                    break;
                }
            }
            if (!midOk) continue;
            if (!patSegs.back().empty() && !segMatchesPrefix(segs[start + M - 1], patSegs.back())) {
                continue;
            }
            return true;
        }
        return false;
    }

    // Wildcard multi-segment DP with memoization (supports '*' spanning across '\')
    if (M > 32 || N > 128) return false;
    std::vector<uint8_t> memo((M + 1) * (N + 1), 0); // 0=unvisited, 1=false, 2=true

    auto extractInnerLiterals = [](std::wstring_view pSeg, size_t firstStar, size_t lastStar) {
        std::vector<std::wstring_view> inner;
        if (lastStar <= firstStar + 1) return inner;
        const std::wstring_view mid = pSeg.substr(firstStar + 1, lastStar - firstStar - 1);
        size_t i = 0;
        while (i < mid.size()) {
            while (i < mid.size() && mid[i] == L'*') ++i;
            const size_t st = i;
            while (i < mid.size() && mid[i] != L'*') ++i;
            if (i > st) inner.push_back(mid.substr(st, i - st));
        }
        return inner;
    };

    auto segContainsWildcardToken = [](const MultiRepSegment& s, std::wstring_view tok) noexcept {
        if (tok.find(L'?') == std::wstring_view::npos) {
            return segMatchesContains(s, tok);
        }
        std::wstring wrapped;
        wrapped.reserve(tok.size() + 2);
        wrapped.push_back(L'*');
        wrapped.append(tok);
        wrapped.push_back(L'*');
        return segMatchesWildcard(s, wrapped);
    };

    auto dfs = [&](auto& self, size_t pIdx, size_t sIdx) -> bool {
        if (pIdx == M && sIdx == N) return true;
        if (pIdx == M || sIdx == N) return false;
        uint8_t& cell = memo[pIdx * (N + 1) + sIdx];
        if (cell != 0) return cell == 2;

        const std::wstring_view pSeg = patSegs[pIdx];
        if (segMatchesWildcard(segs[sIdx], pSeg) && self(self, pIdx + 1, sIdx + 1)) {
            cell = 2;
            return true;
        }

        const size_t firstStar = pSeg.find(L'*');
        if (firstStar != std::wstring_view::npos) {
            const size_t lastStar = pSeg.rfind(L'*');
            const std::wstring_view headPat = pSeg.substr(0, firstStar + 1);
            const std::wstring_view tailPat = pSeg.substr(lastStar);
            if (segMatchesWildcard(segs[sIdx], headPat)) {
                const auto innerToks = extractInnerLiterals(pSeg, firstStar, lastStar);
                size_t matchedInner = 0;
                // Check if inner tokens already appear in sIdx (after head prefix if headPat == "*")
                if (firstStar == 0) {
                    while (matchedInner < innerToks.size() &&
                           segContainsWildcardToken(segs[sIdx], innerToks[matchedInner])) {
                        ++matchedInner;
                    }
                }
                for (size_t sEnd = sIdx + 1; sEnd < N; ++sEnd) {
                    if (sEnd > sIdx + 1) {
                        while (matchedInner < innerToks.size() &&
                               segContainsWildcardToken(segs[sEnd - 1], innerToks[matchedInner])) {
                            ++matchedInner;
                        }
                    }
                    size_t totalMatchedWithTail = matchedInner;
                    if (lastStar + 1 == pSeg.size()) {
                        while (totalMatchedWithTail < innerToks.size() &&
                               segContainsWildcardToken(segs[sEnd], innerToks[totalMatchedWithTail])) {
                            ++totalMatchedWithTail;
                        }
                    }
                    if (totalMatchedWithTail == innerToks.size() &&
                        segMatchesWildcard(segs[sEnd], tailPat) &&
                        self(self, pIdx + 1, sEnd + 1)) {
                        cell = 2;
                        return true;
                    }
                }
            }
        }

        cell = 1;
        return false;
    };

    return dfs(dfs, 0, 0);
}

bool matchPathSegment(std::wstring_view fullPath,
                      const SearchClause& clause,
                      bool caseSensitive,
                      bool allowPinyin = false) {
    if (fullPath.empty()) return false;
    const bool hasForwardSlash = fullPath.find(L'/') != std::wstring_view::npos;
    if (!caseSensitive && !hasForwardSlash) {
        bool literalHit = false;
        if (clause.hasWildcard) {
            literalHit = SearchExpression::matchWildcard(clause.pattern, fullPath, false);
        } else if (clause.isCaselessPattern) {
            literalHit = fullPath.find(clause.pattern) != std::wstring_view::npos;
        } else {
            literalHit = containsIgnoreCase(fullPath, clause.pattern);
        }
        if (literalHit) return true;
    } else {
        std::wstring slashNormPath = normalizePathSeparators(fullPath);
        if (caseSensitive) {
            std::wstring pat = clause.rawPattern;
            if (slashNormPath.size() >= 2 && std::iswalpha(slashNormPath[0]) && slashNormPath[1] == L':' &&
                pat.size() >= 2 && std::iswalpha(pat[0]) && pat[1] == L':') {
                slashNormPath[0] = static_cast<wchar_t>(std::towupper(slashNormPath[0]));
                pat[0] = static_cast<wchar_t>(std::towupper(pat[0]));
            }
            return clause.hasWildcard
                ? SearchExpression::matchWildcard(pat, slashNormPath, true)
                : (slashNormPath.find(pat) != std::wstring::npos);
        }
        bool literalHit = false;
        if (clause.hasWildcard) {
            literalHit = SearchExpression::matchWildcard(clause.pattern, slashNormPath, false);
        } else if (clause.isCaselessPattern) {
            literalHit = slashNormPath.find(clause.pattern) != std::wstring::npos;
        } else {
            literalHit = containsIgnoreCase(slashNormPath, clause.pattern);
        }
        if (literalHit) return true;
    }

    if (!allowPinyin || caseSensitive || !patternHasAsciiLowerAlpha(clause.pattern) ||
        !textHasCjkOrHighBmp(fullPath)) {
        return false;
    }

    const std::wstring slashNormPath = hasForwardSlash
        ? normalizePathSeparators(fullPath)
        : std::wstring(fullPath);
    const std::wstring cleanPat = (clause.pattern.find(L'\'') != std::wstring::npos)
        ? stripAsciiApostrophes(clause.pattern)
        : clause.pattern;

    std::wstring pyInitPath;
    std::wstring pyFullPath;
    buildDualPinyinForms(slashNormPath, pyInitPath, pyFullPath);

    if (clause.hasWildcard) {
        if (SearchExpression::matchWildcard(cleanPat, pyInitPath, false) ||
            SearchExpression::matchWildcard(cleanPat, pyFullPath, false)) {
            return true;
        }
    } else {
        if (containsIgnoreCase(pyInitPath, cleanPat) ||
            containsIgnoreCase(pyFullPath, cleanPat)) {
            return true;
        }
    }

    return matchMultiRepPathSegments(slashNormPath, cleanPat, clause.hasWildcard, false);
}

inline std::wstring_view stripLeafExtension(std::wstring_view s) noexcept {
    if (s.empty()) return s;
    const size_t dotPos = s.rfind(L'.');
    if (dotPos == std::wstring_view::npos || dotPos == 0) return s;
    const size_t slashPos = s.find_last_of(L"\\/");
    if (slashPos != std::wstring_view::npos && dotPos <= slashPos + 1) return s;
    return s.substr(0, dotPos);
}

inline bool canPossiblyMatchSlashClause(const SearchClause& clause,
                                        std::wstring_view leafName,
                                        std::wstring_view leafPyInit,
                                        std::wstring_view leafPyFull,
                                        uint64_t dirClauseMask,
                                        bool hasDirMask) {
    if (!hasDirMask || !clause.hasSlashPreFilter) {
        return true;
    }
    if (clause.slashAllowBranchA &&
        (dirClauseMask & clause.slashBranchADirMask) == clause.slashBranchADirMask) {
        return true;
    }
    if (clause.slashAllowBranchB &&
        (dirClauseMask & clause.slashBranchBDirMask) == clause.slashBranchBDirMask) {
        const bool hasCjkLeafPinyin =
            clause.slashLeafAllowPinyin &&
            !leafPyInit.empty() &&
            leafPyInit.data() != leafName.data();

        std::wstring lazyLeafPyFullBuf;
        bool lazyLeafPyFullBuilt = false;
        auto getLeafPyFull = [&]() -> std::wstring_view {
            if (!leafPyFull.empty()) return leafPyFull;
            if (!lazyLeafPyFullBuilt) {
                PinyinEngine::BuildNormalizedFull(leafName, lazyLeafPyFullBuf);
                lazyLeafPyFullBuilt = true;
            }
            return lazyLeafPyFullBuf;
        };

        bool prefixOk = clause.slashLeafPrefix.empty() ||
            startsWithText(leafName, clause.slashLeafPrefix, clause.slashLeafCaseSensitive);
        if (!prefixOk && hasCjkLeafPinyin) {
            prefixOk = startsWithIgnoreCase(leafPyInit, clause.slashLeafPrefix) ||
                       startsWithIgnoreCase(getLeafPyFull(), clause.slashLeafPrefix);
        }

        bool suffixOk = clause.slashLeafSuffix.empty() ||
            endsWithText(leafName, clause.slashLeafSuffix, clause.slashLeafCaseSensitive);
        if (!suffixOk && hasCjkLeafPinyin) {
            suffixOk = endsWithText(leafPyInit, clause.slashLeafSuffix, false) ||
                       endsWithText(getLeafPyFull(), clause.slashLeafSuffix, false);
        }

        bool containsOk = clause.slashLeafContains.empty() ||
            (clause.slashLeafCaseSensitive
                ? (leafName.find(clause.slashLeafContains) != std::wstring_view::npos)
                : containsIgnoreCase(leafName, clause.slashLeafContains));
        if (!containsOk && hasCjkLeafPinyin) {
            containsOk = containsIgnoreCase(leafPyInit, clause.slashLeafContains) ||
                         containsIgnoreCase(getLeafPyFull(), clause.slashLeafContains);
        }

        if (prefixOk && suffixOk && containsOk) {
            return true;
        }
    }
    return false;
}

}  // namespace

