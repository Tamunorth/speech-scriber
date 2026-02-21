#include "verse_matcher.h"
#include "phonetic.h"
#include <algorithm>
#include <cmath>
#include <sstream>
#include <cctype>
#include <numeric>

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

    auto& verses = db.allVerses();

    int totalTerms = 0;
    int indexedCount = 0;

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

        // Update document frequencies
        for (auto& [term, _] : doc.termFreqs) {
            m_docFreq[term]++;
        }

        m_docs.push_back(std::move(doc));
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

    auto queryTerms = tokenize(transcript);
    if (queryTerms.empty()) return {};

    std::string normTranscript = normalize(transcript);
    auto& verses = m_db->allVerses();

    // Score all documents
    std::vector<VerseMatch> candidates;
    candidates.reserve(m_docs.size());

    // First pass: BM25 to get top candidates (fast)
    std::vector<std::pair<float, size_t>> bm25Scores;
    bm25Scores.reserve(m_docs.size());

    for (size_t i = 0; i < m_docs.size(); ++i) {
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

    for (int i = 0; i < detailedCount; ++i) {
        auto [bm25Raw, docIdx] = bm25Scores[i];
        size_t verseIdx = m_docs[docIdx].verseIdx;

        VerseMatch match;
        match.verse = &verses[verseIdx];
        match.bm25Score = bm25Raw / maxBM25; // Normalize to 0-1
        match.phoneticScore = scorePhonetic(normTranscript, normalize(verses[verseIdx].text));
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

    return candidates;
}

void VerseMatcher::setWeights(float bm25Weight, float phoneticWeight, float editDistWeight) {
    m_bm25Weight = bm25Weight;
    m_phoneticWeight = phoneticWeight;
    m_editDistWeight = editDistWeight;
}
