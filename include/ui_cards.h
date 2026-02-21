#pragma once
#include "verse_matcher.h"
#include <string>
#include <vector>

#ifdef HAS_GUI
// ImGui-based card display for verse matches
class UICards {
public:
    UICards();
    ~UICards();

    // Initialize the window (call once)
    bool init(int width = 1280, int height = 720, const std::string& title = "Sermon Scribe");

    // Returns false when window is closed
    bool beginFrame();
    void endFrame();

    // Render the live transcript bar at top
    void renderTranscript(const std::string& currentText);

    // Render verse match cards (top 5, with highlighting)
    void renderVerseCards(const std::vector<VerseMatch>& matches);

    // Render status bar
    void renderStatus(bool recording, const std::string& modelName, int versesLoaded);

    bool shouldClose() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

#else
// Console fallback when no GUI
class UICards {
public:
    UICards() = default;
    bool init(int = 1280, int = 720, const std::string& = "") { return true; }
    bool beginFrame() { return true; }
    void endFrame() {}
    void renderTranscript(const std::string& text);
    void renderVerseCards(const std::vector<VerseMatch>& matches);
    void renderStatus(bool recording, const std::string& modelName, int versesLoaded);
    bool shouldClose() const { return false; }
};
#endif
