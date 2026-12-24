// FM-1 Control 0.3 - control panel for the M-VAVE FM-1 with Baud Girl's FM-1+VA firmware, version 102.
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
// then Level (USB audio), the Audio row and Language (0.3).

#include "mpc_plugin.h"

#include "ob_midi.h"
#include "ub_midiin.h"
#include "ub_alsa.h"
#include "fm1_find.h"
#include "fm1_map.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

enum ParamIndex { kStatus = 0, kDevice, kOutRow, kInRow, kCard, kMidiCh, kFxCh, kNotes, kPreset, kSendAll,
                  kCtl, kBtn = kCtl + fm1::kNumControls, kLevel = kBtn + fm1::kNumButtons, kAudio, kLang, kNumParams };
constexpr int kMaxCard = 31;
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
        rows();
        capture_.start();
        midi_.start();
        midiIn_.start();
        monitor_ = std::thread([this] { run(); });
    }

    ~FM1Control() override
    {
        stop_.store(true);
        if (monitor_.joinable()) monitor_.join();
        midiIn_.stop();
        midi_.stop();
        capture_.stop();
    }

    void prepare(double sampleRate, int) override
    {
        hostRate_ = sampleRate > 0 ? sampleRate : 44100.0;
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

    bool formatValue(int index, float plain, std::string& out) override
    {
        const int v = (int)std::lround(plain);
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
        if (fire) { sendStep_ = 0; sendWait_ = (int)(sr * 0.15); }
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
            for (int i = 0; i < 20 && !stop_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(25));
            if (stop_.load()) break;
            if (rows()) requestDisplayUpdate();
        }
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
        info.version      = 300;            // 0.3.0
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

    std::mutex mutex_;
    std::string rows_[5];
    std::vector<fm1::Card> cards_;
    std::atomic<bool> stop_{false};
    std::thread monitor_;
};

MPC_PLUGIN_ENTRY(FM1Control)
