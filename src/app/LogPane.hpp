#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <imgui.h>

#include "core/LogView.hpp"

namespace app {

// A log on screen: its lines colored by level, filtered by a search and a level, with a
// selection to copy. The log viewer and the console each have one.
class LogPane {
public:
    launcher::LogText log;
    std::string search;
    bool follow = true;  // stay at the end as lines are added

    // Another log in its place; the search, the level and follow stay as they are.
    void Show(launcher::LogText text);

    // Reads what was written since; true when anything was.
    bool Refresh(std::uint64_t maxBytes = 16u << 20);

    // Leaves out every line read so far. The file isn't touched.
    void Clear();

    // Works out the lines shown, when the log, the search or the level changed. Before drawing.
    void Filter();

    void ToEnd() { toEnd_ = 2; }
    bool Scrolling() const { return toEnd_ > 0; }

    bool HasSelection() const { return selected_ >= 0; }
    // The selected lines, or without a selection every line shown.
    std::string CopyText() const;

    // All, Warnings and Errors with their counts, as one segmented control.
    void DrawLevels(float scale);
    static float LevelsWidth(const LogPane& pane);

    // The lines, in what is left of the window. nothing: the text while the log is empty.
    // textSize: the lines' size in percent; Ctrl + mouse wheel over them changes it, Ctrl+0 is 100 again.
    // keys: the keyboard and the pad can move through the lines.
    void DrawLines(ImFont* mono, float scale, int& textSize, const char* nothing, bool keys = true);

private:
    std::string LevelLabel(int level) const;
    // A line's number in the whole log, from 0: it stays the same when older lines are let go.
    std::int64_t Number(std::size_t index) const { return static_cast<std::int64_t>(log.dropped + index); }

    int level_ = 0;                     // 0 every line, 1 warnings and errors, 2 errors
    bool stale_ = true;                 // shown_ is to be worked out again
    int levelShown_ = 0;                // what shown_ was made for
    std::string searchShown_;
    std::vector<std::uint32_t> shown_;  // the lines that pass the search and the level
    std::size_t counts_[4] = {};        // lines of each LogLevel
    std::int64_t cleared_ = 0;          // lines before this number are left out
    int toEnd_ = 0;                     // frames left to scroll to the end (new lines' height counts from the next one)
    float lineHeight_ = 0.0f;           // as last drawn: another pane may have changed the text size since; 0: not drawn yet
    std::size_t gone_ = 0;              // shown lines let go since the last frame: the view moves up with them
    std::int64_t anchor_ = -1;          // selected lines: from the anchor to selected_ (line numbers)
    std::int64_t selected_ = -1;
};

}  // namespace app
