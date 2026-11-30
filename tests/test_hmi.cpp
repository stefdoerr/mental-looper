#include "hmi/HmiBridge.hpp"
#include "test_util.hpp"

#include <string>
#include <vector>

struct Call { std::string fn; LV2_HMI_Addressing a; std::string text; int colour, on, off; };
static std::vector<Call> gCalls;

static void led(void*, LV2_HMI_Addressing a, LV2_HMI_LED_Colour c, int on, int off) { gCalls.push_back({"led", a, "", c, on, off}); }
static void label(void*, LV2_HMI_Addressing a, const char* t) { gCalls.push_back({"label", a, t, 0, 0, 0}); }
static void value(void*, LV2_HMI_Addressing a, const char* t) { gCalls.push_back({"value", a, t, 0, 0, 0}); }
static LV2_HMI_WidgetControl gFake = { nullptr, sizeof(LV2_HMI_WidgetControl), led, nullptr, label, value, nullptr, nullptr, nullptr };

static LV2_HMI_Addressing A1 = (LV2_HMI_Addressing)0x1, A2 = (LV2_HMI_Addressing)0x2, A3 = (LV2_HMI_Addressing)0x3;
static const uint32_t kAllCaps = LV2_HMI_AddressingCapability_LED | LV2_HMI_AddressingCapability_Label | LV2_HMI_AddressingCapability_Value;

static ouro::HmiView view(ouro::TrackState s, ouro::NextAction n, bool redo = false, int sel = 0, bool on = true,
                            ouro::Transport tp = ouro::Transport::Running, bool armed = false, bool waiting = false, bool newPart = false)
{
    return { s, n, redo, sel, on, tp, armed, waiting, newPart };
}
static std::string lastLabel(LV2_HMI_Addressing a)
{
    for (size_t i = gCalls.size(); i-- > 0;) if (gCalls[i].fn == "label" && gCalls[i].a == a) return gCalls[i].text;
    return "<none>";
}
static std::string lastValue(LV2_HMI_Addressing a)
{
    for (size_t i = gCalls.size(); i-- > 0;) if (gCalls[i].fn == "value" && gCalls[i].a == a) return gCalls[i].text;
    return "<none>";
}
static Call lastLed(LV2_HMI_Addressing a)
{
    for (size_t i = gCalls.size(); i-- > 0;) if (gCalls[i].fn == "led" && gCalls[i].a == a) return gCalls[i];
    return {"<none>", a, "", -1, -1, -1};
}
static size_t count(const char* fn) { size_t n = 0; for (auto& c : gCalls) n += c.fn == fn; return n; }

static void recLabelShowsArmAndStop()
{
    gCalls.clear(); ouro::HmiBridge b; b.setFeature(&gFake); b.addressed(ouro::kHmiRec, A1, kAllCaps);
    b.update(view(ouro::TrackState::Empty, ouro::NextAction::Rec, false, 0, true, ouro::Transport::Running, true));
    CHECK(lastLabel(A1) == "ARM" && lastLed(A1).colour == LV2_HMI_LED_Colour_Red
          && lastLed(A1).on == LV2_HMI_LED_Blink_Slow && lastLed(A1).off == LV2_HMI_LED_Blink_Slow);
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub, true, 0, true, ouro::Transport::Stopping));
    CHECK(lastLabel(A1) == "PLAY" && lastLed(A1).colour == LV2_HMI_LED_Colour_Green && lastLed(A1).on == 0);
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub, true, 0, true, ouro::Transport::Stopped));
    CHECK(lastLabel(A1) == "PLAY" && lastLed(A1).colour == LV2_HMI_LED_Colour_Off);
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub, true, 0, true, ouro::Transport::Running));
    CHECK(lastLabel(A1) == "DUB");
}

static void recLabelAndLedWhileANewPartWaits()
{
    using namespace ouro;
    gCalls.clear(); HmiBridge b; b.setFeature(&gFake); b.addressed(kHmiRec, A1, kAllCaps);
    b.update(view(TrackState::Playing, NextAction::Dub));
    CHECK(lastLabel(A1) == "DUB");
    b.update(view(TrackState::Playing, NextAction::Dub, false, 0, true, Transport::Running, false, false, true));
    CHECK(lastLabel(A1) == "REC" && lastLed(A1).colour == LV2_HMI_LED_Colour_Red && lastLed(A1).on == LV2_HMI_LED_Blink_Fast);
    const size_t n = gCalls.size();
    b.update(view(TrackState::Playing, NextAction::Dub, false, 0, true, Transport::Running, false, false, true));
    CHECK(gCalls.size() == n);
    b.update(view(TrackState::Playing, NextAction::Dub));
    CHECK(lastLabel(A1) == "DUB" && lastLed(A1).colour == LV2_HMI_LED_Colour_Green && lastLed(A1).on == LV2_HMI_LED_Blink_None);
}
static void waitingBlinksFastInTheComingColour()
{
    using namespace ouro;
    gCalls.clear(); HmiBridge b; b.setFeature(&gFake); b.addressed(kHmiRec, A1, kAllCaps);
    const auto wait = [](TrackState s, NextAction n, Transport tp = Transport::Running, bool armed = false) {
        return view(s, n, false, 0, true, tp, armed, true); };
    b.update(wait(TrackState::Empty, NextAction::Rec));          // a recording about to start: red
    CHECK(lastLabel(A1) == "REC" && lastLed(A1).colour == LV2_HMI_LED_Colour_Red
          && lastLed(A1).on == LV2_HMI_LED_Blink_Fast && lastLed(A1).off == LV2_HMI_LED_Blink_Fast);
    b.update(wait(TrackState::Recording, NextAction::Play));     // the first loop about to close and play: green
    CHECK(lastLabel(A1) == "PLAY" && lastLed(A1).colour == LV2_HMI_LED_Colour_Green
          && lastLed(A1).on == LV2_HMI_LED_Blink_Fast && lastLed(A1).off == LV2_HMI_LED_Blink_Fast);
    b.update(wait(TrackState::Playing, NextAction::Dub, Transport::Stopped));   // a restart: green, label PLAY
    CHECK(lastLabel(A1) == "PLAY" && lastLed(A1).colour == LV2_HMI_LED_Colour_Green && lastLed(A1).on == LV2_HMI_LED_Blink_Fast);
    b.update(wait(TrackState::Empty, NextAction::Rec, Transport::Stopped));   // a restart over an empty selected track: green
    CHECK(lastLabel(A1) == "PLAY" && lastLed(A1).colour == LV2_HMI_LED_Colour_Green && lastLed(A1).on == LV2_HMI_LED_Blink_Fast);
    b.update(wait(TrackState::Empty, NextAction::Rec, Transport::Running, true));   // a waiting arm: red, fast
    CHECK(lastLabel(A1) == "ARM" && lastLed(A1).colour == LV2_HMI_LED_Colour_Red && lastLed(A1).on == LV2_HMI_LED_Blink_Fast);
    b.update(view(TrackState::Recording, NextAction::Play));     // the wait is over: the state colour again
    CHECK(lastLed(A1).colour == LV2_HMI_LED_Colour_Red && lastLed(A1).on == LV2_HMI_LED_Blink_Mid);
}

static void labelsSentOnlyOnChange()
{
    gCalls.clear();
    ouro::HmiBridge b; b.setFeature(&gFake);
    b.addressed(ouro::kHmiRec, A1, kAllCaps);
    b.update(view(ouro::TrackState::Empty, ouro::NextAction::Rec));
    CHECK(lastLabel(A1) == "REC" && lastLed(A1).colour == LV2_HMI_LED_Colour_White && lastLed(A1).on == 0);
    size_t n = gCalls.size(); b.update(view(ouro::TrackState::Empty, ouro::NextAction::Rec));
    CHECK(gCalls.size() == n);
    b.update(view(ouro::TrackState::Recording, ouro::NextAction::Play));
    CHECK(lastLabel(A1) == "PLAY" && lastLed(A1).colour == LV2_HMI_LED_Colour_Red && lastLed(A1).on == LV2_HMI_LED_Blink_Mid && lastLed(A1).off == LV2_HMI_LED_Blink_Mid);
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub));
    CHECK(lastLabel(A1) == "DUB" && lastLed(A1).colour == LV2_HMI_LED_Colour_Green && lastLed(A1).on == 0);
    b.update(view(ouro::TrackState::Overdubbing, ouro::NextAction::Play));
    CHECK(lastLed(A1).colour == LV2_HMI_LED_Colour_Green && lastLed(A1).on == LV2_HMI_LED_Blink_Mid);
}

static void stopLabelFollowsTheSelectedTrack() {
    gCalls.clear(); ouro::HmiBridge b; b.setFeature(&gFake); b.addressed(ouro::kHmiStop, A1, kAllCaps);
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub, false, 1, true));  CHECK(lastLabel(A1) == "ON 2");
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub, false, 1, false)); CHECK(lastLabel(A1) == "OFF 2");
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub, false, 1, true, ouro::Transport::Stopped));
    CHECK(lastLabel(A1) == "PLAY 2");
    b.update(view(ouro::TrackState::Empty, ouro::NextAction::Rec, false, 1, true)); CHECK(lastLabel(A1) == "-");
}
static void stopLedShowsPlayStopAndTheTrack() {   // green playing with the track on (blinking while a stop finishes), red stopped, else off
    gCalls.clear(); ouro::HmiBridge b; b.setFeature(&gFake); b.addressed(ouro::kHmiStop, A1, kAllCaps);
    using ouro::TrackState; using ouro::NextAction; using ouro::Transport;
    b.update(view(TrackState::Playing, NextAction::Dub, false, 1, true));
    CHECK(lastLed(A1).colour == LV2_HMI_LED_Colour_Green && lastLed(A1).on == LV2_HMI_LED_Blink_None);
    b.update(view(TrackState::Playing, NextAction::Dub, false, 1, true, Transport::Stopping));
    CHECK(lastLed(A1).colour == LV2_HMI_LED_Colour_Green && lastLed(A1).on == LV2_HMI_LED_Blink_Mid && lastLed(A1).off == LV2_HMI_LED_Blink_Mid);
    b.update(view(TrackState::Playing, NextAction::Dub, false, 1, false));
    CHECK(lastLed(A1).colour == LV2_HMI_LED_Colour_Off);
    b.update(view(TrackState::Playing, NextAction::Dub, false, 1, false, Transport::Stopped));
    CHECK(lastLed(A1).colour == LV2_HMI_LED_Colour_Red && lastLed(A1).on == LV2_HMI_LED_Blink_None);
    b.update(view(TrackState::Empty, NextAction::Rec, false, 1, true, Transport::Stopped));
    CHECK(lastLed(A1).colour == LV2_HMI_LED_Colour_Off);
    const size_t n = gCalls.size(); b.update(view(TrackState::Empty, NextAction::Rec, false, 1, true, Transport::Stopped));
    CHECK(gCalls.size() == n);                     // unchanged: nothing sent
    gCalls.clear(); ouro::HmiBridge l; l.setFeature(&gFake); l.addressed(ouro::kHmiStop, A1, LV2_HMI_AddressingCapability_Label);
    l.update(view(TrackState::Playing, NextAction::Dub, false, 1, true)); CHECK(count("led") == 0);   // no LED capability
}
static void redoLabelShowsAvailability() {
    gCalls.clear(); ouro::HmiBridge b; b.setFeature(&gFake); b.addressed(ouro::kHmiRedo, A1, kAllCaps);
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub, false)); CHECK(lastLabel(A1) == "-");
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub, true));  CHECK(lastLabel(A1) == "REDO");
}

static void knobLabelsFollowTrack()
{
    gCalls.clear();
    ouro::HmiBridge b; b.setFeature(&gFake);
    b.addressed(ouro::kHmiOnOff, A2, kAllCaps);
    b.addressed(ouro::kHmiVolume, A3, kAllCaps);
    b.update(view(ouro::TrackState::Empty, ouro::NextAction::Rec, false, 1, false));
    CHECK(lastLabel(A2) == "OFF 2" && lastValue(A2) == "OFF" && lastLabel(A3) == "Vol 2");
    CHECK(lastValue(A3) == "<none>");
    b.update(view(ouro::TrackState::Empty, ouro::NextAction::Rec, false, 3, true));
    CHECK(lastLabel(A2) == "ON 4" && lastValue(A2) == "ON" && lastLabel(A3) == "Vol 4");
    gCalls.clear();   // toggling on/off on the same track re-sends the label
    b.update(view(ouro::TrackState::Empty, ouro::NextAction::Rec, false, 3, false));
    CHECK(count("label") == 1 && lastLabel(A2) == "OFF 4" && lastValue(A2) == "OFF");
    b.update(view(ouro::TrackState::Empty, ouro::NextAction::Rec, false, 3, true));
    CHECK(lastLabel(A2) == "ON 4");
}

static void readdressResends()
{
    gCalls.clear();
    ouro::HmiBridge b; b.setFeature(&gFake);
    b.addressed(ouro::kHmiRec, A1, kAllCaps);
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub));
    b.unaddressed(ouro::kHmiRec);
    size_t n = gCalls.size();
    b.update(view(ouro::TrackState::Recording, ouro::NextAction::Play));
    CHECK(gCalls.size() == n);                       // unaddressed: nothing sent
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub));
    b.addressed(ouro::kHmiRec, A2, kAllCaps);        // new handle, same view
    b.update(view(ouro::TrackState::Playing, ouro::NextAction::Dub));
    CHECK(lastLabel(A2) == "DUB" && lastLed(A2).colour == LV2_HMI_LED_Colour_Green);
}

static void capsRespected()
{
    gCalls.clear();
    ouro::HmiBridge b; b.setFeature(&gFake);
    b.addressed(ouro::kHmiRec, A1, LV2_HMI_AddressingCapability_Label);
    b.addressed(ouro::kHmiOnOff, A2, LV2_HMI_AddressingCapability_LED);
    b.update(view(ouro::TrackState::Recording, ouro::NextAction::Play));
    CHECK(count("led") == 0 && lastLabel(A1) == "PLAY");
    CHECK(count("label") == 1 && count("value") == 0);   // OnOff has no Label/Value cap
}

static void noFeatureNoCalls()
{
    gCalls.clear();
    ouro::HmiBridge b; b.setFeature(nullptr); b.addressed(ouro::kHmiRec, A1, kAllCaps);
    b.update(view(ouro::TrackState::Recording, ouro::NextAction::Play)); CHECK(gCalls.empty());
}

static void trimValueText()                                          // the Dwarf's text under Start and End
{
    gCalls.clear(); ouro::HmiBridge b; b.setFeature(&gFake);
    b.addressed(ouro::kHmiTrimStart, A1, kAllCaps); b.addressed(ouro::kHmiTrimEnd, A2, kAllCaps);
    auto v = view(ouro::TrackState::Playing, ouro::NextAction::Dub);
    b.update(v);
    CHECK(lastValue(A1) == "-" && lastValue(A2) == "-" && lastLabel(A1) == "Start" && lastLabel(A2) == "End");
    v.trimOpen = true; v.startUs = 12000; v.endUs = -3000; b.update(v);           // a recording: from the presses
    CHECK(lastValue(A1) == "+0.012 s" && lastValue(A2) == "-0.003 s");
    v.trimFile = true; v.startUs = 1482000; v.endUs = 4000000; b.update(v);       // a file: from its start
    CHECK(lastValue(A1) == "1.482 s" && lastValue(A2) == "4.000 s");
}

int main()
{
    trimValueText();
    labelsSentOnlyOnChange();
    recLabelShowsArmAndStop(); waitingBlinksFastInTheComingColour(); recLabelAndLedWhileANewPartWaits();
    stopLabelFollowsTheSelectedTrack(); stopLedShowsPlayStopAndTheTrack();
    redoLabelShowsAvailability();
    knobLabelsFollowTrack();
    readdressResends();
    capsRespected();
    noFeatureNoCalls();
    REPORT();
}
