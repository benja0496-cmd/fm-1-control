// ub_midiin.h - MIDI input from the USB device (S-1): its knob moves (CC) and pattern changes (program
// change) come back into the plugin so its controls follow the hardware. Original NOXED code,
// GPL-3.0-or-later.
//
// Two routes, like the output side (ob_midi.h):
//   1. /dev/snd/midiC<card>D0 read-only (an input substream can only be opened once)
//   2. if that is busy (the MPC holds the port, which it usually does for a USB MIDI device), the ALSA
//      sequencer through the MPC's own libasound: a port of ours subscribed to the device's kernel client
//      (the route the Open MPC "PC44 Monitor" style plugins use on a Live III).
// A thread polls every 2 ms and hands complete channel messages to a callback (on that thread). Never
// touches the audio thread.
// Copied for FM-1 Control; change: reopens when findCard() names another card while connected.
#pragma once

#include "ob_midi.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

namespace ubmidi {

// Running-status MIDI byte parser for channel voice messages (real time bytes ignored, SysEx skipped).
class Parser
{
public:
    template <class F> void feed(uint8_t b, F&& out)
    {
        if (b >= 0xF8) return;                         // real time: may appear anywhere
        if (b & 0x80)
        {
            if (b >= 0xF0) { status_ = 0; sysex_ = b == 0xF0; return; }
            sysex_ = false;
            status_ = b;
            n_ = 0;
            return;
        }
        if (sysex_ || !status_) return;
        data_[n_++] = b;
        const uint8_t st = status_ & 0xF0;
        const int need = (st == 0xC0 || st == 0xD0) ? 1 : 2;
        if (n_ >= need)
        {
            out(status_, data_[0], need > 1 ? data_[1] : 0);
            n_ = 0;                                    // running status: keep status_
        }
    }

private:
    uint8_t status_ = 0, data_[2] = {0, 0};
    int n_ = 0;
    bool sysex_ = false;
};

struct SeqIn
{
    void* seq = nullptr;
    void* dec = nullptr;
    int port = -1;
    int (*open)(void**, const char*, int, int) = nullptr;
    int (*close)(void*) = nullptr;
    int (*setName)(void*, const char*) = nullptr;
    int (*createPort)(void*, const char*, unsigned, unsigned) = nullptr;
    int (*connectFrom)(void*, int, int, int) = nullptr;
    int (*input)(void*, void**) = nullptr;
    int (*decNew)(size_t, void**) = nullptr;
    void (*decFree)(void*) = nullptr;
    long (*decode)(void*, unsigned char*, long, const void*) = nullptr;
    void (*noStatus)(void*, int) = nullptr;

    bool load()
    {
        if (open) return true;
        void* h = dlopen("libasound.so.2", RTLD_NOW | RTLD_NOLOAD);
        if (!h) h = dlopen("libasound.so.2", RTLD_NOW);
        if (!h) return false;
        bool all = true;
        auto get = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(h, name));
            if (!fn) all = false;
        };
        get(open, "snd_seq_open"); get(close, "snd_seq_close"); get(setName, "snd_seq_set_client_name");
        get(createPort, "snd_seq_create_simple_port"); get(connectFrom, "snd_seq_connect_from");
        get(input, "snd_seq_event_input"); get(decNew, "snd_midi_event_new"); get(decFree, "snd_midi_event_free");
        get(decode, "snd_midi_event_decode"); get(noStatus, "snd_midi_event_no_status");
        if (!all) open = nullptr;
        return all;
    }
    bool connect(int client, std::string& err)
    {
        if (!load()) { err = "no ALSA sequencer"; return false; }
        if (open(&seq, "default", 2 /* input */, 1 /* nonblock */) < 0 || !seq) { err = "seq open failed"; seq = nullptr; return false; }
        setName(seq, "FM-1 Control in");
        port = createPort(seq, "in", (1u << 1) | (1u << 6) /* WRITE | SUBS_WRITE */, (1u << 1) | (1u << 20));
        if (port < 0 || connectFrom(seq, port, client, 0) < 0 || decNew(256, &dec) < 0)
        {
            err = "seq subscribe to client " + std::to_string(client) + " failed";
            disconnect();
            return false;
        }
        noStatus(dec, 1);   // always write the status byte
        return true;
    }
    // Decoded bytes of all pending events; -1 when the connection is gone.
    template <class F> int poll(F&& byteOut)
    {
        int got = 0;
        for (int k = 0; k < 64; ++k)
        {
            void* ev = nullptr;
            int r = input(seq, &ev);
            if (r == -EAGAIN || r == -ENOSPC) return got;
            if (r < 0) return got ? got : -1;
            if (!ev) return got;
            unsigned char buf[16];
            long n = decode(dec, buf, sizeof(buf), ev);
            for (long i = 0; i < n; ++i) byteOut(buf[i]);
            ++got;
        }
        return got;
    }
    void disconnect()
    {
        if (dec) { decFree(dec); dec = nullptr; }
        if (seq) { close(seq); seq = nullptr; }
        port = -1;
    }
};

class Receiver
{
public:
    using Handler = std::function<void(uint8_t status, uint8_t d1, uint8_t d2)>;
    Receiver(std::function<int()> findCard, Handler h) : findCard_(std::move(findCard)), handler_(std::move(h)) {}
    ~Receiver() { stop(); }

    void start()
    {
        if (thread_.joinable()) return;
        stop_.store(false);
        thread_ = std::thread([this] { run(); });
    }
    void stop()
    {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
    }
    std::string status()
    {
        std::lock_guard<std::mutex> l(m_);
        return text_;
    }
    uint32_t received() const { return count_.load(); }

private:
    void setText(const std::string& t) { std::lock_guard<std::mutex> l(m_); text_ = t; }

    void run()
    {
        int fd = -1;
        bool useSeq = false;
        SeqIn seq;
        Parser parser;
        auto emit = [this](uint8_t s, uint8_t a, uint8_t b) { count_.fetch_add(1); handler_(s, a, b); };
        auto feed = [&](uint8_t b) { parser.feed(b, emit); };
        auto lastTry = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        auto lastCheck = lastTry;
        int card = -2;
        while (!stop_.load())
        {
            if (fd < 0 && !useSeq && std::chrono::steady_clock::now() - lastTry > std::chrono::seconds(2))
            {
                lastTry = std::chrono::steady_clock::now();
                const char* forced = std::getenv("UB_MIDI_IN");   // desktop tests: a FIFO
                card = forced ? 0 : findCard_();
                if (forced)
                {
                    fd = ::open(forced, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                    setText(fd >= 0 ? std::string("in ") + forced : std::string("in: ") + std::strerror(errno));
                }
                else if (card < 0) setText("in: no device");
                else
                {
                    char path[64];
                    std::snprintf(path, sizeof(path), "/dev/snd/midiC%dD0", card);
                    fd = ::open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                    if (fd >= 0) setText(std::string("in hw:") + std::to_string(card) + ",0");
                    else if (errno == EBUSY)
                    {
                        std::string err;
                        const int client = obmidi::Seq::clientForCard(card, "");
                        if (client >= 0 && seq.connect(client, err)) { useSeq = true; setText("in seq " + std::to_string(client)); }
                        else setText("in: port busy (" + (err.empty() ? std::string("no seq client") : err) + ")");
                    }
                    else if (errno == ENOENT) setText("in: no MIDI port");
                    else setText(std::string("in: ") + std::strerror(errno));
                }
            }
            if ((fd >= 0 || useSeq) && std::chrono::steady_clock::now() - lastCheck > std::chrono::seconds(1))
            {
                lastCheck = std::chrono::steady_clock::now();
                if (!std::getenv("UB_MIDI_IN") && findCard_() != card)
                {
                    if (fd >= 0) { ::close(fd); fd = -1; }
                    if (useSeq) { seq.disconnect(); useSeq = false; }
                    setText("in: searching");
                    lastTry = lastCheck - std::chrono::seconds(10);
                }
            }
            bool any = false;
            if (fd >= 0)
            {
                uint8_t buf[256];
                ssize_t n = ::read(fd, buf, sizeof(buf));
                if (n > 0) { for (ssize_t i = 0; i < n; ++i) feed(buf[i]); any = true; }
                else if (n < 0 && errno != EAGAIN && errno != EINTR) { ::close(fd); fd = -1; setText("in: device gone"); }
            }
            else if (useSeq)
            {
                int r = seq.poll(feed);
                if (r < 0) { seq.disconnect(); useSeq = false; setText("in: device gone"); }
                else any = r > 0;
            }
            if (!any) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (fd >= 0) ::close(fd);
        if (useSeq) seq.disconnect();
    }

    std::function<int()> findCard_;
    Handler handler_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<uint32_t> count_{0};
    std::mutex m_;
    std::string text_ = "in: starting";
};

} // namespace ubmidi
