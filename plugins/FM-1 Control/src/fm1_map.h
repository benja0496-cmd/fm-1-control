// fm1_map.h - MIDI control map of the M-VAVE FM-1 running Baud Girl's FM-1+VA firmware, version 102
// (facts from the firmware's manual, sections 11.8 and 11.9: https://baudgirl.com/work/FM-1+VA/manual).
// One row = one plugin parameter. Order and ids are permanent once released; append only.
// tools/make_fm1_skin.py reads the rows of this file. GPL-3.0-or-later.
#pragma once

namespace fm1 {

// How a plugin value becomes a CC value:
//   Raw     0..max is sent as it is (effects: the FM-1 caps them there; 127 = full CC range)
//   Percent like Raw 0..127, shown as 0..100 (the FM-1's own scale for these settings)
//   List    max+1 choices in equal bands of 0..127
//   Toggle  0 = off, 127 = on
enum Kind { Raw, Percent, List, Toggle };
enum Bus { Main, Fx };   // Main = the FM-1's MIDI Channel, Fx = its FX Channel

struct Control { Bus bus; int cc; const char* id; const char* name; const char* label; Kind kind; int max; int def; };

static constexpr Control kControls[] = {
    // Virtual Analog presets
    {Main, 24, "va_wave",   "VA Wave",      "WAVE",      List,    3,   1},
    {Main, 25, "va_super",  "VA Super",     "SUPER",     Percent, 127, 0},
    {Main, 26, "va_detune", "VA Detune",    "DETUNE",    Percent, 127, 0},
    {Main, 27, "va_drift",  "VA Drift",     "DRIFT",     Percent, 127, 0},
    {Main, 28, "va_sub",    "VA Sub",       "SUB",       Percent, 127, 0},
    {Main, 29, "va_noise",  "VA Noise",     "NOISE",     Percent, 127, 0},
    {Main, 30, "va_pwm",    "VA PWM",       "PWM",       Percent, 127, 0},
    {Main, 7,  "volume",    "Volume",       "VOLUME",    Raw,     127, 100},
    {Main, 31, "vf_type",   "VA Flt Type",  "TYPE",      List,    3,   0},
    {Main, 74, "cutoff",    "Cutoff/Brite", "CUTOFF",    Raw,     127, 127},
    {Main, 71, "reso",      "Reso/Feedbk",  "RESONANCE", Raw,     127, 0},
    {Main, 52, "vf_env",    "VA Flt Env",   "ENVELOPE",  Percent, 127, 0},
    {Main, 53, "vf_decay",  "VA Flt Decay", "DECAY",     Percent, 127, 0},
    {Main, 54, "vf_shape",  "VA Flt Shape", "SHAPE",     Percent, 127, 0},
    {Main, 55, "vf_vel",    "VA Flt Vel",   "VELOCITY",  Percent, 127, 0},
    {Main, 56, "vf_key",    "VA Key Track", "KEY TRACK", List,    3,   0},
    // FM presets (Brightness = CC 74, Feedback = CC 71 above), envelope and LFO of every preset
    {Main, 58, "fm_algo",   "FM Algorithm", "ALGORITHM", List,    31,  0},
    {Main, 73, "attack",    "Attack",       "ATTACK",    Raw,     127, 0},
    {Main, 75, "decay",     "Decay",        "DECAY ",    Raw,     127, 64},
    {Main, 70, "sustain",   "Sustain",      "SUSTAIN",   Raw,     127, 127},
    {Main, 72, "release",   "Release",      "RELEASE",   Raw,     127, 20},
    {Main, 76, "lfo_speed", "LFO Speed",    "SPEED",     Raw,     127, 64},
    {Main, 77, "lfo_pitch", "LFO Pitch",    "PITCH MOD", Raw,     127, 0},
    {Main, 78, "lfo_delay", "LFO Delay",    "LFO DELAY", Raw,     127, 0},
    {Main, 57, "lfo_cut",   "LFO > Cutoff", "> CUTOFF",  Percent, 127, 0},
    // Effects
    {Fx, 0,  "fl_on",  "Filter On",    "FL ON",     Toggle, 1,   0},
    {Fx, 1,  "fl_typ", "Filter Type",  "FL TYPE",   Raw,    2,   0},
    {Fx, 2,  "fl_cut", "Filter Cut",   "FL CUT",    Raw,    107, 107},
    {Fx, 3,  "fl_res", "Filter Reso",  "FL RESO",   Raw,    10,  0},
    {Fx, 4,  "rv_on",  "Reverb On",    "RV ON",     Toggle, 1,   0},
    {Fx, 5,  "rv_typ", "Reverb Type",  "RV TYPE",   Raw,    2,   0},
    {Fx, 6,  "rv_dec", "Reverb Decay", "RV DECAY",  Raw,    100, 50},
    {Fx, 7,  "rv_mix", "Reverb Mix",   "RV MIX",    Raw,    100, 30},
    {Fx, 8,  "dl_on",  "Delay On",     "DL ON",     Toggle, 1,   0},
    {Fx, 9,  "dl_fb",  "Delay Feedbk", "DL FEEDBK", Raw,    100, 30},
    {Fx, 10, "dl_rat", "Delay Rate",   "DL RATE",   Raw,    100, 50},
    {Fx, 11, "dl_mix", "Delay Mix",    "DL MIX",    Raw,    100, 30},
    {Fx, 12, "ds_on",  "Dist On",      "DS ON",     Toggle, 1,   0},
    {Fx, 13, "ds_gai", "Dist Gain",    "DS GAIN",   Raw,    100, 30},
    {Fx, 14, "ds_ton", "Dist Tone",    "DS TONE",   Raw,    100, 50},
    {Fx, 15, "ds_lev", "Dist Level",   "DS LEVEL",  Raw,    100, 50},
    {Fx, 16, "ch_on",  "Chorus On",    "CH ON",     Toggle, 1,   0},
    {Fx, 17, "ch_rat", "Chorus Rate",  "CH RATE",   Raw,    100, 30},
    {Fx, 18, "ch_dep", "Chorus Depth", "CH DEPTH",  Raw,    100, 50},
    {Fx, 19, "ch_mix", "Chorus Mix",   "CH MIX",    Raw,    100, 50},
    {Fx, 20, "ph_on",  "Phaser On",    "PH ON",     Toggle, 1,   0},
    {Fx, 21, "ph_rat", "Phaser Rate",  "PH RATE",   Raw,    100, 30},
    {Fx, 22, "ph_dep", "Phaser Depth", "PH DEPTH",  Raw,    100, 50},
    {Fx, 23, "ph_mix", "Phaser Mix",   "PH MIX",    Raw,    100, 50},
    // The FM-1's four knobs, whatever its current knob bank puts on them (never sent by SEND ALL)
    {Main, 85, "knob1", "Knob 1", "KNOB 1", Raw, 127, 64},
    {Main, 86, "knob2", "Knob 2", "KNOB 2", Raw, 127, 64},
    {Main, 87, "knob3", "Knob 3 ATK", "KNOB 3", Raw, 127, 64},
    {Main, 88, "knob4", "Knob 4 REL", "KNOB 4", Raw, 127, 64},
};
static constexpr int kNumControls = (int)(sizeof(kControls) / sizeof(kControls[0]));
static constexpr int kFirstKnob = kNumControls - 4;

// Panel buttons: pressed at 64 and above, released below. SAVE has no CC in the firmware (on purpose).
struct Button { int cc; const char* id; const char* name; };
static constexpr Button kButtons[] = {
    {102, "b_fx", "FX"},      {103, "b_sel", "SEL"},    {104, "b_env", "ENV"},    {105, "b_lfo", "LFO"},
    {106, "b_edit", "EDIT"},  {107, "b_glo", "GLO"},    {108, "b_home", "HOME"},  {110, "b_arp", "ARP"},
    {111, "b_seq", "SEQ"},    {112, "b_play", "PLAY"},  {113, "b_rec", "REC"},    {114, "b_octdn", "OCT -"},
    {115, "b_octup", "OCT +"},{89, "b_algdn", "ALGO -"},{90, "b_algup", "ALGO +"},{116, "b_prev", "PRESET -"},
    {117, "b_next", "PRESET +"},{118, "b_selup", "SELECT UP"},{119, "b_seldn", "SELECT DOWN"},
};
static constexpr int kNumButtons = (int)(sizeof(kButtons) / sizeof(kButtons[0]));

// Lists go out at i*127/max: inside band i of max+1 equal bands, and also right if the firmware scales.
inline int toCc(const Control& c, int v)
{
    if (c.kind == Toggle) return v ? 127 : 0;
    if (c.kind == List) return (v * 127 + c.max / 2) / c.max;
    return v;
}
inline int fromCc(const Control& c, int cc)
{
    if (c.kind == Toggle) return cc ? 1 : 0;
    if (c.kind == List) return cc * (c.max + 1) / 128;
    return cc > c.max ? c.max : cc;
}

} // namespace fm1
