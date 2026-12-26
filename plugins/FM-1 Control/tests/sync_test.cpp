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
#include <set>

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
        CHECK(kLang == 84 && kListKnob == 85, "parameters of 0.3 keep their numbers");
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
    // DX7 page: made-up drive with banks, single voices, a 2-bank file, a database and junk (run_tests.sh).
    {
        auto text = [&](int i) { std::string t; p.formatValue(i, p.get(i), t); return t; };
        auto last = [&](size_t from) { Bytes all = sent(); return Bytes(all.begin() + (long)from, all.end()); };
        auto tap = [&](int i) { p.set(i, 1); run(130); };
        auto rowOf = [&](const char* name) { for (int i = 0; i < 16; ++i) if (text(kRow + i).find(name) != std::string::npos) return kRow + i; return -1; };
        auto lit = [&] { int n = 0, at = -1; for (int i = 0; i < 48; ++i) if (p.getBool(kCell + i)) { ++n; at = i; } return n == 1 ? at : n ? -2 : -1; };
        auto key = [&](char c) { p.set(kKey, (float)(std::strchr(kKeyChars, c) - kKeyChars + 1)); run(60); };
        auto fits = [&] { for (int i = kListKnob; i < kNumParams; ++i) CHECK(text(i).size() <= 31, "too long: %s", text(i).c_str()); };
        run(600);
        const dx7::LibraryPtr lib = dx7::Scanner::current();
        CHECK(lib && lib->folders.size() == 3 && lib->banks == 6 && lib->patches == 5 * 32 + 5 && lib->unique.size() == 5 * 32 + 5, "library: %d folders %d banks %d patches",
              lib ? (int)lib->folders.size() : -1, lib ? lib->banks : -1, lib ? lib->patches : -1);
        CHECK(text(kRow) == "* FAVORIS" && text(kRow + 1) == "* TOUS LES PATCHS" && text(kRow + 5).empty(), "folders");
        size_t at = sent().size();
        tap(rowOf("banks"));
        CHECK(p.getInt(kTab) == 1 && text(kRow + 1) == "Bank 2" && text(kRow + 2) == "Bank 10 eleve" && p.getBool(kRow + 1), "a folder opens on its banks: %s, %s", text(kRow + 1).c_str(), text(kRow + 2).c_str());
        tap(kRow + 2);
        CHECK(p.getBool(kRow + 2) && !p.getBool(kRow + 1) && text(kCell + 4) == "05  TEN4" && text(kCell + 32).empty() && last(at).empty(), "a bank opens, nothing sent: %s", text(kCell + 4).c_str());
        p.set(kCell + 4, 1); run(400);
        Bytes v = last(at);
        CHECK(lit() == 4 && text(kNow) == "TEN4", "patch 5 current: %s", text(kNow).c_str());
        std::ifstream want(std::getenv("FM1_EXPECT"), std::ios::binary);
        const Bytes w((std::istreambuf_iterator<char>(want)), {});
        bool same = w.size() == 155 && v.size() == 1085;
        for (int i = 0; same && i < 155; ++i)
            same = v[i * 7] == 0xF0 && v[i * 7 + 1] == 0x43 && v[i * 7 + 2] == 0x10 && v[i * 7 + 3] * 128 + v[i * 7 + 4] == i && v[i * 7 + 5] == w[i] && v[i * 7 + 6] == 0xF7;
        CHECK(same, "voice as an independent decoder reads it (%zu bytes)", v.size());
        CHECK(p.getInt(idx("fm_algo")) == (int)w[134] && text(kInfo) == "1-32 sur 32 patchs", "algorithm shown, info: %s", text(kInfo).c_str());
        fits();
        // Endless knob: a fast turn sends only the last patch, and the knob is back in the middle.
        at = sent().size();
        for (int k = 0; k < 7; ++k) { p.set(kPatchKnob, kMid + 1); run(24); }
        run(400);
        CHECK(last(at).size() == 1085 && lit() > 4 && p.getInt(kPatchKnob) == kMid, "fast knob: %zu bytes, cell %d", last(at).size(), lit());
        // Notes pass while a patch is being sent, never inside one of its messages.
        at = sent().size();
        p.set(kNotes, 1); p.set(kResend, 1); run(50);
        for (int k = 0; k < 10; ++k) run(3, {mpc::MidiEvent::noteOn(0, 70 + k, 100)});
        run(400);
        v = last(at);
        int notes = 0, sys = 0;
        bool clean = true;
        for (size_t i = 0; i < v.size();)
            if (v[i] == 0xF0) { clean = clean && i + 7 <= v.size() && v[i + 6] == 0xF7; ++sys; i += 7; }
            else { clean = clean && v[i] == 0x90; ++notes; i += 3; }
        p.set(kNotes, 0); run(60); p.set(kNotes, 1); run(60);   // releases them
        CHECK(clean && notes == 10 && sys == 155, "interleaving: %d notes, %d changes", notes, sys);
        // Favourites: a standard .syx in the plugin's folder, on and off.
        const std::string fav = std::string(std::getenv("MPC_PLUGIN_FOLDER")) + "/" + dx7::kFavourites;
        auto favs = [&] { std::error_code e; const auto n = std::filesystem::file_size(fav, e); return e ? 0 : (int)n; };
        CHECK(!p.getBool(kFav) && favs() == 0, "no favourite yet");
        const std::string liked = text(kNow);
        tap(kFav); CHECK(p.getBool(kFav) && favs() == 163, "favourite stored");
        tap(kCell); CHECK(!p.getBool(kFav) && favs() == 163, "another patch is not one: %d", favs());
        tap(kFav); CHECK(p.getBool(kFav) && favs() == 326, "two favourites");
        p.set(kFav, 0); run(130); CHECK(!p.getBool(kFav) && favs() == 163, "taken off");
        p.set(kTab, 0); run(130); tap(kRow);
        CHECK(text(kCell) == liked && text(kCell + 1).empty() && text(kInfo) == "1-1 sur 1 patchs", "favourites: %s, %s", text(kCell).c_str(), text(kInfo).c_str());
        // Everything, its pages, and random over the whole list: follows its page, never twice the same, one send each.
        tap(kRow + 1);
        CHECK(text(kInfo).find("sur 165 patchs") != std::string::npos && text(kPatchPage).find(" / 4") != std::string::npos, "all: %s, page %s", text(kInfo).c_str(), text(kPatchPage).c_str());
        std::set<std::string> seen, pages;
        std::string before = text(kNow);
        for (int k = 0; k < 24; ++k)
        {
            at = sent().size();
            p.set(kRandom, 1); run(220);
            CHECK(!p.getBool(kRandom) && text(kNow) != before && lit() >= 0 && text(kCell + std::max(0, lit())) == text(kNow) && last(at).size() == 1085, "random: %s, cell %d, %zu bytes", text(kNow).c_str(), lit(), last(at).size());
            before = text(kNow); seen.insert(before); pages.insert(text(kPatchPage));
        }
        CHECK(seen.size() > 12 && pages.size() > 2, "random spread: %zu patches, %zu pages", seen.size(), pages.size());
        // Sounds, then a typed search that follows every key.
        p.set(kTab, 2); run(130);
        CHECK(text(kRow + 1) == "Basses" && text(kListPage) == "1 / 2", "sounds: %s, %s", text(kRow + 1).c_str(), text(kListPage).c_str());
        tap(kRow); CHECK(p.getBool(kKeys), "first line opens the keyboard");
        key('T'); key('E'); key('N'); key('1');
        CHECK(text(kQuery) == "TEN1_   11" && text(kCell) == "TEN1" && text(kCell + 1) == "TEN10", "typed: %s, %s", text(kQuery).c_str(), text(kCell + 1).c_str());
        key('!'); key('0');
        CHECK(text(kQuery) == "TEN1!0_   10", "without: %s", text(kQuery).c_str());
        key('<'); key('<'); key('|'); key('T'); key('W'); key('O'); key('3');
        CHECK(text(kQuery) == "TEN1|TWO3_   14", "or: %s", text(kQuery).c_str());
        key('='); CHECK(!p.getBool(kKeys) && text(kRow) == "* TEN1|TWO3" && p.getBool(kRow), "closed, result kept: %s", text(kRow).c_str());
        fits();
        // Project: the patch and the list come back, nothing is sent or touched; SEND sends it.
        tap(kCell + 2);
        const std::string now = text(kNow);
        void* chunk = nullptr;
        const VstIntPtr n = eff->dispatcher(eff, effGetChunk, 0, 0, &chunk, 0);
        const Bytes copy((uint8_t*)chunk, (uint8_t*)chunk + n);
        p.set(kTab, 0); run(130); tap(rowOf("Dexed Plus"));
        CHECK(text(kCell) == "01  DB VOICE 0" && text(kCell + 31) == "32  DB VOICE31" && text(kNow) == now && lit() == -1, "database: %s / %s", text(kCell).c_str(), text(kCell + 31).c_str());
        tap(kCell + 9);
        at = sent().size();
        const int f = favs();
        eff->dispatcher(eff, effSetChunk, 0, (VstIntPtr)copy.size(), (void*)copy.data(), 0); p.reset(); run(300);   // reset: what the framework does before the next block
        CHECK(text(kNow) == now && lit() == 2 && text(kRow) == "* TEN1|TWO3" && last(at).empty() && favs() == f, "project: %s, cell %d, %zu bytes sent", text(kNow).c_str(), lit(), last(at).size());
        CHECK(text(kInfo).find("Pas envoye") == 0, "info: %s", text(kInfo).c_str());
        p.set(kSendAll, 1); run(1500);
        v = last(at);
        CHECK(count(v, {0xF0, 0x43, 0x10}) == 155 && v[0] == 0xC0 && !p.getBool(kSendAll), "SEND ALL: preset, then the patch, then the controls");
        // Another preset: the FM-1 forgets the unsaved patch, and so does the page. A new search of the drives keeps the list.
        p.set(kPreset, 7); run(130);
        CHECK(text(kNow) == "-" && lit() == -1, "a preset change drops it");
        const std::string firstCell = text(kCell);
        p.set(kScan, 1); run(600);
        CHECK(text(kRow) == "* TEN1|TWO3" && text(kCell) == firstCell && dx7::Scanner::current() != lib, "search again keeps the list");
        // Names.
        const dx7::Search ep("ep|e piano", true);
        const dx7::Search bass(dx7::kSounds[0].any, true);
        CHECK(bass.match("SBASS 2") && bass.match("BS 1") && !bass.match("BASSOON  1"), "basses");
        CHECK(ep.match("E.PIANO  1") && ep.match("EP 2") && ep.match("SOFT EP2") && !ep.match("DEEP BASS") && !ep.match("EPIC"), "short words stand alone");
    }
    std::printf("%s fm1 sync_test\n", fails ? "FAIL" : "PASS");
    ::close(w);
    eff->dispatcher(eff, effClose, 0, 0, nullptr, 0.0f);
    return fails ? 1 : 0;
}
