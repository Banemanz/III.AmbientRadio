#pragma once

#include <string>
#include <vector>
#include "RadioPolicy.h"

namespace RadioPresentation {
inline std::string Lower(std::string value) {
    // INI keys and filenames are ASCII case-insensitive, independent of locale.
    for (char& c : value) if (c >= 'A' && c <= 'Z') c = char(c + 'a' - 'A');
    return value;
}
inline std::string SafeLabel(std::string value, size_t limit = 48) {
    value = value.substr(0, limit);
    for (char& c : value) if (c == '~' || static_cast<unsigned char>(c) < 32) c = ' ';
    return value;
}
inline const char* StockName(int station) {
    static const char* const names[] = {
        "head radio", "double clef fm", "k-jah", "rise fm", "lips 106",
        "game radio", "msx fm", "flashback fm", "chatterbox fm"
    };
    return station >= 0 && station < RadioPolicy::NativeMp3 ? names[station] : "";
}
// Match the original game's RGBA values in vanilla mode. Uniform mode
// keeps the same opacity contrast, but does not multiply the artwork by red.
// Its optional selection outline is never drawn in vanilla mode.
struct LogoHighlight {
    unsigned char r, g, b, a;
    bool outline;
};
inline LogoHighlight MenuLogoHighlight(bool uniform, bool selectionSquare, bool selected) {
    const auto alpha = static_cast<unsigned char>(selected ? 255 : 180);
    return uniform || selected
        ? LogoHighlight{255,255,255,alpha,uniform && selectionSquare && selected}
        : LogoHighlight{255,0,0,alpha,false};
}
inline LogoHighlight NativeLogoHighlight(bool uniform, bool selectionSquare, bool selected,
                                         LogoHighlight original) {
    return uniform ? MenuLogoHighlight(true, selectionSquare, selected) : original;
}
inline constexpr bool DefaultUniformMenuHighlight = true;
inline constexpr bool DefaultMenuSelectionSquare = true;
inline bool ReadDefaultOnMenuOption(const std::string& value) {
    return value != "0";
}
// A mapping accepts both the documented basename and a literal .png filename.
inline std::string TextureBasename(std::string texture) {
    if (texture.size() > 4 && Lower(texture.substr(texture.size()-4)) == ".png")
        texture.resize(texture.size()-4);
    return texture;
}

inline bool UsesStockLogo(int station, const std::string& name) {
    return station >= 0 && station < RadioPolicy::NativeMp3 && Lower(name) == StockName(station);
}

// A renamed station never inherits the PNG alias of its old numerical slot.
// Explicit mappings are authoritative; otherwise try display-name filenames,
// common filename slugs, the FM stem, and canonical GTA III names.
inline std::vector<std::string> IconCandidates(const std::string& name) {
    std::string low = Lower(name), slug, compact;
    for (char c : low) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            static_cast<unsigned char>(c) >= 128) {
            slug += c;
            compact += c;
        } else if (!slug.empty() && slug.back() != '_') {
            slug += '_';
        }
    }
    if (!slug.empty() && slug.back() == '_') slug.pop_back();
    std::vector<std::string> result;
    auto append = [&](const std::string& candidate) {
        if (candidate.empty() || candidate.find_first_of("/\\:") != std::string::npos) return;
        for (const auto& existing : result) if (existing == candidate) return;
        result.push_back(candidate);
    };
    append(low);
    append(slug);
    append(compact);
    const bool fmSuffix = slug.size() > 3 && slug.compare(slug.size()-3, 3, "_fm") == 0;
    if (fmSuffix) append(slug.substr(0, slug.size()-3));
    static const char* const aliases[] = {
        "head", "class", "kjah", "rise", "lips", "game", "msx", "flash", "chat"
    };
    for (int i = 0; i < RadioPolicy::NativeMp3; ++i)
        if (low == StockName(i)) append(aliases[i]);
    if (low == "mp3 player") append("player");
    // Added aliases are tried last: do not change an existing successful
    // automatic mapping simply because another PNG is present too.
    if (fmSuffix) append(compact.substr(0, compact.size()-2));
    if (low == "game radio") {
        append("game fm");
        append("game_fm");
        append("gamefm");
    }
    if (low == "double clef fm") append("double-clef");
    if (low == "chatterbox fm") append("chatter");
    return result;
}

constexpr int FirstExtra = RadioPolicy::NativeMp3;
constexpr int RowCapacity = 10;
constexpr int PagedCapacity = RowCapacity - 2;
constexpr float StockRowAdvance = 70.0f;
constexpr float ExtraRowAdvance = 66.0f;
inline int PageCapacity(int count) {
    return count - FirstExtra > RowCapacity ? PagedCapacity : RowCapacity;
}
inline int PageCount(int count) {
    int extras = count - FirstExtra;
    return extras > 0 ? 1 + (extras-1)/PageCapacity(count) : 0;
}
inline int ExtraPage(int station, int count) {
    return station >= FirstExtra && station < count ? (station-FirstExtra)/PageCapacity(count) : 0;
}
inline int ExtraStation(int page, int column, int count) {
    if (page < 0 || page >= PageCount(count) || column < 0 || column >= PageCapacity(count))
        return RadioPolicy::Unassigned;
    int index = FirstExtra + page*PageCapacity(count) + column;
    return index < count ? index : RadioPolicy::Unassigned;
}
inline int OtherPageStation(int page, int direction, int count) {
    int pages = PageCount(count);
    if (pages <= 1 || page < 0 || page >= pages) return RadioPolicy::Unassigned;
    int next = (page + (direction < 0 ? pages-1 : 1)) % pages;
    return ExtraStation(next, 0, count);
}

struct Rect {
    float x, y, w, h;
    bool Contains(float px, float py) const {
        return px >= x && py >= y && px < x+w && py < y+h;
    }
};
inline Rect ExtraTile(Rect stockFirst, int column) {
    // Match native 60-unit cells; 6 virtual pixels between the rows.
    return {stockFirst.x + column*stockFirst.w, stockFirst.y + stockFirst.h*1.1f,
            stockFirst.w, stockFirst.h};
}
} // namespace RadioPresentation
