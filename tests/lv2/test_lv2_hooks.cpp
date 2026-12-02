// A fake LV2 host: dlopens the built plugin and drives it through the LV2 C API,
// to check the DPF patch (features in, extension data out). `make test-lv2`.
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <string>
#include <vector>

#include "lv2/atom.h"
#include "lv2/atom-util.h"
#include "lv2/buf-size.h"
#include "lv2/control-input-port-change-request.h"
#include "lv2/options.h"
#include "lv2/urid.h"
#include "alabs-hmi-widgets.h"
#include "lv2-hmi.h"
#include "PiecesWidget.hpp"
#include "../test_util.hpp"

static std::vector<std::string> gUris;

static LV2_URID mapUri(LV2_URID_Map_Handle, const char* uri)
{
    for (size_t i = 0; i < gUris.size(); ++i)
        if (gUris[i] == uri)
            return static_cast<LV2_URID>(i + 1);
    gUris.push_back(uri);
    return static_cast<LV2_URID>(gUris.size());
}

struct Draw { ALABS_HMI_Widget widget; uint16_t x, y, w, h; bool nullBits; std::vector<uint8_t> bits; };
static std::vector<Draw> gDraws;
static std::function<void()> gDuringDraw;  // once, inside draw_bitmap: a host call racing run()

static void drawBitmap(ALABS_HMI_WidgetDraw_Handle, ALABS_HMI_Widget widget,
                       uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint8_t* bits)
{
    gDraws.push_back({ widget, x, y, w, h, bits == nullptr, bits ? std::vector<uint8_t>(bits, bits + size_t((w + 7) / 8) * h) : std::vector<uint8_t>() });
    if (gDuringDraw) { auto f = gDuringDraw; gDuringDraw = nullptr; f(); }
}

static int32_t gBlockLength = 128;
static LV2_Options_Option gOptions[2];  // filled in main(); the zeroed last one ends the list
static LV2_URID_Map gMap = { nullptr, mapUri };
struct HmiCall { std::string fn; LV2_HMI_Addressing a; std::string text; };
static std::vector<HmiCall> gHmiCalls;
static void hmiLed(void*, LV2_HMI_Addressing a, LV2_HMI_LED_Colour, int, int) { gHmiCalls.push_back({"led", a, ""}); }
static void hmiLabel(void*, LV2_HMI_Addressing a, const char* t) { gHmiCalls.push_back({"label", a, t}); }
static void hmiValue(void*, LV2_HMI_Addressing a, const char* t) { gHmiCalls.push_back({"value", a, t}); }
static LV2_HMI_WidgetControl gHmi = { nullptr, LV2_HMI_WIDGETCONTROL_SIZE_POPUP_MESSAGE,
                                      hmiLed, nullptr, hmiLabel, hmiValue, nullptr, nullptr, nullptr };
static ALABS_HMI_WidgetDraw gDraw = { sizeof(ALABS_HMI_WidgetDraw), nullptr, drawBitmap };

static LV2_Feature gOptionsFeature = { LV2_OPTIONS__options, gOptions };
static LV2_Feature gMapFeature     = { LV2_URID__map, &gMap };
static LV2_Feature gHmiFeature     = { LV2_HMI__WidgetControl, &gHmi };
static LV2_Feature gDrawFeature    = { ALABS_HMI__WidgetDraw, &gDraw };
static const LV2_Feature* const baseFeatures[] = { &gOptionsFeature, &gMapFeature, nullptr };
static const LV2_Feature* const fullFeatures[] = { &gOptionsFeature, &gMapFeature,
                                                   &gHmiFeature, &gDrawFeature, nullptr };

static std::string bundleDir;
static int portIndex(const std::string& ttlPath, const std::string& symbol);
static float gIn[128], gInR[128], gOut[128], gRight[128], gClick[128], gPorts[128];  // gPorts[i]: port i's lv2:default
static LV2_Atom_Sequence gEvents = { { sizeof(LV2_Atom_Sequence_Body), 0 }, { 0, 0 } };  // lv2_events_in: empty
// lv2_events_out: the host sets atom.size to the buffer's capacity before every run (armEventsOut), the plugin
// leaves a sequence there.
static struct { LV2_Atom_Sequence seq; uint8_t data[131072]; } gEventsOut;
static void armEventsOut()
{
    gEventsOut.seq.atom.size = sizeof(LV2_Atom_Sequence_Body) + sizeof(gEventsOut.data);
    gEventsOut.seq.atom.type = 0;
}

// Each control port's lv2:default, from the generated TTL next to the .so.
static void readDefaults(const std::string& ttlPath)
{
    std::ifstream ttl(ttlPath);
    CHECK(ttl.is_open());
    std::string tok;
    int index = -1;
    while (ttl >> tok)
    {
        if (tok == "lv2:index")
            ttl >> index;
        else if (tok == "lv2:default" && index >= 0 && index < 128)
            ttl >> gPorts[index];
    }
}

static void connectAll(const LV2_Descriptor* d, LV2_Handle h)
{
    d->connect_port(h, 0, gIn);
    d->connect_port(h, 1, gInR);       // the right input
    d->connect_port(h, 2, gOut);       // the loops, left
    d->connect_port(h, 3, gRight);     // the loops, right
    d->connect_port(h, 4, gClick);     // the Click output
    d->connect_port(h, 5, &gEvents);   // DPF's events-in port (time position)
    d->connect_port(h, 6, &gEventsOut); // DPF's events-out port (the face's patch messages), before the parameters
    armEventsOut();
    for (uint32_t i = 7; i < 128; ++i)
        d->connect_port(h, i, &gPorts[i]);
}

static void extensionDataForwarded(const LV2_Descriptor* d)
{
    CHECK(d->extension_data(LV2_HMI__PluginNotification) != nullptr);
    CHECK(d->extension_data(ALABS_HMI__WidgetNotification) != nullptr);
    CHECK(d->extension_data("urn:mental-looper:nothing") == nullptr);
}

static void instantiateWithoutFeatures(const LV2_Descriptor* d)
{
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), baseFeatures);  // options + urid only
    CHECK(h != nullptr);
    connectAll(d, h);
    d->activate(h);
    for (int i = 0; i < 100; ++i)
        d->run(h, 128);  // no crash, no HMI calls possible
    d->cleanup(h);
}

static void widgetShownLeadsToDraw(const LV2_Descriptor* d)
{
    gDraws.clear();
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), fullFeatures);
    connectAll(d, h);
    d->activate(h);
    auto wn = (const ALABS_HMI_WidgetNotification*)d->extension_data(ALABS_HMI__WidgetNotification);
    CHECK(wn != nullptr);
    if (wn == nullptr) { d->cleanup(h); return; }
    ALABS_HMI_WidgetArea area = { sizeof(area), 40, 37, ALABS_HMI_PixelFormat_Mono1 };
    wn->widget_shown(h, "loop", (ALABS_HMI_Widget)0x1, &area);
    for (int i = 0; i < 20; ++i)
        d->run(h, 128);
    CHECK(!gDraws.empty());
    if (!gDraws.empty())   // the first draw covers the whole area, with a real bitmap
        CHECK(gDraws[0].x == 0 && gDraws[0].y == 0 && gDraws[0].w == 40 && gDraws[0].h == 37);
    for (auto& r : gDraws)
        CHECK(r.x + r.w <= 40 && r.y + r.h <= 37 && r.widget == (ALABS_HMI_Widget)0x1 && !r.nullBits);
    wn->widget_shown(h, "other", (ALABS_HMI_Widget)0x9, &area);   // unknown symbol: ignored
    for (int i = 0; i < 20; ++i)
        d->run(h, 128);
    for (auto& r : gDraws)
        CHECK(r.widget != (ALABS_HMI_Widget)0x9);
    wn->widget_hidden(h, (ALABS_HMI_Widget)0x1);
    const size_t n = gDraws.size();
    for (int i = 0; i < 20; ++i)
        d->run(h, 128);
    CHECK(gDraws.size() == n);

    // Hide + re-show racing run(), from another thread while run() is drawing the old handle:
    // widget_hidden must not return before that draw ends, and the new handle gets its whole area drawn.
    ALABS_HMI_WidgetArea small = { sizeof(small), 51, 8, ALABS_HMI_PixelFormat_Mono1 };
    wn->widget_shown(h, "loop", (ALABS_HMI_Widget)0x2, &small);
    std::atomic<bool> hiddenReturned{false};
    std::thread host;
    gDuringDraw = [&] {
        host = std::thread([&] {
            wn->widget_hidden(h, (ALABS_HMI_Widget)0x2);
            hiddenReturned = true;
            wn->widget_shown(h, "loop", (ALABS_HMI_Widget)0x3, &small);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        CHECK(!hiddenReturned);   // still waiting for this draw to finish
    };
    for (int i = 0; i < 20; ++i)
        d->run(h, 128);
    if (host.joinable()) host.join();
    CHECK(hiddenReturned);
    for (int i = 0; i < 20; ++i)
        d->run(h, 128);
    bool whole = false;
    for (auto& r : gDraws)
        whole |= r.widget == (ALABS_HMI_Widget)0x3 && r.x == 0 && r.y == 0 && r.w == 51 && r.h == 8 && !r.nullBits;
    CHECK(whole);
    d->cleanup(h);
}

// The song widget (128 x 37) is drawn too, whole and with a real bitmap.
static void songWidgetShownLeadsToDraw(const LV2_Descriptor* d)
{
    gDraws.clear();
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), fullFeatures);
    connectAll(d, h);
    d->activate(h);
    auto wn = (const ALABS_HMI_WidgetNotification*)d->extension_data(ALABS_HMI__WidgetNotification);
    CHECK(wn != nullptr);
    if (wn == nullptr) { d->cleanup(h); return; }
    ALABS_HMI_WidgetArea area = { sizeof(area), 128, 37, ALABS_HMI_PixelFormat_Mono1 };
    wn->widget_shown(h, "song_steps", (ALABS_HMI_Widget)0x5, &area);
    for (int i = 0; i < 40; ++i)
        d->run(h, 128);
    CHECK(!gDraws.empty());
    if (!gDraws.empty()) CHECK(gDraws[0].x == 0 && gDraws[0].y == 0 && gDraws[0].w == 128 && gDraws[0].h == 37 && !gDraws[0].nullBits);
    wn->widget_hidden(h, (ALABS_HMI_Widget)0x5);
    d->deactivate(h);
    d->cleanup(h);
}

// The Trim widget is accepted and drawn whole (128 x 37).
static void trimWidgetShownLeadsToDraw(const LV2_Descriptor* d)
{
    gDraws.clear();
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), fullFeatures);
    connectAll(d, h);
    d->activate(h);
    auto wn = (const ALABS_HMI_WidgetNotification*)d->extension_data(ALABS_HMI__WidgetNotification);
    CHECK(wn != nullptr);
    if (wn == nullptr) { d->cleanup(h); return; }
    ALABS_HMI_WidgetArea area = { sizeof(area), 128, 37, ALABS_HMI_PixelFormat_Mono1 };
    wn->widget_shown(h, "trim", (ALABS_HMI_Widget)0x7, &area);
    for (int i = 0; i < 40; ++i) d->run(h, 128);
    CHECK(!gDraws.empty() && gDraws[0].w == 128 && gDraws[0].h == 37 && gDraws[0].bits.size() == 16 * 37);
    wn->widget_hidden(h, (ALABS_HMI_Widget)0x7);
    d->deactivate(h);
    d->cleanup(h);
}

// The pieces widget (128 x 37) is drawn whole, and it is the pieces layout: the number rows (the same for any set of full
// slots; slot 1 is selected at the start) equal renderPiecesWidget's.
static void piecesWidgetShownLeadsToDraw(const LV2_Descriptor* d)
{
    gDraws.clear();
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), fullFeatures);
    connectAll(d, h);
    d->activate(h);
    auto wn = (const ALABS_HMI_WidgetNotification*)d->extension_data(ALABS_HMI__WidgetNotification);
    CHECK(wn != nullptr);
    if (wn == nullptr) { d->cleanup(h); return; }
    ALABS_HMI_WidgetArea area = { sizeof(area), 128, 37, ALABS_HMI_PixelFormat_Mono1 };
    wn->widget_shown(h, "piece_slots", (ALABS_HMI_Widget)0x6, &area);
    for (int i = 0; i < 40; ++i)
        d->run(h, 128);
    CHECK(!gDraws.empty());
    if (!gDraws.empty())
    {
        const Draw& dr = gDraws[0];
        CHECK(dr.x == 0 && dr.y == 0 && dr.w == 128 && dr.h == 37 && !dr.nullBits && dr.bits.size() == 16 * 37);
        uint8_t ref[16 * 37];
        const ouro::PiecesView pv = { 0, 0, -1, "" };
        ouro::renderPiecesWidget(pv, 128, 37, ref);
        bool same = dr.bits.size() == sizeof ref;
        for (int y = 0; same && y < 37; ++y)
            if (y < 8 || (y >= 15 && y < 23)) same = std::memcmp(&dr.bits[y * 16], ref + y * 16, 16) == 0;
        CHECK(same);
    }
    wn->widget_hidden(h, (ALABS_HMI_Widget)0x6);
    d->deactivate(h);
    d->cleanup(h);
}

// A host that shows the widget but gave no WidgetDraw feature: nothing to draw with, nothing crashes.
static void widgetShownWithoutDrawFeature(const LV2_Descriptor* d)
{
    static const LV2_Feature* const noDraw[] = { &gOptionsFeature, &gMapFeature, &gHmiFeature, nullptr };
    gDraws.clear();
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), noDraw);
    connectAll(d, h);
    d->activate(h);
    auto wn = (const ALABS_HMI_WidgetNotification*)d->extension_data(ALABS_HMI__WidgetNotification);
    ALABS_HMI_WidgetArea area = { sizeof(area), 40, 37, ALABS_HMI_PixelFormat_Mono1 };
    wn->widget_shown(h, "loop", (ALABS_HMI_Widget)0x1, &area);
    for (int i = 0; i < 40; ++i)
        d->run(h, 128);
    wn->widget_hidden(h, (ALABS_HMI_Widget)0x1);
    CHECK(gDraws.empty());
    d->cleanup(h);
}

// The face's outputs reach the host's port buffers: looper 4 during the first take, 2 after; progress moves.
static void faceOutputsReachTheHost(const LV2_Descriptor* d, const std::string& ttlPath)
{
    const int rec = portIndex(ttlPath, "rec"), looper = portIndex(ttlPath, "looper"), progress = portIndex(ttlPath, "progress");
    CHECK(looper > 0 && progress > 0);
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), fullFeatures);
    connectAll(d, h);
    d->activate(h);
    float& recPort = gPorts[rec];
    auto press = [&] { recPort = 1; d->run(h, 128); recPort = 0; d->run(h, 128); };
    d->run(h, 128);                                // the first run applies the ports: a press there is no edge
    press();
    for (int i = 0; i < 187; ++i) d->run(h, 128);
    CHECK(gPorts[looper] == 4.0f);
    press();
    for (int i = 0; i < 40; ++i) d->run(h, 128);
    CHECK(gPorts[looper] == 2.0f);
    const float p0 = gPorts[progress];
    for (int i = 0; i < 16; ++i) d->run(h, 128);   // 2048 samples: past one 1600-sample update
    CHECK(gPorts[progress] != p0);
    d->cleanup(h);
    recPort = 0;
}

// Records a 0.5 s loop through the rec port, shows the widget, runs 2 s: the progress bar keeps being redrawn.
static void widgetRedrawsWhenProgressMoves(const LV2_Descriptor* d, const std::string& ttlPath)
{
    gDraws.clear();
    const int rec = portIndex(ttlPath, "rec");
    CHECK(rec == 7);                       // after audio in left and right, loop out left and right, click out, events in and out
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), fullFeatures);
    connectAll(d, h);
    d->activate(h);
    auto wn = (const ALABS_HMI_WidgetNotification*)d->extension_data(ALABS_HMI__WidgetNotification);
    float& recPort = gPorts[rec];
    auto press = [&] { recPort = 1; d->run(h, 128); recPort = 0; d->run(h, 128); };
    press();
    for (int i = 0; i < 187; ++i) d->run(h, 128);   // ~0.5 s
    press();
    ALABS_HMI_WidgetArea area = { sizeof(area), 40, 37, ALABS_HMI_PixelFormat_Mono1 };
    wn->widget_shown(h, "loop", (ALABS_HMI_Widget)0x1, &area);
    for (int i = 0; i < 750; ++i) d->run(h, 128);   // 2 s
    CHECK(gDraws.size() >= 3);
    for (auto& r : gDraws)
        CHECK(!r.nullBits && r.x == 0 && r.y == 0 && r.w == 40 && r.h == 37);
    d->cleanup(h);
}

// The LV2 index of the port with this symbol, from the generated TTL.
static int portIndex(const std::string& ttlPath, const std::string& symbol)
{
    std::ifstream ttl(ttlPath);
    std::string tok;
    int index = -1;
    while (ttl >> tok)
    {
        if (tok == "lv2:index") ttl >> index;
        else if (tok == "lv2:symbol") { ttl >> tok; if (tok == "\"" + symbol + "\"") return index; }
    }
    return -1;
}

// MOD uses rangeSteps as the knob's default step count: 133 gives a 0.5 dB grid through 0 dB on the volume ports.
static void onlyVolumePortsHaveRangeSteps(const std::string& ttlPath)
{
    std::ifstream ttl(ttlPath);
    std::string tok, sym, withSteps;
    while (ttl >> tok)
    {
        if (tok == "lv2:symbol") ttl >> sym;
        else if (tok == "<http://lv2plug.in/ns/ext/port-props#rangeSteps>")
        {
            int n = 0;
            ttl >> n;
            withSteps += sym + "=" + std::to_string(n) + " ";
        }
    }
    CHECK(withSteps == "\"volume\"=133 \"volume_1\"=133 \"volume_2\"=133 \"volume_3\"=133 \"volume_4\"=133 ");
}

// The pieces ports go before Bypass: slot at kLv2FirstParam (7: two audio inputs, three outputs, events in and out) + kParamSlot (76), piece at
// + kParamPiece (79); then the face's five outputs (progress at + 80, song_step at + 84), Bypass (+ 85), then Snap
// (+ 86); 87 parameters in all.
static void piecePortsBeforeBypass(const std::string& ttlPath)
{
    CHECK(portIndex(ttlPath, "slot") == 7 + 76 && portIndex(ttlPath, "piece") == 7 + 79);
    CHECK(portIndex(ttlPath, "file") == 7 + 80 && portIndex(ttlPath, "trim_end") == 7 + 82);
    CHECK(portIndex(ttlPath, "progress") == 7 + 83 && portIndex(ttlPath, "song_step") == 7 + 87);
    CHECK(portIndex(ttlPath, "snap") == 7 + 89);
    std::ifstream ttl(ttlPath);
    std::string tok;
    int controls = 0;
    while (ttl >> tok) controls += tok == "lv2:ControlPort";
    CHECK(controls == 95);
    std::ifstream t2(ttlPath); const std::string all((std::istreambuf_iterator<char>(t2)), std::istreambuf_iterator<char>());
    CHECK(all.find("lv2:symbol \"trim\" ; lv2:name \"Trim\"") != std::string::npos);   // the Trim widget
}

// rec and stop_clear are the momentary footswitches: their port blocks carry mod:preferMomentaryOnByDefault.
static void footswitchPortsAreMomentary(const std::string& ttlPath)
{
    std::ifstream ttl(ttlPath);
    std::string tok, sym;
    int found = 0;
    while (ttl >> tok)
    {
        if (tok == "lv2:symbol") ttl >> sym;
        else if (tok == "mod:preferMomentaryOnByDefault") found += (sym == "\"rec\"") + 2 * (sym == "\"stop_clear\"");
    }
    CHECK(found == 3);
}

static void addressedRecGetsLabel(const LV2_Descriptor* d, const std::string& ttlPath)
{
    gHmiCalls.clear();
    const int idx = portIndex(ttlPath, "rec");
    CHECK(idx == 7);
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), fullFeatures);
    connectAll(d, h);
    d->activate(h);
    auto hn = (const LV2_HMI_PluginNotification*)d->extension_data(LV2_HMI__PluginNotification);
    LV2_HMI_AddressingInfo info = { LV2_HMI_AddressingCapabilities(0x7), LV2_HMI_AddressingFlags(0), "Rec", 0, 1, 0 };
    LV2_HMI_Addressing a = (LV2_HMI_Addressing)0xA1;
    hn->addressed(h, idx, a, &info);
    d->run(h, 128);
    bool label = false;
    for (auto& c : gHmiCalls) label |= c.fn == "label" && c.a == a && c.text == "REC";
    CHECK(label);
    const size_t n = gHmiCalls.size();
    d->run(h, 128);
    CHECK(gHmiCalls.size() == n);   // nothing changed: nothing sent
    d->cleanup(h);
}

// The events-out port: declared with patch messages and room for mod-host's patch ring. #face is not declared: mod-ui
// leaves a Vector parameter out of its paramsprops and its pedalboard save then fails on it (KeyError); mod-host
// forwards the patch:Set and mod-ui hands it to the face as a readable value without it.
static void eventsOutPortDeclared(const std::string& ttlPath)
{
    std::ifstream t(ttlPath); const std::string ttl((std::istreambuf_iterator<char>(t)), std::istreambuf_iterator<char>());
    CHECK(ttl.find("lv2:symbol \"lv2_events_out\"") != std::string::npos);
    CHECK(ttl.find("patch#Message") != std::string::npos);
    CHECK(ttl.find("rsz:minimumSize 131072") != std::string::npos);
    CHECK(ttl.find("patch:readable") == std::string::npos && ttl.find("#face>") == std::string::npos);
    CHECK(ttl.find("@PLUGIN_URI@") == std::string::npos);   // every placeholder of hmi.ttl.in filled in
}

// A run that writes nothing still leaves a valid, empty sequence on events-out.
static void emptyRunLeavesAValidSequence(const LV2_Descriptor* d)
{
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), fullFeatures);
    connectAll(d, h);
    d->activate(h);
    bool empty = false;                  // the first runs send the face's frame; then come runs with nothing due
    for (int i = 0; i < 20 && !empty; ++i)
    {
        armEventsOut();
        d->run(h, 128);
        CHECK(gEventsOut.seq.atom.type == mapUri(nullptr, LV2_ATOM__Sequence));
        empty = gEventsOut.seq.atom.size == sizeof(LV2_Atom_Sequence_Body);
    }
    CHECK(empty);
    d->cleanup(h);
}

// Within a second, the plugin writes a patch:Set of <uri>#face whose value is an atom:Vector of atom:Int, version 1 first.
static void faceFrameReachesTheHost(const LV2_Descriptor* d)
{
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), fullFeatures);
    connectAll(d, h);
    d->activate(h);
    const LV2_URID set = mapUri(nullptr, "http://lv2plug.in/ns/ext/patch#Set");
    const LV2_URID property = mapUri(nullptr, "http://lv2plug.in/ns/ext/patch#property");
    const LV2_URID value = mapUri(nullptr, "http://lv2plug.in/ns/ext/patch#value");
    const LV2_URID face = mapUri(nullptr, (std::string(d->URI) + "#face").c_str());
    const LV2_URID vec = mapUri(nullptr, LV2_ATOM__Vector), integer = mapUri(nullptr, LV2_ATOM__Int);
    int frames = 0;
    for (int i = 0; i < 375; ++i)
    {
        armEventsOut();
        d->run(h, 128);
        LV2_ATOM_SEQUENCE_FOREACH(&gEventsOut.seq, ev)
        {
            const LV2_Atom_Object* o = (const LV2_Atom_Object*)&ev->body;
            if (ev->body.type != mapUri(nullptr, LV2_ATOM__Object) || o->body.otype != set) continue;
            const LV2_Atom* p = nullptr; const LV2_Atom* v = nullptr;
            lv2_atom_object_get(o, property, &p, value, &v, 0);
            CHECK(p != nullptr && ((const LV2_Atom_URID*)p)->body == face);
            CHECK(v != nullptr && v->type == vec);
            if (v == nullptr || v->type != vec) continue;
            const LV2_Atom_Vector* av = (const LV2_Atom_Vector*)v;
            CHECK(av->body.child_type == integer && av->body.child_size == 4);
            CHECK(*(const int32_t*)(av + 1) == 1);
            ++frames;
        }
    }
    CHECK(frames >= 1);
    d->cleanup(h);
}

// The plugin mirrors a track's Volume to the selected-track proxy (and back) through the host's port change request:
// the index it asks for is the LV2 port's, past the events-out port (a miss lands on the port before: on_4, onoff).
static std::vector<std::pair<uint32_t, float>> gRequests;
static LV2_ControlInputPort_Change_Status requestChange(LV2_ControlInputPort_Change_Request_Handle, uint32_t i, float v)
{
    gRequests.push_back({i, v});
    return LV2_CONTROL_INPUT_PORT_CHANGE_SUCCESS;
}

static void portChangeRequestsHitTheirPort(const LV2_Descriptor* d, const std::string& ttlPath)
{
    static LV2_ControlInputPort_Change_Request req = { nullptr, requestChange };
    static LV2_Feature reqFeature = { LV2_CONTROL_INPUT_PORT_CHANGE_REQUEST_URI, &req };
    static const LV2_Feature* const features[] = { &gOptionsFeature, &gMapFeature, &reqFeature, nullptr };
    const int vol = portIndex(ttlPath, "volume"), vol1 = portIndex(ttlPath, "volume_1");
    CHECK(vol > 0 && vol1 > 0);
    LV2_Handle h = d->instantiate(d, 48000, bundleDir.c_str(), features);
    connectAll(d, h);
    d->activate(h);
    d->run(h, 128);
    gRequests.clear();
    gPorts[vol1] = -6;                          // track 1 is selected: Volume follows it
    d->run(h, 128);
    CHECK(gRequests.size() == 1 && gRequests[0].first == uint32_t(vol) && gRequests[0].second == -6.0f);
    gRequests.clear();
    gPorts[vol] = -12;                          // the proxy turned: track 1 takes it
    d->run(h, 128);
    CHECK(gRequests.size() == 1 && gRequests[0].first == uint32_t(vol1) && gRequests[0].second == -12.0f);
    d->cleanup(h);
    gPorts[vol] = gPorts[vol1] = 0;
}

int main(int argc, char** argv)
{
    if (argc != 2) { std::printf("usage: %s <bundle>/<plugin>.so\n", argv[0]); return 2; }
    char pieces[] = "build/tests/lv2XXXXXX";   // the plugin's pieces folder: a fresh one, never $HOME
    mkdir("build/tests", 0777);
    if (!mkdtemp(pieces)) { std::printf("mkdtemp failed\n"); return 1; }
    setenv("MOD_USER_FILES_DIR", pieces, 1);
    const std::string so = argv[1];
    bundleDir = so.substr(0, so.rfind('/') + 1);
    readDefaults(so.substr(0, so.size() - 3) + ".ttl");

    void* lib = dlopen(so.c_str(), RTLD_NOW);
    if (lib == nullptr) { std::printf("dlopen: %s\n", dlerror()); return 1; }
    auto descriptor = (LV2_Descriptor_Function)dlsym(lib, "lv2_descriptor");
    const LV2_Descriptor* d = descriptor != nullptr ? descriptor(0) : nullptr;
    CHECK(d != nullptr);
    if (d == nullptr) REPORT();

    gOptions[0] = { LV2_OPTIONS_INSTANCE, 0, mapUri(nullptr, LV2_BUF_SIZE__nominalBlockLength),
                    sizeof(int32_t), mapUri(nullptr, LV2_ATOM__Int), &gBlockLength };

    extensionDataForwarded(d);
    instantiateWithoutFeatures(d);
    widgetShownLeadsToDraw(d);
    songWidgetShownLeadsToDraw(d);
    piecesWidgetShownLeadsToDraw(d);
    trimWidgetShownLeadsToDraw(d);
    widgetShownWithoutDrawFeature(d);
    addressedRecGetsLabel(d, so.substr(0, so.size() - 3) + ".ttl");
    widgetRedrawsWhenProgressMoves(d, so.substr(0, so.size() - 3) + ".ttl");
    faceOutputsReachTheHost(d, so.substr(0, so.size() - 3) + ".ttl");
    onlyVolumePortsHaveRangeSteps(so.substr(0, so.size() - 3) + ".ttl");
    piecePortsBeforeBypass(so.substr(0, so.size() - 3) + ".ttl");
    footswitchPortsAreMomentary(so.substr(0, so.size() - 3) + ".ttl");
    eventsOutPortDeclared(so.substr(0, so.size() - 3) + ".ttl");
    emptyRunLeavesAValidSequence(d);
    faceFrameReachesTheHost(d);
    portChangeRequestsHitTheirPort(d, so.substr(0, so.size() - 3) + ".ttl");
    rmdir(pieces);   // nothing saved: still empty
    REPORT();
}
