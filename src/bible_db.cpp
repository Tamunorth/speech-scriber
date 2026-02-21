#include "bible_db.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;
using json = nlohmann::json;

std::string BibleVerse::reference() const {
    return book + " " + std::to_string(chapter) + ":" + std::to_string(verse);
}

bool BibleDB::loadFromDirectory(const std::string& dir) {
    if (!fs::exists(dir) || !fs::is_directory(dir)) {
        std::cerr << "Bible directory not found: " << dir << "\n";
        return false;
    }

    int loaded = 0;
    for (auto& entry : fs::directory_iterator(dir)) {
        if (entry.path().extension() == ".json") {
            if (loadTranslation(entry.path().string())) {
                loaded++;
            }
        }
    }

    return loaded > 0;
}

bool BibleDB::loadTranslation(const std::string& filePath) {
    try {
        std::ifstream file(filePath);
        if (!file.is_open()) {
            std::cerr << "  Could not open: " << filePath << "\n";
            return false;
        }

        json data = json::parse(file);

        std::string translation = data.value("translation", "Unknown");
        auto& verses = data["verses"];

        if (!verses.is_array()) {
            std::cerr << "  Invalid format (no verses array): " << filePath << "\n";
            return false;
        }

        int count = 0;
        for (auto& v : verses) {
            BibleVerse bv;
            bv.translation = translation;
            bv.book = v.value("book", "");
            bv.chapter = v.value("chapter", 0);
            bv.verse = v.value("verse", 0);
            bv.text = v.value("text", "");

            if (bv.book.empty() || bv.text.empty()) continue;

            size_t idx = m_verses.size();
            m_verses.push_back(std::move(bv));
            m_byTranslation[translation].push_back(idx);
            count++;
        }

        std::cout << "  Loaded " << count << " verses from " << translation
                  << " (" << filePath << ")\n";
        return true;

    } catch (const std::exception& e) {
        std::cerr << "  Error parsing " << filePath << ": " << e.what() << "\n";
        return false;
    }
}

std::vector<const BibleVerse*> BibleDB::getByTranslation(const std::string& translation) const {
    std::vector<const BibleVerse*> result;
    auto it = m_byTranslation.find(translation);
    if (it != m_byTranslation.end()) {
        for (size_t idx : it->second) {
            result.push_back(&m_verses[idx]);
        }
    }
    return result;
}

const BibleVerse* BibleDB::lookup(const std::string& book, int chapter, int verse,
                                   const std::string& translation) const {
    for (auto& bv : m_verses) {
        if (bv.book == book && bv.chapter == chapter && bv.verse == verse) {
            if (translation.empty() || bv.translation == translation) {
                return &bv;
            }
        }
    }
    return nullptr;
}

std::vector<std::string> BibleDB::loadedTranslations() const {
    std::vector<std::string> result;
    for (auto& [key, _] : m_byTranslation) {
        result.push_back(key);
    }
    return result;
}
