#define RADIO_TEST_HOST
#include "../source/RadioVehicles.cpp"
#include "../source/RadioFileLoader.h"
#include "../source/RadioPresentation.h"
#include <cassert>
#include <cstdio>
#include <iostream>
#include <iterator>

std::vector<RadioStation> stations;
int gCurrentStation = -1, gPendingStation = -1;
std::string gScriptsFolder;
std::ofstream gLog;

int main()
{
    using namespace RadioPolicy;
    assert(NativePolice == 10 && NativeOff == 11);
    for (int n = 0; n < 9; ++n) assert(MapScriptStation(n, 20, 19) == n);
    assert(MapScriptStation(9, 20, 19) == 19);
    assert(MapScriptStation(9, 20, -1) == Unassigned);
    assert(MapScriptStation(10, 20, 19) == Unassigned); // even with custom station 10
    assert(MapScriptStation(11, 20, 19) == Off);
    assert(MapScriptStation(13, 20, 19) == Unassigned);
    // Native IDs stay distinct from arbitrary custom station indices.
    for (int n = 0; n < 9; ++n) assert(MenuNativeSelection(n, 20, true) == n);
    assert(MenuNativeSelection(8, 8, false) == Unassigned);
    assert(MenuNativeSelection(9, 20, true) == 20);
    assert(MenuNativeSelection(9, 20, false) == Unassigned);
    assert(MenuNativeSelection(10, 20, true) == Unassigned);
    assert(MenuNativeSelection(13, 20, true) == Unassigned);
    assert(MenuStep(8, 1, 10, false) == 9); // appended Balls FM
    assert(MenuStep(9, 1, 10, false) == 0);
    assert(MenuStep(0, -1, 10, false) == 9);
    assert(MenuStep(9, -1, 10, false) == 8);
    assert(MenuStep(9, 1, 10, true) == 10); // native folder MP3 follows custom
    assert(MenuStep(10, 1, 10, true) == 0);
    assert(MenuStep(0, -1, 10, true) == 10);
    assert(MenuStep(10, -1, 10, true) == 9);
    assert(MenuStep(0, 1, 0, false) == Unassigned);
    // Simulate native 9/10-slot stepping with a safe proxy and arbitrary
    // virtual station counts (including indices over signed-byte range).
    for (bool playlist : {false, true}) for (int count : {1, 8, 9, 10, 140}) {
        int total = MenuCount(count, playlist), stock = 9 + int(playlist);
        for (int selected = 0; selected < total; ++selected) {
            int proxy = MenuNativeProxy(selected, count, playlist);
            assert(proxy >= 0 && proxy < stock);
            for (int dir : {-1, 1}) {
                int result = (proxy+dir+stock)%stock;
                assert(MenuDirection(proxy, result, playlist) == dir);
                assert(MenuStep(selected, dir, count, playlist) == (selected+dir+total)%total);
            }
        }
    }
    // Presentation is keyed by the actual configured name, NOT the stock slot.
    using namespace RadioPresentation;
    assert(UsesStockLogo(3, "RISE FM"));
    assert(UsesStockLogo(3, "rise fm"));
    assert(!UsesStockLogo(3, "Frog FM"));
    assert(!UsesStockLogo(9, "Balls FM"));
    const auto frog = IconCandidates("Frog FM");
    assert((frog == std::vector<std::string>{"frog fm","frog_fm","frogfm","frog"}));
    const auto balls = IconCandidates("BALLS FM");
    assert((balls == std::vector<std::string>{"balls fm","balls_fm","ballsfm","balls"}));
    const auto doubleClef = IconCandidates("DOUBLE CLEF FM");
    const auto game = IconCandidates("GAME RADIO");
    const auto chatter = IconCandidates("CHATTERBOX FM");
    const auto index = [](const std::vector<std::string>& names, const std::string& candidate) {
        return std::find(names.begin(), names.end(), candidate) - names.begin();
    };
    assert(index(doubleClef, "class") < index(doubleClef, "doubleclef"));
    assert(index(doubleClef, "doubleclef") < int(doubleClef.size()));
    assert(index(game, "game") < index(game, "gamefm"));
    assert(index(game, "gamefm") < int(game.size()));
    assert(index(chatter, "chat") < index(chatter, "chatter"));
    assert(index(chatter, "chatter") < int(chatter.size()));
    assert(TextureBasename("doubleclef.PNG") == "doubleclef");
    assert(TextureBasename("gamefm") == "gamefm");
    assert(TextureBasename("chatter.png") == "chatter");
    assert(DefaultUniformMenuHighlight && DefaultMenuSelectionSquare);
    assert(ReadDefaultOnMenuOption("1") && ReadDefaultOnMenuOption("") &&
           ReadDefaultOnMenuOption("invalid") && !ReadDefaultOnMenuOption("0"));
    // All nine native slots and arbitrary additional PNG slots use the same
    // vanilla red/white or full-colour policy. In vanilla mode the square is
    // always off even when the separate selection-square setting is on.
    for (bool uniform : {false, true}) for (bool square : {false, true}) {
        for (int station = 0; station < 20; ++station) {
            for (int selection = 0; selection < 20; ++selection) {
                const bool selected = station == selection;
                const auto style = MenuLogoHighlight(uniform, square, selected);
                const unsigned char expectedAlpha = selected ? 255 : 180;
                const unsigned char expectedGB = uniform || selected ? 255 : 0;
                assert(style.r == 255 && style.g == expectedGB && style.b == expectedGB);
                assert(style.a == expectedAlpha);
                assert(style.outline == (uniform && square && selected));
                if (station < NativeMp3) {
                    LogoHighlight old = selected ? LogoHighlight{255,255,255,255,false}
                                                 : LogoHighlight{255,0,0,180,false};
                    const auto native = NativeLogoHighlight(uniform,square,selected,old);
                    assert(native.r == style.r && native.g == style.g && native.b == style.b &&
                           native.a == style.a && native.outline == style.outline);
                }
            }
        }
    }
    // Vanilla fallback preserves any original frontend modulation exactly.
    const auto passthrough = NativeLogoHighlight(false,true,false,{19,31,47,100,false});
    assert(passthrough.r == 19 && passthrough.g == 31 && passthrough.b == 47 &&
           passthrough.a == 100 && !passthrough.outline);
    assert(IconCandidates("RADIO OFF").back() == "radiooff");
    assert(IconCandidates("MP3 PLAYER").back() == "player");
    assert(SafeLabel("FROG~r~ FM\n") == "FROG r  FM ");
    // Single extra row: no empty page, all configured stations represented,
    // native MP3 remains independent, and large lists paginate without overlap.
    assert(PageCount(9) == 0);
    assert(PageCount(10) == 1 && ExtraStation(0,0,10) == 9);
    assert(ExtraStation(0,1,10) == Unassigned);
    assert(PageCount(19) == 1 && ExtraStation(0,9,19) == 18);
    assert(PageCount(20) == 2 && ExtraStation(1,2,20) == 19);
    assert(ExtraStation(1,3,20) == Unassigned);
    assert(OtherPageStation(0,1,20) == 17 && OtherPageStation(1,1,20) == 9);
    assert(OtherPageStation(0,-1,20) == 17);
    for (int count = 10; count <= 160; ++count) {
        for (int station = 9; station < count; ++station)
            assert(ExtraStation(ExtraPage(station,count),(station-9)%PageCapacity(count),count) == station);
        for (float scale : {0.5f, 1.0f, 2.0f}) {
            Rect first{30*scale,200*scale,60*scale,60*scale};
            for (int col = 0; col < RowCapacity; ++col) {
                Rect tile = ExtraTile(first,col);
                assert(tile.y >= first.y+first.h);
                assert(tile.x+tile.w <= 640*scale);
                assert(tile.y+tile.h < first.y+(StockRowAdvance+ExtraRowAdvance)*scale);
                assert(tile.Contains(tile.x+tile.w/2,tile.y+tile.h/2));
                assert(!tile.Contains(tile.x+tile.w,tile.y+tile.h/2));
                assert(!tile.Contains(tile.x+tile.w/2,first.y+first.h/2));
            }
        }
    }
    assert(MenuPreviewAllowed(true, true, false));
    assert(!MenuPreviewAllowed(true, false, false));
    assert(!MenuPreviewAllowed(false, true, false));
    assert(!MenuPreviewAllowed(true, true, true));
    assert(SuppressNativeTuning(false, false, false));
    assert(!SuppressNativeTuning(false, true, false));
    assert(SuppressNativeTuning(false, true, true));
    assert(SuppressNativeTuning(true, true, false));
    assert(NativeRadioTrack(10) && !NativeRadioTrack(11) && !NativeRadioTrack(13));
    // The engine's physical vehicle flag stays true from initial exit through
    // the door-closing callback; our radio occupancy must drop immediately.
    assert(SeatAllowsRadio(true, true, 44)); // driving
    assert(SeatAllowsRadio(true, true, 45)); // passenger
    for (int state : {ExitCar, Dragged, Arrested, ExitTrain, EnterTrain,
                      EnterCar, StealCar, Carjack, Dying, Dead}) {
        assert(!SeatAllowsRadio(true, true, state));
    }
    assert(!SeatAllowsRadio(false, true, 44));
    assert(!SeatAllowsRadio(true, false, 44));
    bool up = true, down = false, next = false, prev = false, wheel = false;
    assert(!CaptureWheel(false, up, down, next, prev, wheel)); // on foot/menu
    assert(up && !next && !wheel);
    assert(CaptureWheel(true, up, down, next, prev, wheel));
    assert(!up && !down && next && !prev && wheel);
    assert(!CaptureWheel(true, up, down, next, prev, wheel)); // no duplicate
    assert(!PlaySwitchClick(true, wheel)); // legacy SFX=1 cannot play on scroll
    down = true;
    assert(CaptureWheel(true, up, down, next, prev, wheel));
    assert(!up && !down && !next && prev && wheel);
    assert(!PlaySwitchClick(true, wheel));
    assert(PlaySwitchClick(true, false)); // opt-in keyboard/pad click
    assert(!PlaySwitchClick(false, false));
    stations = {{"A","a.wav"},{"B","b.mp3"},{"MP3 PLAYER",""}};
    CVehicle a{90, 0x101}, b{91,0x201}, police{116,0x301};
    CPools::live = {{a.handle,&a},{b.handle,&b},{police.handle,&police}};
    gVehicleStationMap[90] = {1};
    gVehicleStationMap[91] = {0};
    bool npc = false;

    // Exterior selection changes to another car; the original car keeps B.
    assert(GetAmbientStationForVehicle(&a) == 1);
    assert(GetAmbientStationForVehicle(&b) == 0);
    gRadioAutoTune = true; gLastStation = 0;
    assert(GetStationForVehicle(&a, &npc) == 1 && npc);
    // Pending tune and explicit radio OFF survive vehicle exit.
    gRadioAutoTune = false;
    gCurrentStation = 1; gPendingStation = 0;
    OnPlayerExitVehicle(&a);
    assert(GetStationForVehicle(&a, &npc) == 0 && !npc);
    gCurrentStation = Off; gPendingStation = Off;
    OnPlayerExitVehicle(&a);
    assert(!CanVehiclePlayAmbient(&a));
    assert(GetStationForVehicle(&a, &npc) == Off);
    assert(!CanVehiclePlayAmbient(&police));
    gNoRadioVehicles.insert(91);
    assert(!CanVehiclePlayAmbient(&b) && GetStationForVehicle(&b, &npc) == Off);

    // Same memory address and model, new pool generation: old OFF must not leak.
    CPools::live.erase(a.handle);
    a.handle = 0x102; CPools::live[a.handle] = &a;
    assert(GetAmbientStationForVehicle(&a) == 1);
    assert(GetStationForVehicle(&a, &npc) == 1 && npc);
    // No exterior files with MP3-only, but player MP3 remains selectable.
    stations = {{"MP3 PLAYER",""}};
    gVehicleSavedStation.clear(); gVehicleStationMap.clear(); gNoRadioVehicles.clear();
    assert(!CanVehiclePlayAmbient(&a));
    assert(GetStationForVehicle(&a, &npc) == 0);

    // Actual chunked ADF loader: decrypt, reject empty/missing, cancel mid-read.
    const std::string path = "radio-test-temp.adf";
    std::vector<unsigned char> expected(2*1024*1024+5);
    for (size_t i=0; i<expected.size(); ++i) expected[i] = static_cast<unsigned char>(i);
    { std::ofstream f(path, std::ios::binary); for (auto v : expected) f.put(char(v^0x22)); }
    std::vector<unsigned char> got;
    assert(LoadDecryptedAdf(path, got, [](){return false;}) && got == expected);
    int calls = 0;
    assert(!LoadDecryptedAdf(path, got, [&](){return ++calls >= 4;}));
    std::remove(path.c_str());
    assert(!LoadDecryptedAdf(path, got, [](){return false;}));
    std::cout << "PASS: menu preview station/page policy, early exit and silent scroll, native III tuning IDs, police isolation, actual per-vehicle NPC handoff, pending/off, recycled handles, MP3-only, chunked ADF cancellation\n";
}
