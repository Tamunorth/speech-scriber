#pragma once
#include "bible_db.h"
#include "phonetic.h"
#include <string>
#include <vector>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <list>

struct VerseMatch {
    const BibleVerse* verse;
    float score;              // Combined score (0.0 - 1.0)
    float bm25Score;          // BM25/TF-IDF component
    float phoneticScore;      // Phonetic similarity component
    float editDistScore;      // Edit distance component
    std::string matchedPhrase; // The portion of transcription that matched
    // For UI highlighting: start/end positions in verse text
    int highlightStart;
    int highlightEnd;
};

// BM25 + Phonetic + Edit Distance verse matching engine
class VerseMatcher {
public:
    VerseMatcher();

    // Build index from Bible database (call once after loading)
    // Optional: filter to only include specific translations
    void buildIndex(const BibleDB& db, const std::set<std::string>& enabledTranslations = {});

    // Find top N matching verses for a given transcript snippet
    std::vector<VerseMatch> findMatches(const std::string& transcript, int topN = 5) const;

    // Tuning weights (must sum to ~1.0)
    void setWeights(float bm25Weight, float phoneticWeight, float editDistWeight);

private:
    // ── BM25 index ──
    struct DocEntry {
        size_t verseIdx;
        std::unordered_map<std::string, int> termFreqs;
        int totalTerms;
        std::vector<phonetic::PhoneticCode> phoneticCodes; // one per unique term
        std::vector<std::string> terms; // unique terms in order
    };

    std::vector<DocEntry> m_docs;
    std::unordered_map<std::string, int> m_docFreq;  // term → num docs containing it
    int m_totalDocs = 0;
    float m_avgDocLen = 0.0f;

    // BM25 parameters
    float m_k1 = 1.5f;
    float m_b = 0.75f;

    // Scoring weights
    float m_bm25Weight = 0.5f;
    float m_phoneticWeight = 0.3f;
    float m_editDistWeight = 0.2f;

    const BibleDB* m_db = nullptr;

    // Inverted index: term -> list of doc indices that contain this term
    std::unordered_map<std::string, std::vector<size_t>> m_invertedIndex;

    // Phonetic code -> list of terms with that code (for fuzzy lookup)
    std::unordered_map<std::string, std::vector<std::string>> m_phoneticIndex;

    // LRU cache: query string -> cached results
    mutable std::list<std::pair<std::string, std::vector<VerseMatch>>> m_cacheList;
    mutable std::unordered_map<std::string, decltype(m_cacheList)::iterator> m_cacheMap;
    static constexpr size_t CACHE_MAX = 64;

    // Internal scoring
    float scoreBM25(const std::vector<std::string>& queryTerms, const DocEntry& doc) const;
    float scorePhonetic(const std::string& query, const std::string& verseText) const;
    float scoreEditDist(const std::string& query, const std::string& verseText) const;

    // Text processing
    std::vector<std::string> tokenize(const std::string& text) const;
    std::string normalize(const std::string& text) const;

    // Find best matching substring and highlight positions
    std::pair<int, int> findHighlight(const std::string& query, const std::string& verseText) const;
};
