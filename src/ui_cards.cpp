#include "ui_cards.h"
#include <iostream>
#include <iomanip>

// TODO: Implement ImGui GUI version (when HAS_GUI defined)
// For now, console fallback implementation

#ifndef HAS_GUI

void UICards::renderTranscript(const std::string& text) {
    // Console: overwrite current line with transcript
    std::cout << "\r>> " << std::left << std::setw(100) << text << std::flush;
}

void UICards::renderVerseCards(const std::vector<VerseMatch>& matches) {
    if (matches.empty()) return;

    std::cout << "\n\n--- Possible Bible References ---\n";
    int rank = 1;
    for (auto& m : matches) {
        if (!m.verse) continue;
        std::cout << "  [" << rank++ << "] "
                  << m.verse->reference()
                  << " (" << m.verse->translation << ")"
                  << " — score: " << std::fixed << std::setprecision(2) << m.score
                  << "\n      \"" << m.verse->text.substr(0, 80) << "...\"\n";
    }
    std::cout << "--------------------------------\n\n";
}

void UICards::renderStatus(bool recording, const std::string& modelName, int versesLoaded) {
    // Minimal console status - only on first call
    static bool shown = false;
    if (!shown) {
        std::cout << "[Status] Recording: " << (recording ? "YES" : "NO")
                  << " | Model: " << modelName
                  << " | Verses: " << versesLoaded << "\n";
        shown = true;
    }
}

#endif // !HAS_GUI
