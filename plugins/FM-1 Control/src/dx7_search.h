// dx7_search.h - finds patches by name. The ready-made sound families are condensed from keywords.conf of Dexed Plus
// (intelliriffer / MockbaMod, GPL-3.0), and so are the & | ! signs of a typed search. GPL-3.0-or-later.
#pragma once

#include <cctype>
#include <string>
#include <vector>

namespace dx7 {

inline constexpr struct { const char *fr, *en, *any; } kSounds[] = {
    {"Basses", "Basses", "bass&!bassoon|bs|bass1|bass2|bass3|bass4|synbass|synthbass|slap|fretless|sub|subbass"},
    {"Basses synthe", "Synth basses", "synbass|syn bass|synbs|sybass|synth b|syn b|subbass|acid|303"},
    {"Basses electriques", "Electric basses", "e bass|ebass|e bs|el bass|elec bass|slap|thumb|fretless|frtles|fretls|pluck b|plk bass"},
    {"Pianos electriques", "Electric pianos", "ep|epiano|e piano|e pno|ep1|ep2|ep3|el pno|tine|tines|rhodes|fm piano|dx piano|wurl|wurlitzer|pianet"},
    {"Pianos", "Pianos", "piano|pno|pf|grand|upright"},
    {"Clavecins, clavinets", "Harpsichords, clavs", "harpsi|hps|harps|clav|clavinet|clv|d6"},
    {"Orgues", "Organs", "organ|org|church|cathedral|hammond|b3|drawbar|farfisa|cx3"},
    {"Cordes", "Strings", "strings|string|strg|str|ensemble|ens|symph|orch|violin|viol|cello|vln|viola|pizz"},
    {"Cuivres", "Brass", "brass|brs|horns|horn|trumpet|tpt|trombone|tbn|tuba|cornet|fanfare"},
    {"Nappes", "Pads", "pad|pads|texture|ambient|atmos|wash|warm"},
    {"Sons evolutifs", "Evolving sounds", "sweep|swell|evolution|morph|evolve|motion"},
    {"Drones", "Drones", "drone|dark|deep|space|noise"},
    {"Leads", "Leads", "lead|ld|solo|saw ld|sqr ld|synld|mono|unison|whine|screamer"},
    {"Synthes analogiques", "Analog synths", "analog|anlg|moog|juno|jupiter|obx|prophet|saw|square"},
    {"Stabs, accords", "Stabs, chords", "stab|chord|hit|techno|house|rave|min7|min9"},
    {"Sequences", "Sequences", "seq|sequence|arp|pulse|pluck"},
    {"Cloches", "Bells", "bell|bells|chime|chimes|tubular|tub bell|carillon|tinkle|crystal|glass|glassy"},
    {"Marimbas, vibes", "Mallets", "mallet|marimba|xylo|vibes|vibe|glock|kalimba|log drum|logdrum"},
    {"Voix", "Voices", "vox|vocal|choir|voice|ah|ooh|hum|vocoder"},
    {"Guitares, harpes", "Guitars, harps", "harp|koto|sitar|guitar|gtr|nylon|banjo|lute|pluck"},
    {"Flutes", "Flutes", "flute|flt|panflt|recorder|whistle|pipe"},
    {"Anches, saxos", "Reeds, saxes", "reed|reeds|oboe|clarinet|clar|clr|bassoon|sax|harmonica|harm"},
    {"Percussions", "Percussion", "perc|percussion|drum|drums|snare|snr|kick|bd|hihat|hh|tom|toms|cymbal|cym|cowbell|agogo|timpani|conga|bongo"},
    {"Metal, industriel", "Metal, industrial", "metal|metallic|anvil|industrial|machine|crash|explosion|boom|gong"},
    {"Effets, SF", "Effects, sci-fi", "sfx|fx|laser|zap|alien|space|ufo|scifi|sci fi|computer|bleep|blip|wind|storm|sea|siren"},
};
constexpr int kNumSounds = (int)(sizeof(kSounds) / sizeof(kSounds[0]));

// "E.PIANO  1" -> " E PIANO 1 ": letters and digits, one space between words and at both ends.
inline std::string words(const std::string& s)
{
    std::string o = " ";
    for (unsigned char c : s)
        if (std::isalnum(c)) o += (char)std::toupper(c);
        else if (o.back() != ' ') o += ' ';
    if (o.back() != ' ') o += ' ';
    return o;
}

// One search: groups joined by | (or), terms joined by & (and), ! in front of a term excludes it.
class Search
{
public:
    // family: a word of up to 3 letters must stand alone ("EP" is not in "DEEP"), digits may follow it ("EP2").
    Search(const std::string& text, bool family)
    {
        groups_.emplace_back();
        std::string cur;
        bool no = false;
        for (char c : text + "\n")
        {
            if (c != '|' && c != '&' && c != '!' && c != '\n') { cur += c; continue; }
            const std::string w = words(cur);
            if (w.size() > 1)
            {
                const std::string core = w.substr(1, w.size() - 2);
                groups_.back().push_back({family && core.size() <= 3 ? " " + core : core, no, family && core.size() <= 3});
            }
            cur.clear();
            no = c == '!';
            if (c == '|') groups_.emplace_back();
        }
    }
    bool empty() const { for (const auto& g : groups_) if (!g.empty()) return false; return true; }
    bool match(const std::string& name) const
    {
        const std::string w = words(name);
        for (const auto& g : groups_)
        {
            bool ok = !g.empty();
            for (const Term& t : g) if (ok) ok = has(w, t) != t.no;
            if (ok) return true;
        }
        return false;
    }

private:
    struct Term { std::string text; bool no, whole; };
    static bool has(const std::string& w, const Term& t)
    {
        for (size_t at = w.find(t.text); at != std::string::npos; at = w.find(t.text, at + 1))
            if (!t.whole || !std::isalpha((unsigned char)w[at + t.text.size()])) return true;
        return false;
    }
    std::vector<std::vector<Term>> groups_;
};

} // namespace dx7
