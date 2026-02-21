#pragma once
#include <string>
#include <vector>
#include <unordered_map>

struct BibleVerse {
    std::string translation;  // "KJV", "NIV", etc.
    std::string book;
    int chapter;
    int verse;
    std::string text;

    // "John 3:16" style reference
    std::string reference() const;
};

// Loads Bible translations from JSON files in a directory.
// Each file: { "translation": "KJV", "verses": [ { "book", "chapter", "verse", "text" } ] }
class BibleDB {
public:
    // Load all .json files from directory
    bool loadFromDirectory(const std::string& dir);

    // Load a single translation file
    bool loadTranslation(const std::string& filePath);

    // Get all verses (across all loaded translations)
    const std::vector<BibleVerse>& allVerses() const { return m_verses; }

    // Get verses by translation
    std::vector<const BibleVerse*> getByTranslation(const std::string& translation) const;

    // Lookup by reference
    const BibleVerse* lookup(const std::string& book, int chapter, int verse,
                             const std::string& translation = "") const;

    size_t size() const { return m_verses.size(); }
    std::vector<std::string> loadedTranslations() const;

private:
    std::vector<BibleVerse> m_verses;
    std::unordered_map<std::string, std::vector<size_t>> m_byTranslation;
};
