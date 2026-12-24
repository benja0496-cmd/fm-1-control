// fm1_find.h - finds the FM-1 among the ALSA cards. Reads /proc/asound only. GPL-3.0-or-later.
#pragma once

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <unistd.h>

namespace fm1 {

struct Card { int num; std::string name, usbid; int score; };

inline std::string procRoot() { const char* f = std::getenv("FM1_ASOUND"); return f ? f : "/proc/asound"; }
inline std::string devRoot()  { const char* f = std::getenv("FM1_DEVSND"); return f ? f : "/dev/snd"; }

inline std::string firstLine(const std::string& path)
{
    std::string s;
    if (FILE* f = std::fopen(path.c_str(), "r"))
    {
        char b[256] = {};
        if (std::fgets(b, sizeof(b), f)) s = b;
        std::fclose(f);
    }
    while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
    return s;
}

// Upper case, letters and digits only: "FM-1 Midi" -> "FM1MIDI".
inline std::string squash(const std::string& s)
{
    std::string o;
    for (unsigned char c : s) if (std::isalnum(c)) o += (char)std::toupper(c);
    return o;
}

// USB cards that have a MIDI port. Score 3 = named FM-1; 1 = only the maker or USB chip vendor (4c4a, JieLi)
// fits, which other M-VAVE controllers share, so that is used only when it is the only candidate.
inline std::vector<Card> usbMidiCards()
{
    std::vector<Card> out;
    FILE* f = std::fopen((procRoot() + "/cards").c_str(), "r");
    if (!f) return out;
    char line[256];
    while (std::fgets(line, sizeof(line), f))
    {
        int c = -1;
        const char* br = std::strstr(line, "]: ");
        if (std::sscanf(line, " %d [", &c) == 1 && br)
        {
            const std::string t(br + 3);
            const size_t dash = t.find(" - ");
            std::string name = dash == std::string::npos ? t : t.substr(dash + 3);
            while (!name.empty() && (name.back() == '\n' || name.back() == ' ')) name.pop_back();
            const std::string usb = firstLine(procRoot() + "/card" + std::to_string(c) + "/usbid");
            if (usb.empty() || ::access((devRoot() + "/midiC" + std::to_string(c) + "D0").c_str(), F_OK) != 0) continue;
            const std::string q = squash(name + " " + std::string(line));
            Card k{c, name, usb, 0};
            const bool otherMvave = q.find("SMC") != std::string::npos || q.find("SMK") != std::string::npos;
            if (q.find("FM1") != std::string::npos) k.score = 3;
            else if (!otherMvave && (q.find("MVAVE") != std::string::npos || usb.compare(0, 4, "4c4a") == 0)) k.score = 1;
            out.push_back(k);
        }
    }
    std::fclose(f);
    return out;
}

// wanted: -1 = automatic, else a card number. Returns the card, or -1.
inline int findCard(int wanted)
{
    const std::vector<Card> cards = usbMidiCards();
    if (wanted >= 0)
    {
        for (const Card& c : cards) if (c.num == wanted) return wanted;
        return -1;
    }
    int best = -1, weak = -1, weakCount = 0;
    for (const Card& c : cards)
    {
        if (c.score == 3 && best < 0) best = c.num;
        if (c.score == 1) { weak = c.num; ++weakCount; }
    }
    return best >= 0 ? best : weakCount == 1 ? weak : -1;
}

} // namespace fm1
