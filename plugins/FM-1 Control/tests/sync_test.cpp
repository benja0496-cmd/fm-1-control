// Desktop test of FM-1 Control: the MIDI in both directions, without hardware.
// OB_MIDI_DEV = file receiving what the plugin sends; UB_MIDI_IN = FIFO standing in for the FM-1;
// FM1_ASOUND / FM1_DEVSND = made-up card lists.
#include "mpc_plugin.h"
#undef MPC_PLUGIN_ENTRY
#define MPC_PLUGIN_ENTRY(x)
#include "../src/FM1Control.cpp"
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>

static int fails = 0, g_begin[128], g_end[128];
static VstIntPtr host(AEffect*, VstInt32 op, VstInt32 i, VstIntPtr, void*, float)
{
    if (op == audioMasterVersion) return 2400;
    if (i >= 0 && i < 128) { if (op == audioMasterBeginEdit) ++g_begin[i]; if (op == audioMasterEndEdit) ++g_end[i]; }
    return 0;
}
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++fails; } } while (0)

using Bytes = std::vector<uint8_t>;
static Bytes sent() { std::ifstream f(std::getenv("OB_MIDI_DEV"), std::ios::binary); return Bytes(std::istreambuf_iterator<char>(f), {}); }
static int count(const Bytes& v, Bytes m)
{
    int n = 0;
    for (size_t i = 0; i + m.size() <= v.size(); ++i) n += std::equal(m.begin(), m.end(), v.begin() + (long)i);
    return n;
}
static int idx(const char* id) { for (int i = 0; i < fm1::kNumControls; ++i) if (!std::strcmp(fm1::kControls[i].id, id)) return kCtl + i; return -1; }
static int btn(const char* id) { for (int i = 0; i < fm1::kNumButtons; ++i) if (!std::strcmp(fm1::kButtons[i].id, id)) return kBtn + i; return -1; }

static void cards(const std::string& dir, std::vector<std::array<std::string, 3>> list)
{
    namespace fs = std::filesystem;
    fs::remove_all(dir); fs::create_directories(dir + "/snd");
    std::ofstream c(dir + "/cards");
    for (auto& k : list)
    {
        c << " " << k[0] << " [X              ]: USB-Audio - " << k[1] << "\n                      long name\n";
        fs::create_directories(dir + "/card" + k[0]);
        if (!k[2].empty()) std::ofstream(dir + "/card" + k[0] + "/usbid") << k[2] << "\n";
        std::ofstream(dir + "/snd/midiC" + k[0] + "D0") << "";
    }
}

int main()
{
    // Lists: every choice survives, and lies in its own equal band.
    for (const fm1::Control& c : fm1::kControls)
        for (int v = 0; v <= c.max; ++v)
        {
            const int cc = fm1::toCc(c, v);
            CHECK(cc >= 0 && cc <= 127 && fm1::fromCc(c, cc) == v, "%s %d -> %d", c.id, v, cc);
        }

    // Card choice.
    const std::string d = std::getenv("FM1_ASOUND");
    cards(d, {{"0", "MPC", ""}, {"1", "M-VAVE SMC-PAD", "4c4a:4155"}, {"2", "FM-1 Midi", "4c4a:1234"}});
    CHECK(fm1::findCard(-1) == 2, "FM-1 by name, got %d", fm1::findCard(-1));
    CHECK(fm1::findCard(1) == 1 && fm1::findCard(5) == -1, "fixed card");
    cards(d, {{"1", "M-VAVE SMC-PAD", "4c4a:4155"}});
    CHECK(fm1::findCard(-1) == -1, "another M-VAVE controller is not the FM-1");
    cards(d, {{"1", "USB Composite Device", "4c4a:1234"}});
    CHECK(fm1::findCard(-1) == 1, "the only JieLi device");
    cards(d, {{"1", "Some Synth", "1234:0001"}});
    CHECK(fm1::findCard(-1) == -1, "an unknown device is left alone");

    int w = ::open(std::getenv("UB_MIDI_IN"), O_RDWR | O_NONBLOCK);
    AEffect* eff = mpc::detail::createEffect(new FM1Control(), host);
    FM1Control& p = *static_cast<FM1Control*>(static_cast<mpc::Plugin*>(eff->object));
    p.prepare(44100, 128); p.reset();
    float l[128], r[128]; float* outs[2] = {l, r};
    double sumL = 0, sumR = 0; int frames = 0, crossings = 0; float last = 0; bool measure = false;
    auto run = [&](int ms, std::vector<mpc::MidiEvent> ev = {}) {
        for (int t = 0; t < ms; t += 3)
        {
            mpc::ProcessContext c; c.outputs = outs; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
            if (!t) { c.midi = ev.data(); c.numMidiEvents = (int)ev.size(); }
            p.process(c);
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
    };
    run(300);
    {   // Language: French at first, English on demand, and an older project (no "lang" saved) stays French.
        std::string a, b, c;
        std::this_thread::sleep_for(std::chrono::milliseconds(700)); p.formatValue(kStatus, 0, a);
        p.set(kLang, 1); std::this_thread::sleep_for(std::chrono::milliseconds(1200)); p.formatValue(kStatus, 0, b);
        p.set(kLang, 0); std::this_thread::sleep_for(std::chrono::milliseconds(1200)); p.formatValue(kStatus, 0, c);
        CHECK(a == c && a != b && (a == "CONNECTE" || a == "FM-1 NON TROUVE") && (b == "CONNECTED" || b == "FM-1 NOT FOUND"), "language: %s / %s", a.c_str(), b.c_str());
        CHECK(kLang == kAudio + 1 && kLang == kNumParams - 1, "language is the last parameter");
    }
    CHECK(sent().empty(), "nothing sent on load (%zu)", sent().size());

    p.set(idx("cutoff"), 50); p.set(idx("rv_mix"), 80); p.set(idx("va_wave"), 3); p.set(idx("dl_on"), 1); p.set(idx("volume"), 90);
    run(60);
    Bytes o = sent();
    CHECK(count(o, {0xB0, 74, 50}) == 1, "cutoff on ch 1");
    CHECK(count(o, {0xB1, 7, 80}) == 1, "reverb mix on ch 2");
    CHECK(count(o, {0xB0, 7, 90}) == 1, "volume on ch 1");
    CHECK(count(o, {0xB0, 24, 127}) == 1, "VA wave Square");
    CHECK(count(o, {0xB1, 8, 127}) == 1, "delay on");
    CHECK(o.size() == 15, "each sent once (%zu bytes)", o.size());

    p.set(idx("dl_on"), 0); run(30);
    CHECK(count(sent(), {0xB1, 8, 0}) == 1, "delay off again");

    // From the FM-1: moves the control, no echo, recorded as a gesture.
    uint8_t m[] = {0xB0, 74, 16, 0xB1, 7, 33, 0xB0, 58, 41, 0xC0, 9};
    CHECK(::write(w, m, sizeof m) == sizeof m, "fifo");
    run(120);
    CHECK(p.getInt(idx("cutoff")) == 16 && p.getInt(idx("rv_mix")) == 33 && p.getInt(idx("fm_algo")) == 10 && p.getInt(kPreset) == 9, "FM-1 -> plugin");
    CHECK(sent().size() == 18, "no echo (%zu)", sent().size());
    CHECK(g_begin[idx("cutoff")] == 1, "gesture begins");
    CHECK(p.getInt(idx("knob1")) == 16 && g_begin[idx("knob1")] == 0, "KNOB 1 shows the macro, not recorded");
    uint8_t ar[] = {0xB0, 87, 70, 0xB0, 88, 71};   // ATK, REL of the FM-1: not the preset's envelope
    CHECK(::write(w, ar, sizeof ar) == sizeof ar, "fifo"); run(60);
    CHECK(p.getInt(idx("knob3")) == 70 && p.getInt(idx("knob4")) == 71 && p.getInt(idx("attack")) == 0 && p.getInt(idx("release")) == 20, "ATK / REL");
    uint8_t en[] = {0xB0, 73, 5};
    CHECK(::write(w, en, 3) == 3, "fifo"); run(60);
    CHECK(p.getInt(idx("attack")) == 5 && p.getInt(idx("knob3")) == 70, "envelope attack leaves ATK alone");
    // The same move arriving through the MPC track right after is not sent back.
    CHECK(::write(w, m, 3) == 3, "fifo"); run(30);
    run(30, {mpc::MidiEvent::cc(0, 74, 12)});
    CHECK(sent().size() == 18 && p.getInt(idx("cutoff")) == 16, "track copy of the FM-1's own move ignored");
    run(450);
    CHECK(g_end[idx("cutoff")] >= 1, "gesture ends");

    // Track: notes, wheel, mapped CC, program change; NOTES off stops the notes only.
    run(30, {mpc::MidiEvent::noteOn(0, 60, 100), mpc::MidiEvent::cc(0, 1, 20), mpc::MidiEvent::cc(0, 52, 99)});
    o = sent();
    CHECK(count(o, {0x90, 60, 100}) == 1 && count(o, {0xB0, 1, 20}) == 1 && count(o, {0xB0, 52, 99}) == 1, "track MIDI");
    p.set(kNotes, 0); run(30, {mpc::MidiEvent::noteOn(0, 61, 100)});
    o = sent();
    CHECK(count(o, {0x80, 60, 0}) == 1 && count(o, {0x90, 61, 100}) == 0, "notes off");
    p.set(kPreset, 40); run(30);
    CHECK(count(sent(), {0xC0, 40}) == 1, "preset 041");

    // Button: press, release, pops up.
    p.set(btn("b_play"), 1); run(250);
    o = sent();
    CHECK(count(o, {0xB0, 112, 127}) == 1 && count(o, {0xB0, 112, 0}) == 1 && !p.getBool(btn("b_play")), "PLAY press");

    // SEND ALL: preset first, then only what differs from the defaults, never the four knobs.
    p.set(idx("knob1"), 10); run(30);
    uint8_t late[] = {0xB0, 74, 9};
    CHECK(::write(w, late, 3) == 3, "fifo"); run(60);
    CHECK(p.getInt(idx("knob1")) == 10 && p.getInt(idx("cutoff")) == 9, "a knob turned here does not jump back");
    CHECK(count(sent(), {0xB0, 85, 10}) == 1, "KNOB 1 sent once");
    size_t a = sent().size();
    p.set(kSendAll, 1); run(900);
    o = sent(); Bytes t(o.begin() + (long)a, o.end());
    int diff = 0; for (int i = 0; i < fm1::kFirstKnob; ++i) diff += p.getInt(kCtl + i) != fm1::kControls[i].def;
    CHECK(t.size() == 2u + 3u * (size_t)diff && t[0] == 0xC0 && t[1] == 40, "send all: %zu bytes, %d controls", t.size(), diff);
    CHECK(count(t, {0xB0, 85, 10}) == 0 && !p.getBool(kSendAll), "send all: knobs left out, released");

    // USB audio: 1 kHz tone, left -6 dB, right -12 dB, 24-bit packed, in real time.
    {
        auto next = std::chrono::steady_clock::now();
        for (int b = 0; b < 2400; ++b)
        {
            mpc::ProcessContext c; c.outputs = outs; c.numOutputs = 2; c.numFrames = 128; c.sampleRate = 44100;
            measure = b >= 700;
            p.process(c);
            if (measure) for (int i = 0; i < 128; ++i)
            {
                sumL += l[i] * l[i]; sumR += r[i] * r[i]; ++frames;
                crossings += last < 0 && l[i] >= 0; last = l[i];
            }
            next += std::chrono::nanoseconds(128 * 1000000000LL / 44100);
            std::this_thread::sleep_until(next);
        }
        const double rl = std::sqrt(sumL / frames), rr = std::sqrt(sumR / frames), hz = crossings * 44100.0 / frames;
        std::string s; p.formatValue(kAudio, 0, s);
        std::printf("audio: L %.3f R %.3f (expected 0.354 / 0.177), %.1f Hz, row: %s\n", rl, rr, hz, s.c_str());
        CHECK(std::fabs(rl - 0.3536) < 0.01 && std::fabs(rr - 0.1768) < 0.01 && std::fabs(hz - 1000) < 3, "audio");
    }
    std::printf("%s fm1 sync_test\n", fails ? "FAIL" : "PASS");
    ::close(w);
    eff->dispatcher(eff, effClose, 0, 0, nullptr, 0.0f);
    return fails ? 1 : 0;
}
