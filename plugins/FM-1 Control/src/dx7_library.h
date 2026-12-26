// dx7_library.h - finds the DX7 patches stored on the MPC: .syx files (32-voice banks, single voices, several dumps in
// one file, headerless 4096-byte banks) and the database of Dexed Plus. Reads only. GPL-3.0-or-later.
#pragma once

#include "dx7_sqlite.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include <dirent.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace dx7 {

constexpr const char* kFavourites = "fm1-favorites.syx";   // in the plugin's folder; not a bank to find
constexpr int kVoice = 155, kPacked = 128, kBank = 32;
using Voice = std::array<uint8_t, kVoice>;   // the DX7's edit buffer: OP6..OP1 (21 each), globals, name

// Highest value of each edit buffer byte. Files from the wild may exceed it; the FM-1 gets the nearest legal value.
inline uint8_t maxOf(int i)
{
    static const uint8_t op[21] = {99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 3, 3, 7, 3, 7, 99, 1, 31, 99, 14};
    static const uint8_t global[19] = {99, 99, 99, 99, 99, 99, 99, 99, 31, 7, 1, 99, 99, 99, 99, 1, 5, 7, 48};
    return i < 126 ? op[i % 21] : i < 145 ? global[i - 126] : 127;
}
inline Voice tidy(const uint8_t* b)
{
    Voice v;
    for (int i = 0; i < kVoice; ++i) v[(size_t)i] = std::min<uint8_t>(b[i] & 127, maxOf(i));
    return v;
}
inline Voice unpack(const uint8_t* p)   // one 128-byte voice of a bank
{
    uint8_t v[kVoice];
    for (int o = 0; o < 6; ++o)
    {
        const uint8_t* b = p + o * 17;
        uint8_t* d = v + o * 21;
        std::copy(b, b + 11, d);
        d[11] = b[11] & 3; d[12] = (b[11] >> 2) & 3;        // key scaling curves
        d[13] = b[12] & 7; d[20] = (b[12] >> 3) & 15;       // rate scaling, detune
        d[14] = b[13] & 3; d[15] = (b[13] >> 2) & 7;        // amp mod and velocity sensitivity
        d[16] = b[14];
        d[17] = b[15] & 1; d[18] = (b[15] >> 1) & 31; d[19] = b[16];
    }
    std::copy(p + 102, p + 110, v + 126);
    v[134] = p[110] & 31; v[135] = p[111] & 7; v[136] = (p[111] >> 3) & 1;
    std::copy(p + 112, p + 116, v + 137);
    v[141] = p[116] & 1; v[142] = (p[116] >> 1) & 7; v[143] = (p[116] >> 4) & 7;
    std::copy(p + 117, p + 128, v + 144);
    return tidy(v);
}
inline std::string nameOf(const Voice& v)
{
    std::string s;
    for (int i = 145; i < kVoice; ++i) s += v[(size_t)i] < 32 || v[(size_t)i] > 126 ? ' ' : (char)v[(size_t)i];
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
}

// File names for the screen: accents dropped (the MPC draws the plugin's text with its own font), at most n characters.
inline std::string plain(const std::string& s, size_t n = 200)
{
    static const char* latin = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYPsaaaaaaaceeeeiiiidnooooo/ouuuuypy";   // U+00C0..U+00FF
    std::string o;
    for (size_t i = 0; i < s.size(); ++i)
    {
        const unsigned char c = (unsigned char)s[i];
        if (c < 32) continue;
        if (c < 127) { o += (char)c; continue; }
        if (c == 0xC3 && i + 1 < s.size()) { o += latin[(unsigned char)s[++i] & 63]; continue; }
        if (c == 0xCC || c == 0xCD) { ++i; continue; }   // combining accent (names written by a Mac)
        if (c >= 0xC0) o += '_';
    }
    if (o.size() > n) o = o.substr(0, n - 2) + "..";
    return o;
}

using Name = std::array<char, 10>;
struct Tag { Name name; uint64_t hash; };                                  // what the lists need of a voice
inline Tag tagOf(const Voice& v)
{
    Tag t;
    const std::string n = nameOf(v);
    for (size_t i = 0; i < 10; ++i) t.name[i] = i < n.size() ? n[i] : 0;
    t.hash = 1469598103934665603ull;
    for (uint8_t b : v) t.hash = (t.hash ^ b) * 1099511628211ull;
    return t;
}
struct Item { std::string path; long offset = 0; bool packed = true; };   // where one voice lies in a file
struct Bank
{
    std::string name, key;             // key finds the bank again when a project is opened
    std::vector<Item> items;           // voices still in their files, or
    std::vector<Voice> voices;         // voices already read (database)
    std::vector<Tag> tags;             // one per voice
    bool load(int slot, Voice& v) const
    {
        if (slot < (int)voices.size()) { v = voices[(size_t)slot]; return true; }
        if (slot >= (int)items.size()) return false;
        Bank one;
        one.items.push_back(items[(size_t)slot]);
        const std::vector<Voice> got = one.load();
        if (got.empty()) return false;
        v = got[0];
        return true;
    }
    std::vector<Voice> load() const
    {
        if (!voices.empty()) return voices;
        std::vector<Voice> out;
        FILE* f = nullptr;
        std::string open;
        for (const Item& it : items)
        {
            if (it.path != open) { if (f) std::fclose(f); f = std::fopen(it.path.c_str(), "rb"); open = it.path; }
            uint8_t b[kVoice] = {};
            const size_t n = it.packed ? kPacked : kVoice;
            if (!f || std::fseek(f, it.offset, SEEK_SET) != 0 || std::fread(b, 1, n, f) != n) { out.clear(); break; }
            out.push_back(it.packed ? unpack(b) : tidy(b));
        }
        if (f) std::fclose(f);
        return out;
    }
};
struct Folder { std::string name, path; std::vector<Bank> banks; };
struct Ref { uint32_t folder, bank; uint8_t slot; };
struct Library
{
    std::vector<Folder> folders;
    std::vector<Ref> unique;           // every patch once, however many copies the drives hold
    int banks = 0, patches = 0;
    const Bank& bank(const Ref& r) const { return folders[r.folder].banks[r.bank]; }
    std::string name(const Ref& r) const { const Name& n = bank(r).tags[r.slot].name; return std::string(n.data(), strnlen(n.data(), n.size())); }
};
using LibraryPtr = std::shared_ptr<const Library>;

// Favourites: whole patches in one standard .syx file, so they stay when a drive is away and any DX7 tool can read them.
class Favourites
{
public:
    explicit Favourites(const std::string& folder) : path_(folder + "/" + kFavourites) {}
    std::vector<Voice> read() const
    {
        std::vector<Voice> out;
        FILE* f = std::fopen(path_.c_str(), "rb");
        uint8_t b[163];
        while (f && std::fread(b, 1, sizeof(b), f) == sizeof(b)) if (b[0] == 0xF0 && b[162] == 0xF7) out.push_back(tidy(b + 6));
        if (f) std::fclose(f);
        return out;
    }
    bool has(const Voice& v) const { const auto a = read(); return std::find(a.begin(), a.end(), v) != a.end(); }
    bool toggle(const Voice& v) const   // false = could not be written, the old file is untouched
    {
        std::vector<Voice> a = read();
        const auto at = std::find(a.begin(), a.end(), v);
        if (at == a.end()) a.push_back(v); else a.erase(at);
        const std::string tmp = path_ + ".new";
        FILE* f = std::fopen(tmp.c_str(), "wb");
        if (!f) return false;
        bool ok = true;
        for (const Voice& x : a)
        {
            uint8_t b[163] = {0xF0, 0x43, 0, 0, 1, 0x1B};
            int sum = 0;
            for (int i = 0; i < kVoice; ++i) { b[6 + i] = x[(size_t)i]; sum += x[(size_t)i]; }
            b[161] = (uint8_t)(-sum & 127); b[162] = 0xF7;
            ok = ok && std::fwrite(b, 1, sizeof(b), f) == sizeof(b);
        }
        ok = std::fflush(f) == 0 && ::fsync(fileno(f)) == 0 && ok;
        ok = std::fclose(f) == 0 && ok;
        if (ok && std::rename(tmp.c_str(), path_.c_str()) == 0) return true;
        std::remove(tmp.c_str());
        return false;
    }

private:
    std::string path_;
};

class Scanner
{
public:
    ~Scanner() { stop(); }

    static LibraryPtr current() { std::lock_guard<std::mutex> l(lock()); return shared(); }
    bool busy() const { return busy_.load(); }
    int seen() const { return seen_.load(); }

    // Looks through every drive in a low-priority thread; the result is shared by all instances of the plugin.
    void start(int delayMs)
    {
        if (busy_.load()) return;
        if (thread_.joinable()) thread_.join();
        stop_.store(false);
        busy_.store(true);
        seen_.store(0);
        thread_ = std::thread([this, delayMs] {
            sched_param sp{};
            pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
            setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
            syscall(SYS_ioprio_set, 1, 0, 3 << 13);   // disk only when nobody else needs it
            for (int t = 0; t < delayMs && !stop_.load(); t += 20) std::this_thread::sleep_for(std::chrono::milliseconds(20));
            if (!stop_.load()) scan();
            busy_.store(false);
        });
    }
    void stop()
    {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
    }

private:
    static std::mutex& lock() { static std::mutex m; return m; }
    static LibraryPtr& shared() { static LibraryPtr p; return p; }

    static bool less(const std::string& a, const std::string& b)   // "Bank 2" before "Bank 10", case ignored
    {
        size_t i = 0, j = 0;
        while (i < a.size() && j < b.size())
        {
            if (std::isdigit((unsigned char)a[i]) && std::isdigit((unsigned char)b[j]))
            {
                size_t p = i, q = j;
                while (p < a.size() && std::isdigit((unsigned char)a[p])) ++p;
                while (q < b.size() && std::isdigit((unsigned char)b[q])) ++q;
                while (i < p && a[i] == '0') ++i;
                while (j < q && b[j] == '0') ++j;
                if (p - i != q - j) return p - i < q - j;
                for (; i < p; ++i, ++j) if (a[i] != b[j]) return a[i] < b[j];
                continue;
            }
            const int x = std::tolower((unsigned char)a[i]), y = std::tolower((unsigned char)b[j]);
            if (x != y) return x < y;
            ++i; ++j;
        }
        return a.size() - i < b.size() - j;
    }
    static std::string base(const std::string& p) { const size_t s = p.rfind('/'); return s == std::string::npos ? p : p.substr(s + 1); }
    static std::string parent(const std::string& p) { const size_t s = p.rfind('/'); return s == std::string::npos ? "" : p.substr(0, s); }
    static bool ends(const std::string& s, const char* e)
    {
        const size_t n = std::strlen(e);
        if (s.size() < n) return false;
        for (size_t i = 0; i < n; ++i) if (std::tolower((unsigned char)s[s.size() - n + i]) != e[i]) return false;
        return true;
    }

    void scan()
    {
        std::vector<std::string> roots;
        if (const char* e = std::getenv("FM1_PATCH_ROOTS"))
        {
            std::string s = e, r;
            for (char c : s + ":") if (c == ':') { if (!r.empty()) roots.push_back(r); r.clear(); } else r += c;
        }
        else roots = {"/nvme", "/media", "/sdcard", "/synths", "/data"};
        std::map<std::string, std::vector<std::string>> syx;
        std::vector<std::string> dbs;
        std::set<std::pair<dev_t, ino_t>> done;   // the same drive is often mounted in several places
        for (const std::string& r : roots) walk(r, 0, done, syx, dbs);
        auto lib = std::make_shared<Library>();
        for (auto& f : syx) addFolder(*lib, f.first, f.second);
        for (const std::string& d : dbs) addDatabase(*lib, d);
        if (stop_.load()) return;
        std::sort(lib->folders.begin(), lib->folders.end(), [](const Folder& a, const Folder& b) {
            return a.name != b.name ? less(a.name, b.name) : a.path < b.path; });
        std::unordered_set<uint64_t> had;
        for (size_t f = 0; f < lib->folders.size(); ++f)
            for (size_t b = 0; b < lib->folders[f].banks.size(); ++b)
            {
                const Bank& bk = lib->folders[f].banks[b];
                ++lib->banks;
                lib->patches += (int)bk.tags.size();
                for (size_t v = 0; v < bk.tags.size(); ++v)
                    if (had.insert(bk.tags[v].hash).second) lib->unique.push_back({(uint32_t)f, (uint32_t)b, (uint8_t)v});
            }
        std::lock_guard<std::mutex> l(lock());
        shared() = lib;
    }

    void walk(const std::string& dir, int depth, std::set<std::pair<dev_t, ino_t>>& done,
              std::map<std::string, std::vector<std::string>>& syx, std::vector<std::string>& dbs)
    {
        struct stat st;
        if (stop_.load() || depth > 14 || ::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return;
        if (!done.insert({st.st_dev, st.st_ino}).second) return;
        DIR* d = ::opendir(dir.c_str());
        if (!d) return;
        std::vector<std::string> sub;
        while (dirent* e = ::readdir(d))
        {
            if (stop_.load()) break;
            const std::string n = e->d_name, p = dir + "/" + n;
            if (n[0] == '.' || n == "lost+found" || n == "System Volume Information" || n == "$RECYCLE.BIN") continue;
            int type = e->d_type;
            if (type == DT_UNKNOWN && ::lstat(p.c_str(), &st) == 0) type = S_ISDIR(st.st_mode) ? DT_DIR : S_ISREG(st.st_mode) ? DT_REG : DT_LNK;
            if (type == DT_DIR) sub.push_back(p);
            else if (type != DT_REG) continue;
            else if (ends(n, ".syx") && n != kFavourites) { syx[dir].push_back(p); seen_.fetch_add(1); }
            else if (ends(n, ".db") && n.find("exed") != std::string::npos) dbs.push_back(p);
        }
        ::closedir(d);
        for (const std::string& s : sub) walk(s, depth + 1, done, syx, dbs);
    }

    static std::string folderName(const std::string& path)
    {
        std::string up = base(parent(path));
        const size_t v = up.find(" - VST - ");   // a plugin's own folder: its name is enough
        if (v != std::string::npos) up = up.substr(v + 9);
        return up.empty() ? base(path) : up + " / " + base(path);
    }

    void addFolder(Library& lib, const std::string& dir, std::vector<std::string>& files)
    {
        std::sort(files.begin(), files.end(), less);
        Folder f;
        f.path = dir;
        f.name = plain(folderName(dir));
        std::vector<Item> singles;
        std::vector<Tag> singleTags;
        for (const std::string& p : files)
        {
            if (stop_.load()) return;
            struct stat st;
            if (::stat(p.c_str(), &st) != 0 || st.st_size < 163 || st.st_size > 4 * 1024 * 1024) continue;
            std::vector<uint8_t> b((size_t)st.st_size);
            FILE* h = std::fopen(p.c_str(), "rb");
            if (!h) continue;
            const size_t got = std::fread(b.data(), 1, b.size(), h);
            std::fclose(h);
            b.resize(got);
            std::string stem = base(p);
            stem = plain(stem.substr(0, stem.size() - 4));
            std::vector<long> banks;
            size_t before = singles.size();
            for (size_t i = 0; i + 8 <= b.size(); ++i)
            {
                if (b[i] != 0xF0 || b[i + 1] != 0x43 || b[i + 2] > 15) continue;
                if (b[i + 3] == 9 && i + 6 + 4096 <= b.size() && clean(b, i + 4, 4098)) { banks.push_back((long)i + 6); i += 4101; }
                else if (b[i + 3] == 0 && i + 6 + kVoice <= b.size() && clean(b, i + 4, kVoice + 2)) { singles.push_back({p, (long)i + 6, false}); singleTags.push_back(tagOf(tidy(&b[i + 6]))); i += 160; }
            }
            if (banks.empty() && singles.size() == before && b.size() == 4096 && clean(b, 0, 4096)) banks.push_back(0);
            for (size_t k = 0; k < banks.size(); ++k)
            {
                Bank bk;
                bk.name = banks.size() > 1 ? stem + " " + std::to_string(k + 1) : stem;
                bk.key = p + "#" + std::to_string(k);
                for (int v = 0; v < kBank; ++v)
                {
                    bk.items.push_back({p, banks[k] + v * kPacked, true});
                    bk.tags.push_back(tagOf(unpack(&b[(size_t)(banks[k] + v * kPacked)])));
                }
                f.banks.push_back(std::move(bk));
            }
        }
        for (size_t i = 0; i < singles.size(); i += kBank)
        {
            Bank bk;
            const size_t n = i / kBank;
            bk.name = "(patchs) " + std::to_string(n + 1);
            bk.key = dir + "/*#" + std::to_string(n);
            bk.items.assign(singles.begin() + (long)i, singles.begin() + (long)std::min(singles.size(), i + kBank));
            bk.tags.assign(singleTags.begin() + (long)i, singleTags.begin() + (long)std::min(singles.size(), i + kBank));
            f.banks.push_back(std::move(bk));
        }
        if (!f.banks.empty()) lib.folders.push_back(std::move(f));
    }
    static bool clean(const std::vector<uint8_t>& b, size_t at, size_t n)   // MIDI data has no byte above 127
    {
        for (size_t i = at; i < at + n; ++i) if (b[i] > 127) return false;
        return true;
    }

    // Dexed Plus: one row per patch, VALUE = the 163-byte single voice dump in base64.
    void addDatabase(Library& lib, const std::string& path)
    {
        std::map<std::string, std::map<std::string, std::vector<Voice>>> cats;
        int rows = 0;
        SqliteTable t;
        t.read(path, "SYSEX", {"VALUE", "FULLPATH", "CATEGORY"}, [&](const std::vector<std::string>& c) {
            const std::vector<uint8_t> m = base64(c[0]);
            if (m.size() >= 6 + (size_t)kVoice && m[0] == 0xF0 && m[1] == 0x43 && m[3] == 0) { cats[c[2]][c[1]].push_back(tidy(&m[6])); ++rows; }
            return !stop_.load() && rows < 60000;
        });
        for (auto& cat : cats)
        {
            Folder f;
            f.path = path + "|" + cat.first;
            f.name = plain("Dexed Plus / " + cat.first);
            std::vector<std::string> names;
            for (auto& b : cat.second) names.push_back(b.first);
            std::sort(names.begin(), names.end(), less);
            for (const std::string& n : names)
            {
                const std::vector<Voice>& v = cat.second[n];
                std::string stem = base(n);
                if (ends(stem, ".syx")) stem.resize(stem.size() - 4);
                for (size_t i = 0; i < v.size(); i += kBank)
                {
                    Bank bk;
                    bk.name = plain(stem) + (v.size() > kBank ? " " + std::to_string(i / kBank + 1) : "");
                    bk.key = f.path + "|" + n + "#" + std::to_string(i / kBank);
                    bk.voices.assign(v.begin() + (long)i, v.begin() + (long)std::min(v.size(), i + kBank));
                    for (const Voice& one : bk.voices) bk.tags.push_back(tagOf(one));
                    f.banks.push_back(std::move(bk));
                }
            }
            lib.folders.push_back(std::move(f));
        }
    }
    static std::vector<uint8_t> base64(const std::string& s)
    {
        std::vector<uint8_t> o;
        uint32_t v = 0;
        int bits = 0;
        for (char c : s)
        {
            int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
            if (d < 0) continue;
            v = v << 6 | (uint32_t)d;
            if ((bits += 6) >= 8) { bits -= 8; o.push_back((uint8_t)(v >> bits)); }
        }
        return o;
    }

    std::thread thread_;
    std::atomic<bool> stop_{false}, busy_{false};
    std::atomic<int> seen_{0};
};

} // namespace dx7
