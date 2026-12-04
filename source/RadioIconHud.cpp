// Shared loose PNG logos for Audio Settings and the optional in-car HUD.
// Explicit [STATIONICONS] mappings win; otherwise resolve by configured name.
// The menu always has access to logos, independently of RadioIconHud.
#include "plugin.h"
#include "RadioPresentation.h"
#include "SpriteLoader.h"   // plugin-sdk: loads loose PNGs (stb_image) into RW textures
#include "CSprite2d.h"
#include "CRect.h"
#include "CRGBA.h"
#include <string>
#include <map>
#include <fstream>
#include <cstdlib>
#include <windows.h>

using namespace plugin;

extern std::ofstream gLog;
extern std::string gScriptsFolder;

static bool  gConfigRead = false; // read settings once
static bool  gTried = false;     // PNG load attempted (once)
static bool  gEnabled = false;   // [SETTINGS] RadioIconHud
static bool  gUniformMenuHighlight = RadioPresentation::DefaultUniformMenuHighlight;
static bool  gMenuSelectionSquare = RadioPresentation::DefaultMenuSelectionSquare;
static float gIconScale = 0.10f; // size as a fraction of screen height
static float gIconY = 0.05f;     // top position as a fraction of screen height

static SpriteLoader gIconLoader;                       // loose PNGs -> textures by name
static std::map<std::string, std::string> gIconOverride; // lower station name -> texture
static std::map<std::string, RwTexture*> gResolved; // cached hits and misses per configured name

using RadioPresentation::Lower;

// Reads [SETTINGS] menu highlighting, RadioIconHud / RadioIconScale / RadioIconY and the
// [STATIONICONS] mapping in one pass. Returns the RadioIconHud flag (default false).
static bool ReadIniConfig()
{
    std::ifstream ini(gScriptsFolder + "III.AmbientRadio.ini", std::ios::binary);
    if (!ini.is_open())
        return false;

    unsigned char bom[3] = {};
    ini.read((char*)bom, 3);
    if (!(bom[0] == 0xEF && bom[1] == 0xBB && bom[2] == 0xBF))
        ini.seekg(0);

    auto trim = [](std::string& s) {
        size_t a = s.find_first_not_of(" \t\r\n");
        size_t b = s.find_last_not_of(" \t\r\n");
        s = (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
        };

    bool flag = false;
    int section = 0; // 1 = [settings], 2 = [stationicons]
    std::string line;
    while (std::getline(ini, line)) {
        size_t c = line.find('#');
        if (c != std::string::npos) line = line.substr(0, c);
        trim(line);
        if (line.empty()) continue;

        if (line[0] == '[') {
            std::string h = Lower(line);
            section = (h == "[settings]") ? 1 : (h == "[stationicons]") ? 2 : 0;
            continue;
        }

        if (section == 1) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            trim(k); trim(v);
            std::string lk = Lower(k);
            if (lk == "radioiconhud" && !v.empty())
                flag = (atoi(v.c_str()) != 0);
            else if (lk == "menuradiouniformhighlight" && !v.empty())
                gUniformMenuHighlight = RadioPresentation::ReadDefaultOnMenuOption(v);
            else if (lk == "menuradioselectionsquare" && !v.empty())
                gMenuSelectionSquare = RadioPresentation::ReadDefaultOnMenuOption(v);
            else if (lk == "radioiconscale" && !v.empty())
                gIconScale = (float)atof(v.c_str());
            else if (lk == "radioicony" && !v.empty())
                gIconY = (float)atof(v.c_str());
        }
        else if (section == 2) {
            size_t bar = line.find('|');
            if (bar == std::string::npos) continue;
            std::string name = line.substr(0, bar), tex = line.substr(bar + 1);
            trim(name); trim(tex);
            if (!name.empty() && !tex.empty())
                gIconOverride[Lower(name)] = RadioPresentation::TextureBasename(tex);
        }
    }
    return flag;
}

static void EnsureConfig()
{
    if (gConfigRead) return;
    gConfigRead = true;
    gEnabled = ReadIniConfig();
    if (gIconScale < 0.02f) gIconScale = 0.02f;
    if (gIconScale > 0.6f)  gIconScale = 0.6f;
    if (gIconY < 0.0f)  gIconY = 0.0f;
    if (gIconY > 0.85f) gIconY = 0.85f;
    gLog << "RadioIcons: MenuRadioUniformHighlight=" << int(gUniformMenuHighlight)
         << ", MenuRadioSelectionSquare=" << int(gMenuSelectionSquare)
         << " (effective square=" << int(gUniformMenuHighlight && gMenuSelectionSquare)
         << ")" << std::endl;
}

bool UseUniformMenuRadioHighlight()
{
    EnsureConfig();
    return gUniformMenuHighlight;
}

bool UseMenuRadioSelectionSquare()
{
    EnsureConfig();
    return gMenuSelectionSquare;
}

static RwTexture* ResolveTexture(const std::string& stationName)
{
    EnsureConfig();
    if (!gTried) {
        gTried = true;
        // RenderWare is initialized by the time either frontend or HUD draws.
        const std::string folder = gScriptsFolder + "RadioHud";
        const DWORD attributes = GetFileAttributesA(folder.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
            gIconLoader.LoadAllSpritesFromFolder(folder);
        gLog << "RadioIcons: loading PNGs from " << folder << " ("
             << gIconOverride.size() << " explicit mapping(s))" << std::endl;
    }
    const std::string key = Lower(stationName);
    auto cached = gResolved.find(key);
    if (cached != gResolved.end()) return cached->second;

    RwTexture* texture = nullptr;
    std::string resolvedName;
    auto ov = gIconOverride.find(key);
    if (ov != gIconOverride.end()) {
        texture = gIconLoader.GetTex(ov->second);
        if (texture) resolvedName = ov->second;
        if (!texture)
            gLog << "RadioIcons: missing mapped PNG '" << ov->second << ".png' for "
                 << stationName << std::endl;
    } else {
        for (const auto& candidate : RadioPresentation::IconCandidates(stationName)) {
            texture = gIconLoader.GetTex(candidate);
            if (texture) {
                resolvedName = candidate;
                break;
            }
        }
        if (!texture)
            gLog << "RadioIcons: no matching PNG for '" << stationName
                 << "' (menu uses its bound stock sprite or a name tile)" << std::endl;
    }
    if (texture)
        gLog << "RadioIcons: '" << stationName << "' -> RadioHud\\" << resolvedName << ".png" << std::endl;
    gResolved.emplace(key, texture);
    return texture;
}

// Draw within the supplied cell while preserving the PNG aspect ratio.
// The texture is always owned by the loader, not the temporary sprite.
bool DrawRadioStationLogo(const std::string& stationName, float x, float y,
                          float w, float h, const CRGBA& modulation)
{
    RwTexture* texture = ResolveTexture(stationName);
    if (!texture || !texture->raster || w <= 0 || h <= 0) return false;
    const float tw = float(RwRasterGetWidth(texture->raster));
    const float th = float(RwRasterGetHeight(texture->raster));
    if (tw <= 0 || th <= 0) return false;
    const float scale = w/tw < h/th ? w/tw : h/th;
    const float drawW = tw*scale, drawH = th*scale;
    CSprite2d sprite{};
    sprite.m_pTexture = texture;
    sprite.Draw(x+(w-drawW)*0.5f, y+(h-drawH)*0.5f, drawW, drawH,
                modulation);
    sprite.m_pTexture = nullptr;
    return true;
}

// The setting controls the in-car banner only, not the Audio Settings logos.
bool DrawRadioStationIcon(const std::string& stationName, float resW, float resH, unsigned char alpha)
{
    EnsureConfig();
    if (!gEnabled) return false;
    const float size = resH * gIconScale;
    return DrawRadioStationLogo(stationName, (resW-size)*0.5f, resH*gIconY,
                                size, size, CRGBA(255, 255, 255, alpha));
}
