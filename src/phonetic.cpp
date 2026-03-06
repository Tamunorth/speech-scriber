#include "phonetic.h"
#include <algorithm>
#include <sstream>
#include <cctype>
#include <vector>
#include <unordered_map>
#include <cmath>

namespace phonetic {

// ── Compute phonetic code (wrapper) ─────────────────────
PhoneticCode computeCode(const std::string& word) {
    auto [p, a] = doubleMetaphone(word);
    return {p, a};
}

// ── Soundex ─────────────────────────────────────────────
std::string soundex(const std::string& word) {
    if (word.empty()) return "";

    static const char codeMap[26] = {
        0,'1','2','3',0,'1','2',0,0,'2','2','4','5','5',0,'1','2','6','2','3',0,'1',0,'2',0,'2'
    };

    std::string result(1, std::toupper(word[0]));
    char lastCode = codeMap[std::toupper(word[0]) - 'A'];

    for (size_t i = 1; i < word.size() && result.size() < 4; ++i) {
        char c = std::toupper(word[i]);
        if (c < 'A' || c > 'Z') continue;
        char code = codeMap[c - 'A'];
        if (code && code != lastCode) {
            result += code;
        }
        if (code) lastCode = code;
        else lastCode = 0; // vowels reset
    }

    while (result.size() < 4) result += '0';
    return result;
}

// ── Double Metaphone (simplified) ────────────────────────
std::pair<std::string, std::string> doubleMetaphone(const std::string& word) {
    if (word.empty()) return {"", ""};

    std::string w;
    for (char c : word) w += std::tolower(c);

    std::string primary, alternate;
    size_t len = w.size();

    for (size_t i = 0; i < len && primary.size() < 6; ++i) {
        char c = w[i];
        switch (c) {
            case 'b': primary += 'P'; alternate += 'P'; break;
            case 'c':
                if (i + 1 < len && (w[i+1] == 'e' || w[i+1] == 'i' || w[i+1] == 'y')) {
                    primary += 'S'; alternate += 'S';
                } else {
                    primary += 'K'; alternate += 'K';
                }
                break;
            case 'd':
                if (i + 1 < len && w[i+1] == 'g') {
                    primary += 'J'; alternate += 'J'; ++i;
                } else {
                    primary += 'T'; alternate += 'T';
                }
                break;
            case 'f': primary += 'F'; alternate += 'F'; break;
            case 'g':
                if (i + 1 < len && (w[i+1] == 'e' || w[i+1] == 'i' || w[i+1] == 'y')) {
                    primary += 'J'; alternate += 'J';
                } else {
                    primary += 'K'; alternate += 'K';
                }
                break;
            case 'h':
                if (i + 1 < len && std::string("aeiou").find(w[i+1]) != std::string::npos) {
                    primary += 'H'; alternate += 'H';
                }
                break;
            case 'j': primary += 'J'; alternate += 'H'; break;
            case 'k': primary += 'K'; alternate += 'K'; break;
            case 'l': primary += 'L'; alternate += 'L'; break;
            case 'm': primary += 'M'; alternate += 'M'; break;
            case 'n': primary += 'N'; alternate += 'N'; break;
            case 'p':
                if (i + 1 < len && w[i+1] == 'h') {
                    primary += 'F'; alternate += 'F'; ++i;
                } else {
                    primary += 'P'; alternate += 'P';
                }
                break;
            case 'q': primary += 'K'; alternate += 'K'; break;
            case 'r': primary += 'R'; alternate += 'R'; break;
            case 's':
                if (i + 1 < len && w[i+1] == 'h') {
                    primary += 'X'; alternate += 'X'; ++i;
                } else {
                    primary += 'S'; alternate += 'S';
                }
                break;
            case 't':
                if (i + 1 < len && w[i+1] == 'h') {
                    primary += '0'; alternate += 'T'; ++i;
                } else {
                    primary += 'T'; alternate += 'T';
                }
                break;
            case 'v': primary += 'F'; alternate += 'F'; break;
            case 'w': case 'y':
                if (i + 1 < len && std::string("aeiou").find(w[i+1]) != std::string::npos) {
                    primary += c == 'w' ? 'W' : 'Y';
                    alternate += c == 'w' ? 'W' : 'Y';
                }
                break;
            case 'x': primary += "KS"; alternate += "KS"; break;
            case 'z': primary += 'S'; alternate += 'S'; break;
            // vowels: skip (consonant encoding only)
            default: break;
        }
    }

    return {primary, alternate};
}

// ── Word similarity via metaphone ────────────────────────
float similarity(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) return 0.0f;
    if (a == b) return 1.0f;

    auto [pa, sa] = doubleMetaphone(a);
    auto [pb, sb] = doubleMetaphone(b);

    if (pa.empty() || pb.empty()) return 0.0f;

    // Check primary-primary and primary-alternate matches
    auto codeMatch = [](const std::string& x, const std::string& y) -> float {
        if (x == y) return 1.0f;
        int maxLen = std::max(x.size(), y.size());
        if (maxLen == 0) return 0.0f;
        int matches = 0;
        int minLen = std::min(x.size(), y.size());
        for (int i = 0; i < minLen; ++i) {
            if (x[i] == y[i]) matches++;
        }
        return static_cast<float>(matches) / maxLen;
    };

    float best = codeMatch(pa, pb);
    best = std::max(best, codeMatch(pa, sb));
    best = std::max(best, codeMatch(sa, pb));
    return best;
}

// ── Phrase similarity ────────────────────────────────────
static std::vector<std::string> splitWords(const std::string& text) {
    std::vector<std::string> words;
    std::string word;
    for (char c : text) {
        if (std::isalpha(c)) {
            word += std::tolower(c);
        } else if (!word.empty()) {
            words.push_back(word);
            word.clear();
        }
    }
    if (!word.empty()) words.push_back(word);
    return words;
}

float phraseSimilarity(const std::string& phraseA, const std::string& phraseB) {
    auto wordsA = splitWords(phraseA);
    auto wordsB = splitWords(phraseB);

    if (wordsA.empty() || wordsB.empty()) return 0.0f;

    // For each word in A, find best matching word in B
    float totalScore = 0.0f;
    for (auto& wa : wordsA) {
        float bestMatch = 0.0f;
        for (auto& wb : wordsB) {
            bestMatch = std::max(bestMatch, similarity(wa, wb));
        }
        totalScore += bestMatch;
    }

    return totalScore / wordsA.size();
}

// ── Levenshtein edit distance ────────────────────────────
int editDistance(const std::string& a, const std::string& b) {
    int m = a.size(), n = b.size();
    if (m == 0) return n;
    if (n == 0) return m;

    std::vector<std::vector<int>> dp(m + 1, std::vector<int>(n + 1));

    for (int i = 0; i <= m; ++i) dp[i][0] = i;
    for (int j = 0; j <= n; ++j) dp[0][j] = j;

    for (int i = 1; i <= m; ++i) {
        for (int j = 1; j <= n; ++j) {
            int cost = (std::tolower(a[i-1]) == std::tolower(b[j-1])) ? 0 : 1;
            dp[i][j] = std::min({
                dp[i-1][j] + 1,      // deletion
                dp[i][j-1] + 1,      // insertion
                dp[i-1][j-1] + cost   // substitution
            });
        }
    }

    return dp[m][n];
}

float normalizedEditDistance(const std::string& a, const std::string& b) {
    if (a.empty() && b.empty()) return 0.0f;
    int maxLen = std::max(a.size(), b.size());
    return static_cast<float>(editDistance(a, b)) / maxLen;
}

} // namespace phonetic
