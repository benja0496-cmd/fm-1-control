// FM-1 Control 0.4 - control panel for the M-VAVE FM-1 with Baud Girl's FM-1+VA firmware, version 102.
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
// then Level (USB audio), the Audio row, Language (0.3), then the DX7 page (0.4).

#include "mpc_plugin.h"

#include "ob_midi.h"
#include "ub_midiin.h"
#include "ub_alsa.h"
#include "fm1_find.h"
#include "fm1_map.h"
#include "dx7_library.h"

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
                  kCtl, kBtn = kCtl + fm1::kNumControls, kLevel = kBtn + fm1::kNumButtons, kAudio, kLang,
                  kFolder, kBank, kPatch, kFolderPrev, kFolderNext, kListUp, kListDown, kScan, kResend, kInfo,
                  kBankRow, kCell = kBankRow + 8, kNumParams = kCell + 32 };
constexpr int kMaxCard = 31;
constexpr int kBankRows = 8, kMaxIndex = 999;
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
        addParam(mpc::intParam("dx_folder", "DX7 Folder", 0, kMaxIndex, 0));
        addParam(mpc::intParam("dx_bank", "DX7 Bank", 0, kMaxIndex, 0));
        addParam(mpc::intParam("dx_patch", "DX7 Patch", 0, dx7::kBank, 0));   // 0 = none
        auto touch = [this](const std::string& id, const std::string& name) {
            mpc::Param p = mpc::boolParam(id.c_str(), name.c_str(), false);
            p.automatable = false;
            addParam(p);
        };
        touch("dx_fprev", "Folder -"); touch("dx_fnext", "Folder +"); touch("dx_up", "Banks Up"); touch("dx_down", "Banks Down");
        touch("dx_scan", "Search"); touch("dx_send", "Send Patch"); touch("dx_info", "DX7 Info");
        for (int i = 0; i < kBankRows; ++i) touch("dx_b" + std::to_string(i + 1), "Bank Row " + std::to_string(i + 1));
        for (int i = 0; i < dx7::kBank; ++i) touch("dx_p" + std::to_string(i + 1), "Patch " + std::to_string(i + 1));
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

    // The project keeps which bank is open by its file, since the numbers move when files are added.
    void saveExtraState(std::vector<uint8_t>& out) override
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string k = "DX1\n" + folderKey_ + "\n" + bankKey_;
        out.assign(k.begin(), k.end());
    }
    void loadExtraState(const uint8_t* data, size_t size) override
    {
        const std::string k((const char*)data, size);
        const size_t a = k.find('\n'), b = a == std::string::npos ? a : k.find('\n', a + 1);
        std::lock_guard<std::mutex> lock(mutex_);
        if (b != std::string::npos && k.compare(0, 3, "DX1") == 0) { wantFolder_ = k.substr(a + 1, b - a - 1); wantBank_ = k.substr(b + 1); }
        adopt_.store(true);
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        const int v = (int)std::lround(plain);
        if (index >= kFolder)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (index == kFolder) out = folderText_;
            else if (index == kBank) out = bankText_;
            else if (index == kPatch) out = v >= 1 && v <= (int)cells_.size() ? cells_[(size_t)v - 1] : "-";
            else if (index == kInfo) out = info_;
            else if (index >= kCell) out = index - kCell < (int)cells_.size() ? cells_[(size_t)(index - kCell)] : "";
            else if (index >= kBankRow) out = bankRows_[index - kBankRow];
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
            const bool patch = getInt(kPatch) > 0;   // the preset change dropped it on the FM-1: send it again, then the controls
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
                if (ready_.load()) browse();   // not before the MPC has finished opening the plugin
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

    // 40 times a second: what was touched, what to open, what to send, what the page shows.
    void browse()
    {
        const int64_t now = nowMs();
        bool redraw = false;
        const dx7::LibraryPtr lib = dx7::Scanner::current();
        const bool adopt = lib && adopt_.exchange(false), fresh = lib != lib_;
        if (fresh || adopt)
        {
            lib_ = lib;
            if (adopt) sendAt_ = 0;   // a project load sends nothing by itself
            find(adopt);
            redraw = true;
        }
        if (pressed(kScan)) { scanner_.start(0); redraw = true; }
        if (pressed(kResend) && patch_ >= 0) sendAt_ = now;
        const int64_t again = resendAt_.load();
        if (again && now >= again) { resendAt_.store(0); if (patch_ >= 0) sendAt_ = now; }
        // Another preset on the FM-1 drops the unsaved patch there: nothing is selected here any more.
        const int preset = getInt(kPreset);
        if (preset != presetSeen_) { presetSeen_ = preset; if (!adopt && patch_ >= 0) { select(-1); redraw = true; } }

        const int folders = lib_ ? (int)lib_->folders.size() : 0;
        int f = folders ? step(folder_, getInt(kFolder), folders) : 0;
        if (pressed(kFolderPrev)) f = std::max(0, f - 1);
        if (pressed(kFolderNext)) f = std::min(std::max(0, folders - 1), f + 1);
        if (folders && f != folder_) { folder_ = f; bank_ = -1; top_ = 0; select(-1); openBank(0); mirrorPage(); redraw = true; }
        const int banks = folders ? (int)lib_->folders[(size_t)folder_].banks.size() : 0;
        if (pressed(kListUp) && top_ > 0) { top_ -= kBankRows; mirrorPage(); redraw = true; }
        if (pressed(kListDown) && top_ + kBankRows < banks) { top_ += kBankRows; mirrorPage(); redraw = true; }
        if (folders)
        {
            int b = step(bank_, getInt(kBank), banks);
            const bool knob = b != bank_;
            for (int i = 0; i < kBankRows; ++i)
                if (getBool(kBankRow + i) && top_ + i != bank_ && top_ + i < banks) b = top_ + i;
            if (b != bank_)
            {
                select(-1);
                openBank(b);
                if (knob) top_ = bank_ / kBankRows * kBankRows;
                mirrorPage();
                redraw = true;
            }
            int p = std::min(getInt(kPatch), (int)voices_.size()) - 1;
            for (int i = 0; i < (int)voices_.size(); ++i) if (getBool(kCell + i) && i != patch_) p = i;
            if (p != patch_) { select(p); sendAt_ = p >= 0 ? now + 70 : 0; redraw = true; }   // a fast knob sends only where it stops
        }
        if (sendAt_ && now >= sendAt_)
        {
            sendAt_ = 0;
            if (patch_ >= 0 && midi_.isOpen())
            {
                const dx7::Voice& v = voices_[(size_t)patch_];
                midi_.sendVoice(v.data());
                const int a = mainIndex_[58];   // ALGORITHM follows, without being sent
                fromFm1Ms_[a].store(nowMs());
                set(kCtl + a, (float)v[134]);
                known_[a].store(v[134]);
                notifyHostParameterChanged(kCtl + a);
                sentPatch_ = patch_;
            }
            redraw = true;
        }
        if (redraw) mirrorPage();
        if (redraw || ++textTick_ >= 8) { textTick_ = 0; if (texts(folders) || redraw) requestDisplayUpdate(); }
    }

    // Folder and bank knobs: their lists change length, so a turn moves from where the page is, one step per click
    // whatever size the MPC gives a click.
    static int step(int from, int to, int count)
    {
        const int d = to - from, n = d == 0 ? 0 : std::max(1, std::abs(d) / 8);
        return std::max(0, std::min(count - 1, from + (d < 0 ? -n : n)));
    }

    void select(int p) { patch_ = p; sentPatch_ = -1; if (p < 0) sendAt_ = 0; show(kPatch, (float)(p + 1)); cells(); }
    void cells() { for (int i = 0; i < dx7::kBank; ++i) show(kCell + i, i == patch_ ? 1.0f : 0.0f); }

    void openBank(int b)
    {
        const dx7::Folder& f = lib_->folders[(size_t)folder_];
        bank_ = std::max(0, std::min(b, (int)f.banks.size() - 1));
        voices_ = f.banks[(size_t)bank_].load();
        std::lock_guard<std::mutex> lock(mutex_);
        folderKey_ = wantFolder_ = f.path;
        bankKey_ = wantBank_ = f.banks[(size_t)bank_].key;
    }

    // After a search or a project load: the same folder and bank as before, wherever they are in the lists now.
    void find(bool adopt)
    {
        std::string wf, wb;
        { std::lock_guard<std::mutex> lock(mutex_); wf = wantFolder_; wb = wantBank_; }
        const int patch = adopt ? getInt(kPatch) - 1 : patch_;
        const int sent = adopt ? -1 : sentPatch_;
        if (!lib_ || lib_->folders.empty()) { folder_ = bank_ = -1; voices_.clear(); select(-1); return; }
        folder_ = 0;
        bool same = false;
        int b = 0;
        for (size_t i = 0; i < lib_->folders.size() && !same; ++i)
        {
            if (lib_->folders[i].path != wf) continue;
            folder_ = (int)i;
            for (size_t k = 0; k < lib_->folders[i].banks.size() && !same; ++k)
                if (lib_->folders[i].banks[k].key == wb) { b = (int)k; same = true; }
        }
        openBank(b);
        top_ = bank_ / kBankRows * kBankRows;
        select(same && patch < (int)voices_.size() ? patch : -1);
        if (same) sentPatch_ = sent;
        mirrorPage();
        presetSeen_ = getInt(kPreset);
    }

    void mirrorPage()
    {
        if (folder_ < 0) return;
        const int banks = (int)lib_->folders[(size_t)folder_].banks.size();
        show(kFolder, (float)folder_);
        show(kBank, (float)bank_);
        for (int i = 0; i < kBankRows; ++i) show(kBankRow + i, top_ + i == bank_ && top_ + i < banks ? 1.0f : 0.0f);
        cells();
    }

    // Every text fits the 31 characters a parameter can show.
    bool texts(int folders)
    {
        const bool en = getBool(kLang);
        std::string folder = "-", bank = "-", info, rows[kBankRows];
        std::vector<std::string> names;
        if (folders)
        {
            const dx7::Folder& f = lib_->folders[(size_t)folder_];
            folder = dx7::plain(f.name, 31);
            bank = dx7::plain(f.banks[(size_t)bank_].name, 31);
            for (int i = 0; i < kBankRows && top_ + i < (int)f.banks.size(); ++i) rows[i] = dx7::plain(f.banks[(size_t)(top_ + i)].name, 31);
            for (size_t i = 0; i < voices_.size(); ++i)
            {
                char n[8];
                std::snprintf(n, sizeof(n), "%02d  ", (int)i + 1);
                names.push_back(n + dx7::nameOf(voices_[i]));
            }
        }
        if (scanner_.busy()) info = (en ? "Searching... " : "Recherche... ") + std::to_string(scanner_.seen()) + (en ? " files" : " fichiers");
        else if (!folders) info = en ? "No DX7 bank (.syx) found" : "Aucune banque DX7 (.syx)";
        else if (voices_.empty()) info = en ? "File gone: touch SEARCH" : "Fichier absent : RECHERCHER";
        else if (patch_ >= 0 && !midi_.isOpen()) info = en ? "FM-1 not connected" : "FM-1 non connecte";
        else if (patch_ >= 0 && sentPatch_ == patch_) info = (en ? "Playing, unsaved: " : "Non enregistre : ") + dx7::nameOf(voices_[(size_t)patch_]);
        else if (patch_ >= 0) info = en ? "Not sent yet: touch SEND" : "Pas envoye : RENVOYER";
        else info = std::to_string(lib_->patches) + (en ? " patches, " : " patchs, ") + std::to_string(lib_->banks) + (en ? " banks" : " banques");
        std::lock_guard<std::mutex> lock(mutex_);
        bool changed = folder != folderText_ || bank != bankText_ || info != info_ || names != cells_;
        for (int i = 0; i < kBankRows; ++i) if (rows[i] != bankRows_[i]) { bankRows_[i] = rows[i]; changed = true; }
        folderText_ = folder; bankText_ = bank; info_ = info; cells_ = names;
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
        info.version      = 401;            // 0.4.1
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
    std::vector<dx7::Voice> voices_;                     // the open bank
    int folder_ = -1, bank_ = -1, top_ = 0, patch_ = -1, sentPatch_ = -1, presetSeen_ = 0, textTick_ = 0;
    int64_t sendAt_ = 0;
    std::atomic<int64_t> resendAt_{0};
    std::atomic<bool> adopt_{false}, ready_{false};

    std::mutex mutex_;
    std::string folderText_ = "-", bankText_ = "-", info_, bankRows_[kBankRows], folderKey_, bankKey_, wantFolder_, wantBank_;
    std::vector<std::string> cells_;
    std::string rows_[5];
    std::vector<fm1::Card> cards_;
    std::atomic<bool> stop_{false};
    std::thread monitor_;
};

MPC_PLUGIN_ENTRY(FM1Control)
