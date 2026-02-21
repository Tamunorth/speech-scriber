#pragma once
#include <string>
#include <vector>

namespace phonetic {

// Soundex encoding — maps words to a phonetic code
// "word" and "world" → similar codes
std::string soundex(const std::string& word);

// Double Metaphone — more accurate than Soundex
// Returns primary and alternate encodings
std::pair<std::string, std::string> doubleMetaphone(const std::string& word);

// Compare two strings phonetically (0.0 = no match, 1.0 = identical sound)
float similarity(const std::string& a, const std::string& b);

// Compare two phrases phonetically (word-by-word, best alignment)
float phraseSimilarity(const std::string& phraseA, const std::string& phraseB);

// Levenshtein edit distance between two strings
int editDistance(const std::string& a, const std::string& b);

// Normalized edit distance (0.0 = identical, 1.0 = completely different)
float normalizedEditDistance(const std::string& a, const std::string& b);

} // namespace phonetic
