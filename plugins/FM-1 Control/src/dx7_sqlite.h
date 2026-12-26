// dx7_sqlite.h - reads one table of an SQLite 3 file, read only and without the SQLite library: just enough for the
// preset database of Dexed Plus (dexed+.db, table SYSEX). Never writes, never locks. GPL-3.0-or-later.
#pragma once

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace dx7 {

class SqliteTable
{
public:
    ~SqliteTable() { if (f_) std::fclose(f_); }

    // Calls row() with the wanted columns of every row, in rowid order, until it returns false.
    bool read(const std::string& path, const std::string& table, const std::vector<std::string>& columns,
              const std::function<bool(const std::vector<std::string>&)>& row)
    {
        f_ = std::fopen(path.c_str(), "rb");
        uint8_t h[100];
        if (!f_ || std::fread(h, 1, 100, f_) != 100 || std::memcmp(h, "SQLite format 3", 16) != 0) return false;
        page_ = (h[16] << 8) | h[17];
        if (page_ == 1) page_ = 65536;
        if (page_ < 512 || (page_ & (page_ - 1))) return false;
        usable_ = page_ - h[20];
        if (usable_ < 480) return false;
        uint32_t root = 0;
        std::vector<int> want;
        walk(1, 0, [&](const std::vector<std::string>& c) {
            if (c.size() < 5 || c[0] != "table" || upper(c[1]) != upper(table)) return true;
            root = (uint32_t)std::strtoul(c[3].c_str(), nullptr, 10);
            const std::vector<std::string> have = columnNames(c[4]);
            for (const std::string& w : columns)
            {
                int at = -1;
                for (size_t i = 0; i < have.size(); ++i) if (upper(have[i]) == upper(w)) at = (int)i;
                want.push_back(at);
            }
            return false;
        });
        if (!root) return false;
        for (int w : want) if (w < 0) return false;
        visited_ = 0;
        walk(root, 0, [&](const std::vector<std::string>& c) {
            std::vector<std::string> out;
            for (int w : want) out.push_back((size_t)w < c.size() ? c[(size_t)w] : std::string());
            return row(out);
        });
        return true;
    }

private:
    using Row = std::function<bool(const std::vector<std::string>&)>;

    static std::string upper(std::string s) { for (char& c : s) c = (char)std::toupper((unsigned char)c); return s; }

    static std::vector<std::string> columnNames(const std::string& sql)
    {
        std::vector<std::string> out;
        size_t i = sql.find('(');
        if (i == std::string::npos) return out;
        int depth = 0;
        std::string part;
        for (++i; i < sql.size(); ++i)
        {
            const char c = sql[i];
            if (c == '(') ++depth;
            if (c == ')' && depth-- == 0) break;
            if (c == ',' && depth == 0) { out.push_back(firstWord(part)); part.clear(); }
            else part += c;
        }
        out.push_back(firstWord(part));
        return out;
    }
    static std::string firstWord(const std::string& s)
    {
        std::string w;
        for (char c : s)
        {
            if (std::isspace((unsigned char)c)) { if (!w.empty()) break; continue; }
            if (c != '"' && c != '`' && c != '[' && c != ']') w += c;
        }
        return w;
    }

    bool load(uint32_t n, std::vector<uint8_t>& p)
    {
        if (n == 0) return false;
        p.resize((size_t)page_);
        return std::fseek(f_, (long)(n - 1) * page_, SEEK_SET) == 0 && std::fread(p.data(), 1, p.size(), f_) == p.size();
    }
    static uint32_t u16(const uint8_t* p) { return (uint32_t)(p[0] << 8 | p[1]); }
    static uint32_t u32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
    static bool varint(const std::vector<uint8_t>& b, size_t& at, uint64_t& v)
    {
        v = 0;
        for (int i = 0; i < 9; ++i)
        {
            if (at >= b.size()) return false;
            const uint8_t c = b[at++];
            if (i == 8) { v = v << 8 | c; return true; }
            v = v << 7 | (c & 127);
            if (!(c & 128)) return true;
        }
        return true;
    }

    bool walk(uint32_t n, int depth, const Row& row)   // false = stop
    {
        std::vector<uint8_t> p;
        if (depth > 20 || ++visited_ > 2000000 || !load(n, p)) return true;
        const size_t h = n == 1 ? 100 : 0;
        const int type = p[h];
        if (type != 5 && type != 13) return true;
        const uint32_t cells = u16(&p[h + 3]);
        const size_t ptr = h + (type == 5 ? 12 : 8);
        if (ptr + cells * 2 > p.size()) return true;
        for (uint32_t i = 0; i < cells; ++i)
        {
            size_t at = u16(&p[ptr + i * 2]);
            if (type == 5)
            {
                if (at + 4 > p.size()) continue;
                if (!walk(u32(&p[at]), depth + 1, row)) return false;
                continue;
            }
            uint64_t size, id;
            if (!varint(p, at, size) || !varint(p, at, id) || size > 1000000) continue;
            std::vector<uint8_t> rec;
            if (payload(p, at, (size_t)size, rec) && !row(columnsOf(rec, id))) return false;
        }
        return type == 13 || walk(u32(&p[h + 8]), depth + 1, row);
    }

    bool payload(const std::vector<uint8_t>& p, size_t at, size_t size, std::vector<uint8_t>& out)
    {
        const size_t u = (size_t)usable_, x = u - 35, m = (u - 12) * 32 / 255 - 23;
        size_t local = size;
        if (size > x) { const size_t k = m + (size - m) % (u - 4); local = k <= x ? k : m; }
        if (at + local > p.size()) return false;
        out.assign(p.begin() + (long)at, p.begin() + (long)(at + local));
        if (local == size) return true;
        if (at + local + 4 > p.size()) return false;
        uint32_t next = u32(&p[at + local]);
        std::vector<uint8_t> o;
        while (out.size() < size)
        {
            if (!load(next, o)) return false;
            const size_t take = std::min(size - out.size(), u - 4);
            out.insert(out.end(), o.begin() + 4, o.begin() + 4 + (long)take);
            next = u32(o.data());
        }
        return true;
    }

    static std::vector<std::string> columnsOf(const std::vector<uint8_t>& r, uint64_t id)
    {
        std::vector<std::string> out;
        size_t at = 0;
        uint64_t head, t;
        if (!varint(r, at, head) || head > r.size()) return out;
        size_t body = (size_t)head;
        while (at < head && varint(r, at, t))
        {
            static const int ints[] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0, 0, 0};
            const size_t n = t < 12 ? (size_t)ints[t] : (size_t)((t - 12) / 2);
            if (n > r.size() - body) break;
            if (t >= 12) out.emplace_back((const char*)r.data() + body, n);
            else if (t == 8 || t == 9) out.push_back(t == 9 ? "1" : "0");
            else if (t == 0) out.push_back(out.empty() ? std::to_string(id) : std::string());
            else if (t == 7) out.emplace_back();
            else
            {
                int64_t v = (int8_t)r[body];
                for (size_t k = 1; k < n; ++k) v = (int64_t)((uint64_t)v << 8 | r[body + k]);
                out.push_back(std::to_string(v));
            }
            body += n;
        }
        return out;
    }

    FILE* f_ = nullptr;
    int page_ = 0, usable_ = 0;
    int visited_ = 0;
};

} // namespace dx7
