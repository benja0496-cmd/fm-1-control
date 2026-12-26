// FM-1 Control 0.5 - control panel for the M-VAVE FM-1 with Baud Girl's FM-1+VA firmware, version 102.
// Derived from NOXED "MPC USB Bridge" 0.3.1 (S-1 edition), GPL-3.0-or-later.
//
// Signal flow:
//   FM-1's USB audio --(capture thread, ub_alsa.h)--> ring --(ob_stream.h: resampler that follows the clock
//   drift between FM-1 and MPC)--> Level --> plugin output, i.e. this MPC track
//   MPC track  --notes, bend, wheel-->  FM-1's MIDI Channel
//   a control moved here             -> its CC on the MIDI Channel or the FX Channel (fm1_map.h)
//   a control moved on the FM-1      -> moves here (needs Send CC = On on the FM-1)
// The plugin writes to / reads from the FM-1's own USB MIDI port; the MPC host does not carry plugin MIDI.
//
// Parameters (order and ids permanent): 0..3 read-only rows (0 is nudged by the host on load: harmless),
// 4 Card, 5 MIDI Ch, 6 FX Ch, 7 Notes, 8 Preset, 9 Send All, 10.. controls, then buttons,
// then Level (USB audio), the Audio row, Language (0.3), then the DX7 page (0.5).

#include "mpc_plugin.h"

#include "ob_midi.h"
#include "ub_midiin.h"
#include "ub_alsa.h"
#include "fm1_find.h"
#include "fm1_map.h"
#include "dx7_library.h"
#include "dx7_search.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

enum ParamIndex { kStatus = 0, kDevice, kOutRow, kInRow, kCard, kMidiCh, kFxCh, kNotes, kPreset, kSendAll,
                  kCtl, kBtn = kCtl + fm1::kNumControls, kLevel = kBtn + fm1::kNumButtons, kAudio, kLang,
                  kListKnob, kPatchKnob, kTab, kListPrev, kListNext, kPatchPrev, kPatchNext, kRandom, kFav, kScan, kResend, kKeys, kKey,
                  kNow, kInfo, kListPage, kPatchPage, kQuery, kRow, kCell = kRow + 16, kNumParams = kCell + 48};
constexpr int kMaxCard = 31;
// Keyboard of the DX7 page: kKey = position here + 1. The last three: erase one, erase all, close.
constexpr char kKeyChars[] = "1234567890ABCDEFGHIJKLMNOPQRSTUVWXYZ &|!<#=";
constexpr int kNumKeys = (int)sizeof(kKeyChars) - 1;
constexpr int kRows = 16, kCells = 48, kTabs = 3, kMid = 60;
constexpr int kPresetBit = 63;
static_assert(fm1::kNumControls < kPresetBit, "bit 63 of the move masks is the preset");

int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

} // namespace

class FM1Control : public mpc::Plugin
{
public:
    FM1Control() : mpc::Plugin(makeInfo())
    {
        const char* ids[] = {"status", "device", "out", "in"};
        const char* names[] = {"Status", "Device", "To FM-1", "From FM-1"};
        for (int i = 0; i < 4; ++i)
        {
            mpc::Param p = mpc::floatParam(ids[i], names[i], 0.0f, 1.0f, 0.0f);
            p.automatable = false;
            addParam(p);
        }
        addParam(mpc::intParam("card", "Card", 0, kMaxCard + 1, 0));
        addParam(mpc::intParam("midich", "MIDI Ch", 1, 16, 1));
        addParam(mpc::intParam("fxch", "FX Ch", 1, 16, 2));
        addParam(mpc::boolParam("notes", "Notes", true));
        addParam(mpc::intParam("preset", "Preset", 0, 127, 0));
        mpc::Param all = mpc::boolParam("send_all", "Send All", false);
        all.automatable = false;
        addParam(all);
        for (int i = 0; i < 128; ++i) mainIndex_[i] = fxIndex_[i] = -1;
        for (int i = 0; i < fm1::kNumControls; ++i)
        {
            const fm1::Control& c = fm1::kControls[i];
            addParam(mpc::intParam(c.id, c.name, 0, c.max, c.def));
            (c.bus == fm1::Fx ? fxIndex_ : mainIndex_)[c.cc] = i;
            known_[i].store(c.def);
            knobSentMs_[i].store(-100000);
            knobOf_[i] = -1;
            fromFm1Ms_[i].store(-100000);
        }
        // On the Preset bank KNOB 1 and 2 report CC 74 and 71 (Brightness, Feedback); KNOB 3 and 4 (ATK, REL)
        // have no CC of their own and report CC 87 and 88 themselves.
        const int macros[] = {74, 71};
        for (int n = 0; n < 2; ++n) knobOf_[mainIndex_[macros[n]]] = fm1::kFirstKnob + n;
        for (const fm1::Button& b : fm1::kButtons)
        {
            mpc::Param p = mpc::boolParam(b.id, b.name, false);
            p.automatable = false;
            addParam(p);
        }
        addParam(mpc::floatParam("level", "Level", 0.0f, 1.0f, 0.89443f));   // 0 dB
        mpc::Param au = mpc::floatParam("audio", "USB Audio", 0.0f, 1.0f, 0.0f);
        au.automatable = false;
        addParam(au);
        mpc::Param lang = mpc::boolParam("lang", "Language", false);   // off = French, on = English
        lang.automatable = false;
        addParam(lang);
        for (const char* k : {"List", "Patch"})   // endless knobs: only the turn counts, they go back to the middle
        {
            mpc::Param p = mpc::intParam((std::string("dx_") + k).c_str(), (std::string("DX7 ") + k).c_str(), 0, kMid * 2, kMid);
            addParam(p);
        }
        mpc::Param tab = mpc::intParam("dx_tab", "DX7 Lists", 0, kTabs - 1, 0);
        tab.automatable = false;
        addParam(tab);
        auto touch = [this](const std::string& id, const std::string& name) {
            mpc::Param p = mpc::boolParam(id.c_str(), name.c_str(), false);
            p.automatable = false;
            addParam(p);
        };
        touch("dx_lprev", "List Page -"); touch("dx_lnext", "List Page +"); touch("dx_pprev", "Patch Page -"); touch("dx_pnext", "Patch Page +");
        touch("dx_random", "Random Patch"); touch("dx_fav", "Favourite"); touch("dx_scan", "Search Drives"); touch("dx_send", "Send Patch");
        touch("dx_keys", "Keyboard");
        mpc::Param key = mpc::intParam("dx_key", "Key", 0, kNumKeys, 0);
        key.automatable = false;
        addParam(key);
        touch("dx_now", "DX7 Now"); touch("dx_info", "DX7 Info"); touch("dx_lpage", "List Page"); touch("dx_ppage", "Patch Page"); touch("dx_query", "Search Text");
        for (int i = 0; i < kRows; ++i) touch("dx_r" + std::to_string(i + 1), "Row " + std::to_string(i + 1));
        for (int i = 0; i < kCells; ++i) touch("dx_c" + std::to_string(i + 1), "Cell " + std::to_string(i + 1));
        rows();
        capture_.start();
        midi_.start();
        midiIn_.start();
        if (!dx7::Scanner::current()) scanner_.start(std::getenv("FM1_PATCH_ROOTS") ? 0 : 4000);
        monitor_ = std::thread([this] { run(); });
    }

    ~FM1Control() override
    {
        stop_.store(true);
        if (monitor_.joinable()) monitor_.join();
        scanner_.stop();
        midiIn_.stop();
        midi_.stop();
        capture_.stop();
    }

    void prepare(double sampleRate, int) override
    {
        hostRate_ = sampleRate > 0 ? sampleRate : 44100.0;
        ready_.store(true);
        srcRate_ = 0.0;   // re-primed on the next block
        gain_ = 0.0f;
    }

    void reset() override
    {
        reader_.reset();
        midi_.releaseHeld();
        for (int b = 0; b < 64; ++b)
            if (editing_ & (1ull << b)) endHostEdit(paramOfBit(b));
        editing_ = 0;
        sendStep_ = -1;
        // A project load sends nothing by itself: what the controls hold now counts as known.
        for (int i = 0; i < fm1::kNumControls; ++i) known_[i].store(value(i));
        knownPreset_.store(getInt(kPreset));
        for (int i = 0; i < fm1::kNumButtons; ++i)
        {
            if (hold_[i] > 0) midi_.sendRaw((uint8_t)(0xB0 | mainCh()), (uint8_t)fm1::kButtons[i].cc, 0, 3);
            hold_[i] = 0;
            set(kBtn + i, 0.0f);
        }
        set(kSendAll, 0.0f);
    }

    void process(mpc::ProcessContext& ctx) override
    {
        audio(ctx.outputs[0], ctx.outputs[1], ctx.numFrames);
        const int ch = mainCh();
        if (wasPlaying_ && !ctx.transport.playing) midi_.releaseHeld();
        wasPlaying_ = ctx.transport.playing;
        const bool notes = getBool(kNotes);
        if (wasNotes_ && !notes) midi_.releaseHeld();
        wasNotes_ = notes;
        for (int i = 0; i < ctx.numMidiEvents; ++i) fromTrack(ctx.midi[i], ch, notes);
        syncToDevice(ch, ctx.numFrames, ctx.sampleRate);
        buttons(ch, ctx.numFrames, ctx.sampleRate);
        reportMoves(ctx.numFrames, ctx.sampleRate);
    }

    // The project keeps the patch itself and which list is open.
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string k = "DX2\n" + savedSource_ + "\n";
        out.assign(k.begin(), k.end());
        if (hasPatch_.load()) out.insert(out.end(), savedVoice_.begin(), savedVoice_.end());
    }
    void loadExtraState(const uint8_t* data, size_t size) override
    {
        const std::string k((const char*)data, size);
        const size_t b = k.find('\n', 4);
        std::lock_guard<std::mutex> lock(mutex_);
        loadedPatch_ = false;
        if (k.compare(0, 4, "DX2\n") == 0 && b != std::string::npos)
        {
            loadedSource_ = k.substr(4, b - 4);
            if (size - b - 1 == (size_t)dx7::kVoice) { loadedPatch_ = true; loadedVoice_ = dx7::tidy(data + b + 1); }
        }
        adopt_.store(true);
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        const int v = (int)std::lround(plain);
        if (index >= kListKnob)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (index == kListKnob) out = listText_;
            else if (index == kPatchKnob || index == kNow) out = nowText_;
            else if (index >= kInfo && index <= kQuery) out = lines_[index - kInfo];
            else if (index >= kCell) out = cellText_[index - kCell];
            else if (index >= kRow) out = rowText_[index - kRow];
            else if (index == kTab || index == kKey) out = std::to_string(v);
            else out = v ? "On" : "Off";
            return true;
        }
        if (index >= kCtl && index < kBtn)
        {
            const fm1::Control& c = fm1::kControls[index - kCtl];
            static const char* waves[] = {"Sine", "Saw", "Tri", "Square"};
            static const char* types[] = {"LP12", "LP24", "BP", "HP"};
            static const char* fx[] = {"Low Pass", "Band Pass", "High Pass"};
            static const char* rooms[] = {"Room", "Hall", "Plate"};
            static const char* keys[] = {"0", "33", "67", "100"};
            if (c.kind == fm1::Toggle) out = v ? "On" : "Off";
            else if (c.kind == fm1::Percent) out = std::to_string((v * 100 + 63) / 127);
            else if (c.bus == fm1::Main && c.cc == 24) out = waves[v & 3];
            else if (c.bus == fm1::Main && c.cc == 31) out = types[v & 3];
            else if (c.bus == fm1::Main && c.cc == 56) out = keys[v & 3];
            else if (c.bus == fm1::Main && c.cc == 58) out = std::to_string(v + 1);
            else if (c.bus == fm1::Fx && c.cc == 1) out = fx[std::min(v, 2)];
            else if (c.bus == fm1::Fx && c.cc == 5) out = rooms[std::min(v, 2)];
            else out = std::to_string(v);
            return true;
        }
        switch (index)
        {
            case kMidiCh:
            case kFxCh: out = "Ch " + std::to_string(v); return true;
            case kNotes: out = v ? "On" : "Off"; return true;
            case kPreset: { char b[16]; std::snprintf(b, sizeof(b), "%03d", v + 1); out = b; return true; }
            case kLang: out = v ? "English" : "Francais"; return true;
            case kSendAll: out = v ? "..." : "Send"; return true;
            default: break;
        }
        if (index == kLevel)
        {
            const float g = plain * plain * 1.25f;
            char b[24];
            std::snprintf(b, sizeof(b), "%.1f dB", std::round(200.0f * std::log10(g)) / 10.0f + 0.0f);
            out = g < 1e-5f ? "-inf dB" : b;
            return true;
        }
        if (index > kCard && index != kAudio) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        if (index == kCard)
        {
            if (v == 0) { out = "Auto"; return true; }
            out = "Card " + std::to_string(v - 1) + ": ";
            for (const fm1::Card& c : cards_) if (c.num == v - 1) { out += c.name; return true; }
            out += "-";
            return true;
        }
        out = rows_[index == kAudio ? 4 : index];
        return true;
    }

private:
    int value(int i) const { return std::max(0, std::min(fm1::kControls[i].max, getInt(kCtl + i))); }
    int mainCh() const { return getInt(kMidiCh) - 1; }
    int fxCh() const { return getInt(kFxCh) - 1; }
    static int paramOfBit(int b) { return b == kPresetBit ? kPreset : kCtl + b; }

    // Audio thread: the FM-1's USB audio at the MPC's rate, silence while there is none.
    void audio(float* l, float* r, int n)
    {
        const double rate = capture_.rate();
        if (capture_.state() != ub::Capture::kStreaming || rate <= 0)
        {
            reader_.reset();
            srcRate_ = 0.0;
            gain_ = 0.0f;
            std::fill(l, l + n, 0.0f);
            std::fill(r, r + n, 0.0f);
            return;
        }
        if (rate != srcRate_)
        {
            srcRate_ = rate;
            const int per = capture_.period();
            reader_.prepare(rate, hostRate_, per > 0 ? per : 128);
        }
        reader_.read(capture_.ring, l, r, n);
        const float lv = get(kLevel), target = lv * lv * 1.25f;
        float g = gain_, pk = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            g += (target - g) * 0.002f;
            l[i] *= g;
            r[i] *= g;
            pk = std::max(pk, std::max(std::fabs(l[i]), std::fabs(r[i])));
        }
        gain_ = g;
        if (pk > peak_.load()) peak_.store(pk);
    }

    // Audio thread: MIDI of the MPC track. Mapped CCs move the control, whose value is then sent like a knob
    // turn. CC 1, 2, 4, 11, 64 stay performance controllers; CC 7 is the volume. The other effect CCs (0-23)
    // of the track move the effects.
    void fromTrack(const mpc::MidiEvent& e, int ch, bool notes)
    {
        const uint8_t st = e.data[0] & 0xF0;
        if (st == 0xC0)
        {
            set(kPreset, (float)(e.data[1] & 127));
            trackMoved_ |= 1ull << kPresetBit;
            return;
        }
        if (st == 0xB0)
        {
            const int cc = e.data[1] & 127;
            int k = mainIndex_[cc];
            if (k < 0 && cc < 24 && cc != 1 && cc != 2 && cc != 4 && cc != 11) k = fxIndex_[cc];
            if (k >= 0)
            {
                // The FM-1's own knob move also reaches the track when the MPC listens to the FM-1:
                // do not send the older value back while the knob is turning.
                if (nowMs() - fromFm1Ms_[k].load() < 250) return;
                set(kCtl + k, (float)fm1::fromCc(fm1::kControls[k], e.data[2] & 127));
                trackMoved_ |= 1ull << k;
                return;
            }
        }
        if (!notes && (st == 0x90 || st == 0x80)) return;
        midi_.process(e.data, e.size, ch);
    }

    void sendControl(int i, int v)
    {
        const fm1::Control& c = fm1::kControls[i];
        const int ch = c.bus == fm1::Fx ? fxCh() : mainCh();
        midi_.sendRaw((uint8_t)(0xB0 | ch), (uint8_t)c.cc, (uint8_t)fm1::toCc(c, v), 3);
        known_[i].store(v);
        if (i >= fm1::kFirstKnob) knobSentMs_[i].store(nowMs());
        mirror(i, v);
    }

    // KNOB 1 and 2 show the same value as the macro they stand for. Display only: nothing is sent for it, and a
    // knob being turned here is left alone (the FM-1 may report the macro it moved, a little late).
    void mirror(int i, int v)
    {
        const int k = knobOf_[i];
        if (k < 0 || nowMs() - knobSentMs_[k].load() < 400) return;
        fromFm1Ms_[k].store(nowMs());   // syncToDevice leaves it alone while value and "known" change
        set(kCtl + k, (float)v);
        known_[k].store(v);
        mirrored_.fetch_or(1ull << k);
    }

    // Audio thread. SEND ALL: the preset, a 150 ms pause for the FM-1 to load it, then one control per block,
    // only those moved away from the plugin's default (the others were never set here, so the preset keeps them).
    void syncToDevice(int ch, int frames, double sr)
    {
        const int p = getInt(kPreset);
        const bool fire = getBool(kSendAll) && sendStep_ < 0;
        if (fire || p != knownPreset_.load())
        {
            midi_.sendRaw((uint8_t)(0xC0 | ch), (uint8_t)p, 0, 2);
            knownPreset_.store(p);
        }
        for (int i = 0; i < fm1::kNumControls; ++i)
        {
            if (value(i) == known_[i].load() || nowMs() - fromFm1Ms_[i].load() < 5) continue;
            sendControl(i, value(i));
        }
        if (fire)
        {
            const bool patch = hasPatch_.load();   // the preset change dropped it on the FM-1: send it again, then the controls
            sendStep_ = 0;
            sendWait_ = (int)(sr * (patch ? 0.6 : 0.15));
            if (patch) resendAt_.store(nowMs() + 150);
        }
        if (sendStep_ < 0) return;
        if (sendWait_ > 0) { sendWait_ -= frames; return; }
        while (sendStep_ < fm1::kFirstKnob)
        {
            const int i = sendStep_++;
            if (value(i) != fm1::kControls[i].def) { sendControl(i, value(i)); return; }
        }
        sendStep_ = -1;
        set(kSendAll, 0.0f);
        notifyHostParameterChanged(kSendAll);
    }

    // Audio thread: a touched button is a short press (80 ms) on the FM-1, then it pops back up.
    void buttons(int ch, int frames, double sr)
    {
        for (int i = 0; i < fm1::kNumButtons; ++i)
        {
            const uint8_t cc = (uint8_t)fm1::kButtons[i].cc;
            if (hold_[i] > 0)
            {
                if ((hold_[i] -= frames) > 0) continue;
                hold_[i] = 0;
                midi_.sendRaw((uint8_t)(0xB0 | ch), cc, 0, 3);
                set(kBtn + i, 0.0f);
                notifyHostParameterChanged(kBtn + i);
            }
            else if (getBool(kBtn + i))
            {
                midi_.sendRaw((uint8_t)(0xB0 | ch), cc, 127, 3);
                hold_[i] = std::max(1, (int)(sr * 0.08));
            }
        }
    }

    // Receiver thread: the port belongs to the FM-1, so its output channel does not matter, except that
    // CC 7 is Reverb Mix on the FX Channel and the volume elsewhere.
    void fromDevice(uint8_t status, uint8_t d1, uint8_t d2)
    {
        const int st = status & 0xF0, ch = status & 15;
        if (st == 0xB0)
        {
            const int cc = d1 & 127;
            int k = ch == fxCh() ? fxIndex_[cc] : -1;
            if (k < 0) k = mainIndex_[cc];
            if (k < 0 && cc != 1 && cc != 2 && cc != 4) k = fxIndex_[cc];
            if (k < 0) return;
            const int v = fm1::fromCc(fm1::kControls[k], d2 & 127);
            fromFm1Ms_[k].store(nowMs());
            set(kCtl + k, (float)v);   // the audio thread leaves this control alone for 5 ms (syncToDevice),
            known_[k].store(v);        // so it never sees the value and "known" out of step
            dirty_.fetch_or(1ull << k);
            mirror(k, v);
        }
        else if (st == 0xC0)
        {
            set(kPreset, (float)(d1 & 127));   // value first: at worst the same preset is sent back once
            knownPreset_.store(d1 & 127);
            dirty_.fetch_or(1ull << kPresetBit);
        }
    }

    // Audio thread: FM-1 moves are reported as edit gestures so the MPC can record them as automation.
    void reportMoves(int frames, double sr)
    {
        const uint64_t dev = dirty_.exchange(0);
        const uint64_t trk = (trackMoved_ | mirrored_.exchange(0)) & ~dev;   // told to the host, not recorded
        trackMoved_ = 0;
        for (int b = 0; b < 64; ++b)
        {
            const uint64_t bit = 1ull << b;
            if (dev & bit)
            {
                if (!(editing_ & bit)) { beginHostEdit(paramOfBit(b)); editing_ |= bit; }
                notifyHostParameterChanged(paramOfBit(b));
                idle_[b] = 0;
            }
            else if (trk & bit) notifyHostParameterChanged(paramOfBit(b));
            else if ((editing_ & bit) && (idle_[b] += frames) > (int)(sr * 0.3))
            {
                endHostEdit(paramOfBit(b));
                editing_ &= ~bit;
            }
        }
    }

    void run()
    {
        while (!stop_.load())
        {
            for (int i = 0; i < 20 && !stop_.load(); ++i)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                if (ready_.load() && !isLoadingState()) browse();   // not before the MPC has finished opening the plugin
            }
            if (stop_.load()) break;
            if (rows()) requestDisplayUpdate();
        }
    }

    // ---- DX7 page (monitor thread) ----
    void show(int param, float v)
    {
        if (get(param) == v) return;
        set(param, v);
        notifyHostParameterChanged(param);
    }
    bool pressed(int param)
    {
        if (!getBool(param)) return false;
        show(param, 0.0f);
        return true;
    }

    // The right side shows one of these; the key is what a project remembers.
    enum Source { kFavs, kAll, kFolderAll, kOneBank, kSound, kTyped };

    // 40 times a second: what was touched, what to open, what to send, what the page shows.
    void browse()
    {
        const int64_t now = nowMs();
        bool redraw = false;
        const dx7::LibraryPtr lib = dx7::Scanner::current();
        if (adopt_.exchange(false))   // a project was opened: its patch is shown, nothing is sent by itself
        {
            std::lock_guard<std::mutex> lock(mutex_);
            wanted_ = loadedSource_;
            patchOn_ = loadedPatch_;
            cur_ = loadedVoice_;
            sendAt_ = 0;
            sent_ = false;
            presetSeen_ = getInt(kPreset);
            fav_ = -1;
            // The lit lines and buttons saved with it are no touches.
            for (int i : {kListPrev, kListNext, kPatchPrev, kPatchNext, kRandom, kScan, kResend, kKeys, kKey}) show(i, 0.0f);
            show(kListKnob, (float)kMid);
            show(kPatchKnob, (float)kMid);
            for (int i = 0; i < kRows; ++i) show(kRow + i, rowLit_[i] ? 1.0f : 0.0f);
            for (int i = 0; i < kCells; ++i) show(kCell + i, cellLit_[i] ? 1.0f : 0.0f);
            show(kFav, favLit_ ? 1.0f : 0.0f);
            tab_ = std::max(0, std::min(kTabs - 1, getInt(kTab)));
            keys_ = false;
            redraw = reopen_ = true;
        }
        if (lib != lib_) { lib_ = lib; redraw = reopen_ = true; }
        if (reopen_ && lib_) { reopen_ = false; reopen(); }
        if (pressed(kScan)) { scanner_.start(0); redraw = true; }
        if (pressed(kResend) && patchOn_) sendAt_ = now;
        const int64_t again = resendAt_.load();
        if (again && now >= again) { resendAt_.store(0); if (patchOn_) sendAt_ = now; }
        // Another preset on the FM-1 drops the unsaved patch there, so it is not the current one here either.
        const int preset = getInt(kPreset);
        if (preset != presetSeen_) { presetSeen_ = preset; if (patchOn_) { patchOn_ = false; at_ = -1; sendAt_ = 0; redraw = true; } }

        if (getInt(kTab) != tab_) { tab_ = std::max(0, std::min(kTabs - 1, getInt(kTab))); showRow(); redraw = true; }
        const int rows = listSize();
        if (pressed(kListPrev)) { top_[tab_] = std::max(0, top_[tab_] - kRows); redraw = true; }
        if (pressed(kListNext)) { if (top_[tab_] + kRows < rows) top_[tab_] += kRows; redraw = true; }
        if (pressed(kPatchPrev)) { page_ = std::max(0, page_ - 1); redraw = true; }
        if (pressed(kPatchNext)) { if ((page_ + 1) * kCells < viewSize()) ++page_; redraw = true; }
        const int turn = knob(kListKnob);
        if (turn && rows) { activate(std::max(0, std::min(rows - 1, activeRow() + turn)), true); showRow(); redraw = true; }
        for (int i = 0; i < kRows; ++i)
            if (getBool(kRow + i) != rowLit_[i]) { if (getBool(kRow + i) && top_[tab_] + i < rows) activate(top_[tab_] + i, false); redraw = true; break; }

        int pick = -1;
        const int size = viewSize();
        for (int i = 0; i < kCells; ++i)
            if (getBool(kCell + i) != cellLit_[i]) { if (getBool(kCell + i)) pick = page_ * kCells + i; redraw = true; break; }
        const int step = knob(kPatchKnob);
        if (step && size) pick = std::max(0, std::min(size - 1, (at_ < 0 && step > 0 ? -1 : at_) + step));
        if (pressed(kRandom)) { pick = randomPick(); redraw = true; }
        if (pick >= 0 && pick < viewSize()) { play(pick, now + (step ? 70 : 1)); redraw = true; }   // a fast knob sends only where it stops

        if (const int k = getInt(kKey)) { show(kKey, 0.0f); type(k); redraw = true; }
        if (getBool(kKeys) != keys_) { keys_ = getBool(kKeys); if (keys_) { query_.clear(); found_ = -1; } redraw = true; }

        const bool favTouched = getBool(kFav) != favLit_;
        if (fav_ < 0) { fav_ = patchOn_ && favourites_.has(cur_); redraw = true; }
        if (!patchOn_) fav_ = 0;
        if (favTouched)
        {
            if (patchOn_ && favourites_.toggle(cur_)) { fav_ = !fav_; if (source_ == kFavs) open(kFavs, "", 0); }
            redraw = true;
        }

        if (sendAt_ && now >= sendAt_)
        {
            sendAt_ = 0;
            if (patchOn_ && midi_.isOpen())
            {
                midi_.sendVoice(cur_.data());
                const int a = mainIndex_[58];   // ALGORITHM follows, without being sent
                fromFm1Ms_[a].store(nowMs());
                set(kCtl + a, (float)cur_[134]);
                known_[a].store(cur_[134]);
                notifyHostParameterChanged(kCtl + a);
                sent_ = true;
            }
            redraw = true;
        }
        if (redraw) mirror();
        if (redraw || ++textTick_ >= 8) { textTick_ = 0; if (texts() || redraw) requestDisplayUpdate(); }
    }

    int knob(int param)   // how far it was turned; back to the middle for the next turn
    {
        const int d = getInt(param) - kMid;
        if (d) show(param, (float)kMid);
        return d > 1 ? (d + 1) / 2 : d < -1 ? (d - 1) / 2 : d;
    }

    // ---- left list: folders, the banks of one folder, or sounds ----
    const dx7::Folder* folder() const { return lib_ && folder_ < (int)lib_->folders.size() ? &lib_->folders[(size_t)folder_] : nullptr; }
    int listSize() const
    {
        if (tab_ == 0) return 2 + (lib_ ? (int)lib_->folders.size() : 0);
        if (tab_ == 1) return folder() ? 1 + (int)folder()->banks.size() : 0;
        return 1 + dx7::kNumSounds;
    }
    std::string listText(int i, bool en) const
    {
        if (tab_ == 0) return i == 0 ? (en ? "* FAVOURITES" : "* FAVORIS") : i == 1 ? (en ? "* ALL PATCHES" : "* TOUS LES PATCHS") : dx7::plain(lib_->folders[(size_t)i - 2].name, 31);
        if (tab_ == 1) return i == 0 ? (en ? "* WHOLE FOLDER" : "* TOUT LE DOSSIER") : dx7::plain(folder()->banks[(size_t)i - 1].name, 31);
        return i == 0 ? (typed_.empty() ? (en ? "* TYPE A NAME..." : "* TAPER UN NOM...") : dx7::plain("* " + typed_, 31)) : en ? dx7::kSounds[i - 1].en : dx7::kSounds[i - 1].fr;
    }
    int activeRow() const   // the line of this list that the right side comes from, or -1
    {
        if (tab_ == 0) return source_ == kFavs ? 0 : source_ == kAll ? 1 : source_ == kFolderAll || source_ == kOneBank ? folder_ + 2 : -1;
        if (tab_ == 1) return source_ == kFolderAll ? 0 : source_ == kOneBank ? bank_ + 1 : -1;
        return source_ == kTyped ? 0 : source_ == kSound ? sound_ + 1 : -1;
    }
    void showRow() { const int r = activeRow(); if (r >= 0) top_[tab_] = r / kRows * kRows; if (top_[tab_] >= listSize()) top_[tab_] = 0; }

    void activate(int i, bool byKnob)
    {
        if (tab_ == 0)
        {
            if (i < 2) { open(i == 0 ? kFavs : kAll, "", 0); return; }
            folder_ = i - 2;
            open(kOneBank, "", 0);
            top_[1] = 0;
            if (!byKnob) { tab_ = 1; show(kTab, 1.0f); }   // a folder opens on its banks
        }
        else if (tab_ == 1) { if (i == 0) open(kFolderAll, "", 0); else open(kOneBank, "", i - 1); }
        else if (i > 0) open(kSound, "", i - 1);
        else if (byKnob) { if (!typed_.empty()) open(kTyped, typed_, 0); }
        else { keys_ = true; query_.clear(); found_ = -1; show(kKeys, 1.0f); }
    }

    // ---- right side ----
    int viewSize() const { return source_ == kFavs ? (int)favs_.size() : (int)view_.size(); }
    std::string viewName(int i) const { return source_ == kFavs ? dx7::nameOf(favs_[(size_t)i]) : lib_->name(view_[(size_t)i]); }

    void open(Source s, const std::string& text, int n)
    {
        source_ = s;
        view_.clear();
        favs_.clear();
        page_ = 0;
        at_ = -1;
        std::string key;
        auto whole = [&](uint32_t b) { for (size_t v = 0; v < folder()->banks[b].tags.size(); ++v) view_.push_back({(uint32_t)folder_, b, (uint8_t)v}); };
        if (s == kFavs) { favs_ = favourites_.read(); key = "favs"; }
        else if (!lib_) return;
        else if (s == kAll) { view_ = lib_->unique; key = "all"; }
        else if (s == kFolderAll && folder()) { for (uint32_t b = 0; b < folder()->banks.size(); ++b) whole(b); key = "folder:" + folder()->path; }
        else if (s == kOneBank && folder()) { bank_ = std::max(0, std::min(n, (int)folder()->banks.size() - 1)); whole((uint32_t)bank_); key = "bank:" + folder()->banks[(size_t)bank_].key; }
        else if (s == kSound || s == kTyped)
        {
            const dx7::Search q(s == kSound ? dx7::kSounds[n].any : text, s == kSound);
            for (const dx7::Ref& r : lib_->unique) if (q.match(lib_->name(r))) view_.push_back(r);
            if (s == kSound) { sound_ = n; key = "sound:" + std::to_string(n); } else { typed_ = text; key = "text:" + text; }
        }
        if (patchOn_) locate();
        wanted_ = key;
        std::lock_guard<std::mutex> lock(mutex_);
        savedSource_ = key;
    }
    void locate()   // the current patch in this list, if it is there
    {
        const uint64_t h = dx7::tagOf(cur_).hash;
        for (int i = 0; i < viewSize() && at_ < 0; ++i)
            if (source_ == kFavs ? favs_[(size_t)i] == cur_ : lib_->bank(view_[(size_t)i]).tags[view_[(size_t)i].slot].hash == h) at_ = i;
        if (at_ >= 0) page_ = at_ / kCells;
    }

    // After a search of the drives or a project load: the same list as before, wherever it is now.
    void reopen()
    {
        const std::string w = wanted_;
        const size_t c = w.find(':');
        const std::string kind = w.substr(0, c), rest = c == std::string::npos ? "" : w.substr(c + 1);
        const int page = page_;
        folder_ = std::max(0, std::min(folder_, (int)lib_->folders.size() - 1));
        if (kind == "favs") open(kFavs, "", 0);
        else if (kind == "all") open(kAll, "", 0);
        else if (kind == "sound") open(kSound, "", std::max(0, std::min(dx7::kNumSounds - 1, std::atoi(rest.c_str()))));
        else if (kind == "text") open(kTyped, rest, 0);
        else
        {
            bool done = false;
            for (size_t f = 0; f < lib_->folders.size() && !done; ++f)
            {
                const dx7::Folder& d = lib_->folders[f];
                if (kind == "folder" && d.path == rest) { folder_ = (int)f; open(kFolderAll, "", 0); done = true; }
                for (size_t b = 0; kind == "bank" && b < d.banks.size() && !done; ++b)
                    if (d.banks[b].key == rest) { folder_ = (int)f; open(kOneBank, "", (int)b); done = true; }
            }
            if (!done) { open(lib_->folders.empty() ? kAll : kOneBank, "", 0); if (!w.empty()) page_ = 0; }
        }
        if (at_ < 0 && page * kCells < viewSize()) page_ = page;
        showRow();
    }

    void play(int i, int64_t when)
    {
        dx7::Voice v;
        if (source_ == kFavs) v = favs_[(size_t)i];
        else if (!lib_->bank(view_[(size_t)i]).load(view_[(size_t)i].slot, v)) { missing_ = true; return; }
        missing_ = false;
        cur_ = v;
        patchOn_ = true;
        sent_ = false;
        at_ = i;
        page_ = i / kCells;
        sendAt_ = when;
        fav_ = -1;
    }

    // Any patch of the list on the right (of everything when that list is empty), never the same twice running.
    int randomPick()
    {
        if (viewSize() == 0 && lib_ && !lib_->unique.empty()) open(kAll, "", 0);
        const int n = viewSize();
        if (n < 2) return n - 1;
        const int r = (int)(random_() % (uint32_t)(at_ >= 0 ? n - 1 : n));
        return at_ >= 0 && r >= at_ ? r + 1 : r;
    }

    void type(int k)
    {
        const char c = k >= 1 && k <= kNumKeys ? kKeyChars[k - 1] : '=';
        if (c == '=') { keys_ = false; show(kKeys, 0.0f); return; }
        if (c == '#') query_.clear();
        else if (c == '<') { if (!query_.empty()) query_.pop_back(); }
        else if (query_.size() < 24) query_ += c;
        found_ = -1;
        if (dx7::Search(query_, false).empty()) return;
        open(kTyped, query_, 0);   // the list behind follows every key
        found_ = viewSize();
        if (tab_ != 2) { tab_ = 2; show(kTab, 2.0f); }
        top_[2] = 0;
    }

    void mirror()
    {
        const int rows = listSize(), active = activeRow();
        for (int i = 0; i < kRows; ++i) { rowLit_[i] = top_[tab_] + i < rows && top_[tab_] + i == active; show(kRow + i, rowLit_[i] ? 1.0f : 0.0f); }
        for (int i = 0; i < kCells; ++i) { cellLit_[i] = at_ >= 0 && page_ * kCells + i == at_; show(kCell + i, cellLit_[i] ? 1.0f : 0.0f); }
        favLit_ = fav_ == 1;
        show(kFav, favLit_ ? 1.0f : 0.0f);
        hasPatch_.store(patchOn_);
        std::lock_guard<std::mutex> lock(mutex_);
        savedVoice_ = cur_;
    }

    // Every text fits the 31 characters a parameter can show.
    bool texts()
    {
        const bool en = getBool(kLang);
        const int rows = listSize(), size = viewSize(), first = page_ * kCells;
        std::string row[kRows], cell[kCells], line[4], list, name = patchOn_ ? dx7::nameOf(cur_) : "-";
        if (patchOn_ && name.empty()) name = "(...)";
        for (int i = 0; i < kRows && top_[tab_] + i < rows; ++i) row[i] = listText(top_[tab_] + i, en);
        for (int i = 0; i < kCells && first + i < size; ++i)
        {
            char n[16] = "";
            if (source_ == kOneBank) std::snprintf(n, sizeof(n), "%02d  ", first + i + 1);
            cell[i] = n + viewName(first + i);
        }
        list = activeRow() >= 0 ? listText(activeRow(), en) : "-";
        std::string& info = line[0];
        if (scanner_.busy()) info = (en ? "Searching... " : "Recherche... ") + std::to_string(scanner_.seen()) + (en ? " files" : " fichiers");
        else if (missing_) info = en ? "File gone: touch DRIVES" : "Fichier absent : DISQUES";
        else if (patchOn_ && !midi_.isOpen()) info = en ? "FM-1 not connected" : "FM-1 non connecte";
        else if (patchOn_ && !sent_ && !sendAt_) info = en ? "Not sent yet: touch SEND" : "Pas envoye : RENVOYER";
        else if (!lib_ || lib_->folders.empty()) info = en ? "No DX7 bank (.syx) found" : "Aucune banque DX7 (.syx)";
        else if (!size) info = source_ == kFavs ? (en ? "No favourite yet" : "Aucun favori") : (en ? "Nothing found" : "Rien trouve");
        else info = std::to_string(first + 1) + "-" + std::to_string(std::min(size, first + kCells)) + (en ? " of " : " sur ") + std::to_string(size) + (en ? " patches" : " patchs");
        auto pages = [](int at, int n, int per) { return std::to_string(at / per + 1) + " / " + std::to_string(std::max(1, (n + per - 1) / per)); };
        line[1] = pages(top_[tab_], rows, kRows);
        line[2] = pages(first, size, kCells);
        line[3] = query_ + "_" + (found_ >= 0 ? "   " + std::to_string(found_) : "");
        std::lock_guard<std::mutex> lock(mutex_);
        bool changed = false;
        auto put = [&](std::string& to, const std::string& from) { if (to != from) { to = from; changed = true; } };
        for (int i = 0; i < kRows; ++i) put(rowText_[i], row[i]);
        for (int i = 0; i < kCells; ++i) put(cellText_[i], cell[i]);
        for (int i = 0; i < 4; ++i) put(lines_[i], line[i]);
        put(listText_, list);
        put(nowText_, name);
        return changed;
    }

    // Status rows, twice a second. Plain ASCII: the MPC draws them with its own font.
    bool rows()
    {
        const std::vector<fm1::Card> cards = fm1::usbMidiCards();
        const int card = fm1::findCard(getInt(kCard) - 1);
        capture_.wantCard.store(card);
        std::string r[5];
        r[2] = midi_.status(mainCh());
        const bool en = getBool(kLang);
        r[3] = midiIn_.status() + ", " + std::to_string(midiIn_.received()) + (en ? " received" : " recus");
        if (midi_.isOpen()) r[0] = mainCh() == fxCh() ? (en ? "WARNING: MIDI CH = FX CH" : "ATTENTION : MIDI CH = FX CH") : (en ? "CONNECTED" : "CONNECTE");
        else r[0] = card >= 0 ? (en ? "PORT UNAVAILABLE" : "PORT INDISPONIBLE") : (en ? "FM-1 NOT FOUND" : "FM-1 NON TROUVE");
        if (!en) { r[2] = french(r[2]); r[3] = french(r[3]); }
        for (const fm1::Card& c : cards) if (c.num == card) r[1] = c.name + "  (USB " + c.usbid + ", card " + std::to_string(card) + ")";
        if (r[1].empty())
        {
            for (const fm1::Card& c : cards) r[1] += (r[1].empty() ? (en ? "Choose CARD: " : "Choisir CARD : ") : ", ") + std::to_string(c.num) + " = " + c.name;
            if (r[1].empty()) r[1] = en ? "No USB MIDI device" : "Aucun appareil MIDI USB";
        }
        r[4] = audioRow(card, en);
        std::lock_guard<std::mutex> lock(mutex_);
        cards_ = cards;
        bool changed = false;
        for (int i = 0; i < 5; ++i) if (rows_[i] != r[i]) { rows_[i] = r[i]; changed = true; }
        return changed;
    }

    // The MIDI and audio helpers report in English.
    static std::string french(std::string s)
    {
        static const char* words[][2] = {
            {"device has no MIDI port", "appareil sans port MIDI"}, {"no MIDI port found", "aucun port MIDI"}, {"no MIDI port", "aucun port MIDI"},
            {"port busy", "port occupe"}, {"device gone, searching", "appareil debranche, recherche"}, {"device gone", "appareil debranche"},
            {"no device", "aucun appareil"}, {"searching", "recherche"}, {"starting", "demarrage"}, {" sent", " envoyes"},
            {"opening ", "ouverture de "}, {"no FM-1", "aucun FM-1"}};
        for (const auto& w : words)
        {
            const size_t at = s.find(w[0]);
            if (at != std::string::npos) s.replace(at, std::strlen(w[0]), w[1]);
        }
        return s;
    }

    std::string audioRow(int card, bool en)
    {
        const int st = capture_.state();
        if (st == ub::Capture::kStreaming)
        {
            const float pk = peak_.exchange(0.0f);
            char b[160];
            std::snprintf(b, sizeof(b), en ? "%s %.1f kHz, level %.0f dB, latency %.0f ms, %u dropouts" : "%s %.1f kHz, niveau %.0f dB, latence %.0f ms, %u coupures", capture_.format().c_str(),
                          capture_.rate() / 1000.0, pk < 1e-4f ? -80.0 : 20.0 * std::log10(pk), reader_.latencyMs(),
                          reader_.dropouts() + capture_.xruns());
            return b;
        }
        if (card < 0) return "-";
        const std::string m = capture_.message();
        if (m.find("busy") != std::string::npos) return en ? "BUSY: audio in use by another plugin or the MPC" : "OCCUPE : audio deja pris par un autre plugin ou la MPC";
        if (m.find("No such file") != std::string::npos) return en ? "No USB audio on this device" : "Pas d'audio USB sur cet appareil";
        return en ? m : french(m);
    }

    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name         = "FM-1 Control";
        info.vendor       = "ABRACADABJA";
        info.uniqueId     = MPC_FOURCC('A', 'b', 'F', '1');
        info.version      = 500;            // 0.5.0
        info.isInstrument = true;
        info.numInputs    = 0;
        info.numOutputs   = 2;
        return info;
    }

    ub::Capture capture_;
    ob::DriftReader reader_;
    double hostRate_ = 44100.0, srcRate_ = 0.0;
    float gain_ = 0.0f;
    std::atomic<float> peak_{0.0f};

    obmidi::Forwarder midi_{[this] { return fm1::findCard(getInt(kCard) - 1); }};
    ubmidi::Receiver midiIn_{[this] { return fm1::findCard(getInt(kCard) - 1); },
                             [this](uint8_t s, uint8_t a, uint8_t b) { fromDevice(s, a, b); }};
    int mainIndex_[128], fxIndex_[128];
    std::atomic<int> known_[fm1::kNumControls];          // value the FM-1 is known to hold
    std::atomic<int64_t> fromFm1Ms_[fm1::kNumControls];  // time of the last move on the FM-1 itself
    std::atomic<int> knownPreset_{0};
    std::atomic<int64_t> knobSentMs_[fm1::kNumControls]; // time KNOB 1-4 was last sent from here
    int knobOf_[fm1::kNumControls];                      // macro -> KNOB 1 or 2 that shows it too, or -1
    std::atomic<uint64_t> dirty_{0}, mirrored_{0};
    uint64_t trackMoved_ = 0, editing_ = 0;              // audio thread only, like the rest of this block
    int idle_[64] = {}, hold_[fm1::kNumButtons] = {}, sendStep_ = -1, sendWait_ = 0;
    bool wasPlaying_ = false, wasNotes_ = true;

    dx7::Scanner scanner_;
    dx7::LibraryPtr lib_;                                // monitor thread only, down to sendAt_
    dx7::Favourites favourites_{mpc::pluginFolder()};
    Source source_ = kAll;
    std::vector<dx7::Ref> view_;                         // the list on the right, or
    std::vector<dx7::Voice> favs_;                       // the favourites
    dx7::Voice cur_{};                                   // the current patch, wherever the lists are
    bool patchOn_ = false, sent_ = false, missing_ = false, reopen_ = false, keys_ = false, favLit_ = false;
    bool rowLit_[kRows] = {}, cellLit_[kCells] = {};
    int tab_ = 0, folder_ = 0, bank_ = 0, sound_ = 0, top_[kTabs] = {}, page_ = 0, at_ = -1, fav_ = 0, found_ = -1;
    int presetSeen_ = 0, textTick_ = 0;
    std::string wanted_, typed_, query_;
    std::minstd_rand random_{(unsigned)std::chrono::system_clock::now().time_since_epoch().count()};
    int64_t sendAt_ = 0;
    std::atomic<int64_t> resendAt_{0};
    std::atomic<bool> adopt_{false}, ready_{false}, hasPatch_{false};

    std::mutex mutex_;
    std::string rowText_[kRows], cellText_[kCells], lines_[4], listText_ = "-", nowText_ = "-", savedSource_, loadedSource_;
    dx7::Voice savedVoice_{}, loadedVoice_{};
    bool loadedPatch_ = false;
    std::string rows_[5];
    std::vector<fm1::Card> cards_;
    std::atomic<bool> stop_{false};
    std::thread monitor_;
};

MPC_PLUGIN_ENTRY(FM1Control)
