#include "verse_matcher.h"
#include "phonetic.h"
#include <algorithm>
#include <cmath>
#include <sstream>
#include <cctype>
#include <numeric>
#include <unordered_set>

VerseMatcher::VerseMatcher() {}

// ── Text processing ──────────────────────────────────────
std::string VerseMatcher::normalize(const std::string& text) const {
    std::string result;
    for (char c : text) {
        if (std::isalpha(c)) result += std::tolower(c);
        else if (std::isspace(c) && !result.empty() && result.back() != ' ') result += ' ';
    }
    // Trim trailing space
    if (!result.empty() && result.back() == ' ') result.pop_back();
    return result;
}

std::vector<std::string> VerseMatcher::tokenize(const std::string& text) const {
    std::vector<std::string> tokens;
    std::string norm = normalize(text);
    std::istringstream iss(norm);
    std::string word;
    while (iss >> word) {
        // Skip very common words (stop words) for BM25
        static const std::vector<std::string> stopWords = {
            "a", "an", "the", "and", "or", "but", "in", "on", "at", "to",
            "for", "of", "with", "by", "is", "it", "that", "this", "was",
            "are", "be", "have", "has", "had", "do", "did", "will", "shall",
            "he", "she", "his", "her", "him", "they", "them", "their", "we",
            "you", "your", "i", "me", "my", "not", "no", "nor", "so", "as",
            "if", "from", "unto", "upon"
        };
        bool isStop = false;
        for (auto& sw : stopWords) {
            if (word == sw) { isStop = true; break; }
        }
        if (!isStop && word.size() > 1) {
            tokens.push_back(word);
        }
    }
    return tokens;
}

// ── Build BM25 index ─────────────────────────────────────
void VerseMatcher::buildIndex(const BibleDB& db, const std::set<std::string>& enabledTranslations) {
    m_db = &db;
    m_docs.clear();
    m_docFreq.clear();
    m_invertedIndex.clear();
    m_phoneticIndex.clear();

    // Clear LRU cache
    m_cacheList.clear();
    m_cacheMap.clear();

    auto& verses = db.allVerses();

    int totalTerms = 0;
    int indexedCount = 0;

    // Track all unique terms across all docs for phonetic index
    std::unordered_set<std::string> allTerms;

    for (size_t i = 0; i < verses.size(); ++i) {
        // Skip if translation not enabled
        if (!enabledTranslations.empty() &&
            enabledTranslations.find(verses[i].translation) == enabledTranslations.end()) {
            continue;
        }

        DocEntry doc;
        doc.verseIdx = i;
        auto tokens = tokenize(verses[i].text);
        doc.totalTerms = tokens.size();
        totalTerms += doc.totalTerms;
        indexedCount++;

        // Count term frequencies
        for (auto& t : tokens) {
            doc.termFreqs[t]++;
        }

        // Build inverted index and per-doc phonetic codes
        for (auto& [term, _] : doc.termFreqs) {
            m_docFreq[term]++;
            m_invertedIndex[term].push_back(m_docs.size()); // current doc index

            // Store unique terms and their phonetic codes per doc
            doc.terms.push_back(term);
            doc.phoneticCodes.push_back(phonetic::computeCode(term));

            allTerms.insert(term);
        }

        m_docs.push_back(std::move(doc));
    }

    // Build phonetic expansion index: phonetic code -> list of terms
    for (auto& term : allTerms) {
        auto code = phonetic::computeCode(term);
        if (!code.primary.empty()) {
            m_phoneticIndex[code.primary].push_back(term);
        }
        if (!code.alternate.empty() && code.alternate != code.primary) {
            m_phoneticIndex[code.alternate].push_back(term);
        }
    }

    m_totalDocs = indexedCount;
    m_avgDocLen = m_totalDocs > 0 ? static_cast<float>(totalTerms) / m_totalDocs : 0.0f;
}

// ── BM25 scoring ─────────────────────────────────────────
float VerseMatcher::scoreBM25(const std::vector<std::string>& queryTerms, const DocEntry& doc) const {
    float score = 0.0f;

    for (auto& term : queryTerms) {
        auto tfIt = doc.termFreqs.find(term);
        if (tfIt == doc.termFreqs.end()) continue;

        int tf = tfIt->second;
        auto dfIt = m_docFreq.find(term);
        int df = dfIt != m_docFreq.end() ? dfIt->second : 0;

        // IDF component: log((N - df + 0.5) / (df + 0.5) + 1)
        float idf = std::log((m_totalDocs - df + 0.5f) / (df + 0.5f) + 1.0f);

        // TF component with length normalization
        float tfNorm = (tf * (m_k1 + 1.0f)) /
                       (tf + m_k1 * (1.0f - m_b + m_b * doc.totalTerms / m_avgDocLen));

        score += idf * tfNorm;
    }

    return score;
}

// ── Phonetic scoring ─────────────────────────────────────
float VerseMatcher::scorePhonetic(const std::string& query, const std::string& verseText) const {
    return phonetic::phraseSimilarity(query, verseText);
}

// ── Edit distance scoring ────────────────────────────────
float VerseMatcher::scoreEditDist(const std::string& query, const std::string& verseText) const {
    std::string normQuery = normalize(query);
    std::string normVerse = normalize(verseText);

    // Sliding window: compare query against verse substrings of similar length
    if (normQuery.size() > normVerse.size()) {
        return 1.0f - phonetic::normalizedEditDistance(normQuery, normVerse);
    }

    float bestScore = 0.0f;
    int queryLen = normQuery.size();
    int step = std::max(1, queryLen / 4);

    for (int start = 0; start + queryLen <= (int)normVerse.size(); start += step) {
        std::string window = normVerse.substr(start, queryLen);
        float score = 1.0f - phonetic::normalizedEditDistance(normQuery, window);
        bestScore = std::max(bestScore, score);
        if (bestScore > 0.9f) break; // Good enough, early exit
    }

    return bestScore;
}

// ── Find highlight region ────────────────────────────────
std::pair<int, int> VerseMatcher::findHighlight(const std::string& query, const std::string& verseText) const {
    std::string normQuery = normalize(query);
    std::string normVerse = normalize(verseText);

    if (normQuery.empty() || normVerse.empty()) return {0, 0};

    int queryLen = normQuery.size();
    if (queryLen > (int)normVerse.size()) return {0, (int)normVerse.size()};

    float bestScore = -1.0f;
    int bestStart = 0;
    int step = std::max(1, queryLen / 8);

    for (int start = 0; start + queryLen <= (int)normVerse.size(); start += step) {
        std::string window = normVerse.substr(start, queryLen);
        float score = 1.0f - phonetic::normalizedEditDistance(normQuery, window);
        if (score > bestScore) {
            bestScore = score;
            bestStart = start;
        }
    }

    // Map back from normalized positions to original positions (approximate)
    int origStart = 0, origEnd = 0, normPos = 0;
    bool foundStart = false;
    for (int i = 0; i < (int)verseText.size() && normPos <= bestStart + queryLen; ++i) {
        char c = verseText[i];
        if (std::isalpha(c) || (std::isspace(c) && normPos > 0)) {
            if (normPos == bestStart && !foundStart) {
                origStart = i;
                foundStart = true;
            }
            normPos++;
            if (normPos == bestStart + queryLen) {
                origEnd = i + 1;
                break;
            }
        }
    }

    if (origEnd == 0) origEnd = verseText.size();
    return {origStart, origEnd};
}

// ── Main matching function ───────────────────────────────
std::vector<VerseMatch> VerseMatcher::findMatches(const std::string& transcript, int topN) const {
    if (!m_db || m_docs.empty()) return {};

    // Check LRU cache
    auto cacheIt = m_cacheMap.find(transcript);
    if (cacheIt != m_cacheMap.end()) {
        // Move to front (most recently used)
        m_cacheList.splice(m_cacheList.begin(), m_cacheList, cacheIt->second);
        return cacheIt->second->second;
    }

    auto queryTerms = tokenize(transcript);
    if (queryTerms.empty()) return {};

    std::string normTranscript = normalize(transcript);
    auto& verses = m_db->allVerses();

    // Expand query terms with phonetic matches for inverted index lookup
    std::vector<std::string> expandedQueryTerms = queryTerms;
    for (auto& term : queryTerms) {
        auto code = phonetic::computeCode(term);
        // Look up terms that sound like this query term
        if (!code.primary.empty()) {
            auto pit = m_phoneticIndex.find(code.primary);
            if (pit != m_phoneticIndex.end()) {
                for (auto& similarTerm : pit->second) {
                    if (similarTerm != term) {
                        expandedQueryTerms.push_back(similarTerm);
                    }
                }
            }
        }
        if (!code.alternate.empty() && code.alternate != code.primary) {
            auto pit = m_phoneticIndex.find(code.alternate);
            if (pit != m_phoneticIndex.end()) {
                for (auto& similarTerm : pit->second) {
                    if (similarTerm != term) {
                        expandedQueryTerms.push_back(similarTerm);
                    }
                }
            }
        }
    }

    // Gather candidate docs via inverted index (only docs with at least one query term)
    std::unordered_set<size_t> candidateSet;
    for (auto& term : expandedQueryTerms) {
        auto it = m_invertedIndex.find(term);
        if (it != m_invertedIndex.end()) {
            for (size_t idx : it->second) {
                candidateSet.insert(idx);
            }
        }
    }

    // Score only candidate docs with BM25
    std::vector<std::pair<float, size_t>> bm25Scores;
    bm25Scores.reserve(candidateSet.size());
    for (size_t i : candidateSet) {
        float bm25 = scoreBM25(queryTerms, m_docs[i]);
        if (bm25 > 0.0f) {
            bm25Scores.push_back({bm25, i});
        }
    }

    // Sort by BM25 and take top 50 for detailed scoring
    std::partial_sort(bm25Scores.begin(),
                      bm25Scores.begin() + std::min((size_t)50, bm25Scores.size()),
                      bm25Scores.end(),
                      [](auto& a, auto& b) { return a.first > b.first; });

    int detailedCount = std::min((size_t)50, bm25Scores.size());

    // Normalize BM25 scores
    float maxBM25 = detailedCount > 0 ? bm25Scores[0].first : 1.0f;

    // Pre-compute query phonetic codes for efficient phonetic scoring
    std::vector<phonetic::PhoneticCode> queryPhoneticCodes;
    queryPhoneticCodes.reserve(queryTerms.size());
    for (auto& qt : queryTerms) {
        queryPhoneticCodes.push_back(phonetic::computeCode(qt));
    }

    std::vector<VerseMatch> candidates;
    candidates.reserve(detailedCount);

    for (int i = 0; i < detailedCount; ++i) {
        auto [bm25Raw, docIdx] = bm25Scores[i];
        size_t verseIdx = m_docs[docIdx].verseIdx;
        auto& doc = m_docs[docIdx];

        VerseMatch match;
        match.verse = &verses[verseIdx];
        match.bm25Score = bm25Raw / maxBM25; // Normalize to 0-1

        // Phonetic scoring via pre-computed codes (replaces O(n*m) phraseSimilarity)
        float phoneticTotal = 0.0f;
        for (size_t qi = 0; qi < queryTerms.size(); ++qi) {
            float bestMatch = 0.0f;
            auto& qCode = queryPhoneticCodes[qi];

            // Check each term in this doc using pre-computed codes
            for (size_t di = 0; di < doc.terms.size(); ++di) {
                // Exact match is best
                if (queryTerms[qi] == doc.terms[di]) {
                    bestMatch = 1.0f;
                    break;
                }

                // Compare phonetic codes
                auto& dCode = doc.phoneticCodes[di];
                auto codeMatch = [](const std::string& x, const std::string& y) -> float {
                    if (x.empty() || y.empty()) return 0.0f;
                    if (x == y) return 1.0f;
                    int maxLen = std::max(x.size(), y.size());
                    int matches = 0;
                    int minLen = std::min(x.size(), y.size());
                    for (int k = 0; k < minLen; ++k) {
                        if (x[k] == y[k]) matches++;
                    }
                    return static_cast<float>(matches) / maxLen;
                };

                float sim = codeMatch(qCode.primary, dCode.primary);
                sim = std::max(sim, codeMatch(qCode.primary, dCode.alternate));
                sim = std::max(sim, codeMatch(qCode.alternate, dCode.primary));
                bestMatch = std::max(bestMatch, sim);
            }
            phoneticTotal += bestMatch;
        }
        match.phoneticScore = queryTerms.empty() ? 0.0f : phoneticTotal / queryTerms.size();

        match.editDistScore = scoreEditDist(normTranscript, verses[verseIdx].text);

        match.score = m_bm25Weight * match.bm25Score +
                      m_phoneticWeight * match.phoneticScore +
                      m_editDistWeight * match.editDistScore;

        match.matchedPhrase = normTranscript;
        auto [hs, he] = findHighlight(normTranscript, verses[verseIdx].text);
        match.highlightStart = hs;
        match.highlightEnd = he;

        candidates.push_back(match);
    }

    // Sort by combined score
    std::sort(candidates.begin(), candidates.end(),
              [](auto& a, auto& b) { return a.score > b.score; });

    // Return top N
    if ((int)candidates.size() > topN) {
        candidates.resize(topN);
    }

    // Update LRU cache
    m_cacheList.emplace_front(transcript, candidates);
    m_cacheMap[transcript] = m_cacheList.begin();

    // Evict oldest if over capacity
    if (m_cacheMap.size() > CACHE_MAX) {
        auto& oldest = m_cacheList.back();
        m_cacheMap.erase(oldest.first);
        m_cacheList.pop_back();
    }

    return candidates;
}

void VerseMatcher::setWeights(float bm25Weight, float phoneticWeight, float editDistWeight) {
    m_bm25Weight = bm25Weight;
    m_phoneticWeight = phoneticWeight;
    m_editDistWeight = editDistWeight;
}
