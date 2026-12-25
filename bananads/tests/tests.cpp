// Host tests for BananaDS's own parts (no ROM needed): settings, the Wi-Fi DNS bridge, the MAC, the mic gate.
// Built and run by CMake's `ctest` (or ./bananads-tests).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "cia.h"
#include "config.h"
#include "ffspeed.h"
#include "mic.h"
#include "wifi.h"

using namespace bananads;

static int fails = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            fails++;                                                     \
        }                                                                \
    } while (0)

static void test_config() {
    Config c;
    CHECK(c.set_line("wifi.dns = altwfc"));
    CHECK(c.set_line("# a comment"));
    CHECK(c.set_line("mic.threshold=\"0.03\""));
    CHECK(!c.set_line("no equals sign"));
    CHECK(c.str("wifi.dns") == "altwfc");
    CHECK(std::fabs(c.real("mic.threshold", 1) - 0.03) < 1e-9);
    CHECK(c.num("missing", 7) == 7);
    CHECK(Config::env_name("mic.hold_ms") == "BANANADS_MIC_HOLD_MS");
    setenv("BANANADS_WIFI_DNS", "wiilink", 1);
    CHECK(c.str("wifi.dns") == "wiilink");  // the environment wins over the file
    unsetenv("BANANADS_WIFI_DNS");
    c.set("jit", "off");
    CHECK(!c.flag("jit", true));
    c.set("jit", "maybe");
    CHECK(c.flag("jit", true));  // not a flag: the default
}

static void test_wifi_names() {
    CHECK(wfc_dns_address("kaeru") == 0xB23E2BD4);    // 178.62.43.212
    CHECK(wfc_dns_address("altwfc") == 0xAC6858ED);   // 172.104.88.237
    CHECK(wfc_dns_address("wiilink") == 0xA7EBE524);  // 167.235.229.36
    CHECK(wfc_dns_address("1.2.3.4") == 0x01020304);
    CHECK(wfc_dns_address("system") == 0);
    CHECK(wfc_dns_address("nonsense") == 0xFFFFFFFF);

    auto a = wifi_mac_from_id("4c4c4544004e4b10805ab4c04f4e3432");
    auto b = wifi_mac_from_id("0123456789abcdef0123456789abcdef");
    CHECK(a[0] == 0x00 && a[1] == 0x09 && a[2] == 0xBF);  // Nintendo's prefix
    CHECK(a != b);                                           // two handhelds, two MACs
    CHECK(a == wifi_mac_from_id("4c4c4544004e4b10805ab4c04f4e3432"));  // and the same one every start
}

static uint16_t be16(const uint8_t* p) { return (uint16_t)(p[0] << 8 | p[1]); }

static void test_dns_frames() {
    // A DNS query from the DS (10.64.0.16:1234) to slirp's DNS (10.64.0.2:53).
    uint8_t q[14 + 20 + 8 + 12] = {};
    const uint8_t dsmac[6] = {0x00, 0x09, 0xBF, 1, 2, 3};
    memcpy(q, WfcDns::kSlirpMAC, 6);
    memcpy(q + 6, dsmac, 6);
    q[12] = 0x08;
    uint8_t* ip = q + 14;
    ip[0] = 0x45;
    ip[9] = 17;
    ip[12] = 10, ip[13] = 64, ip[14] = 0, ip[15] = 16;
    ip[16] = 10, ip[17] = 64, ip[18] = 0, ip[19] = 2;
    uint8_t* udp = ip + 20;
    udp[0] = 0x04, udp[1] = 0xD2;
    udp[3] = 53;
    udp[5] = 8 + 12;
    CHECK(WfcDns::is_dns_query(q, sizeof q));
    udp[3] = 54;
    CHECK(!WfcDns::is_dns_query(q, sizeof q));  // not DNS
    udp[3] = 53;
    ip[19] = 3;
    CHECK(!WfcDns::is_dns_query(q, sizeof q));  // not to slirp's DNS
    CHECK(!WfcDns::is_dns_query(q, 30));         // too short

    uint8_t answer[40];
    for (int i = 0; i < 40; i++) answer[i] = (uint8_t)i;
    uint8_t f[200];
    int n = WfcDns::build_reply(f, sizeof f, dsmac, 0x0A400010, 1234, answer, 40);
    CHECK(n == 14 + 20 + 8 + 40);
    CHECK(!memcmp(f, dsmac, 6));
    CHECK(!memcmp(f + 6, WfcDns::kSlirpMAC, 6));
    CHECK(be16(f + 14 + 2) == 20 + 8 + 40);
    uint32_t sum = 0;  // a valid IPv4 header sums to 0xFFFF
    for (int i = 0; i < 20; i += 2) sum += be16(f + 14 + i);
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    CHECK(sum == 0xFFFF);
    CHECK(be16(f + 34) == 53 && be16(f + 36) == 1234);
    CHECK(!memcmp(f + 42, answer, 40));
    CHECK(WfcDns::build_reply(f, 50, dsmac, 1, 1, answer, 40) == 0);  // doesn't fit
}

// Feeds `blocks` blocks of 1024 samples: noise at `level` (full scale 1) plus a speaker output at `out`.
static int feed(Mic& m, int blocks, double level, double out, uint32_t& seed) {
    std::vector<int16_t> in(1024), spk(512), got(4096);
    int nonzero = 0;
    for (int b = 0; b < blocks; b++) {
        for (auto& s : spk) s = (int16_t)(out * 32767 * ((b + (&s - spk.data())) % 2 ? 1 : -1));
        // A 1024-sample block at 44.1 kHz is ~23 ms: the sound thread hands over four 256-frame chunks meanwhile.
        for (int c = 0; c < 4; c++) m.note_output(spk.data(), (int)spk.size());
        for (auto& s : in) {
            seed = seed * 1664525u + 1013904223u;
            double v = level * 32767 * ((int32_t)seed / 2147483648.0) * 1.7320508;  // uniform: RMS = level
            s = (int16_t)std::max(-32768.0, std::min(32767.0, v));
        }
        m.push(in.data(), (int)in.size(), 44100);
        int n = m.read(got.data(), (int)got.size());
        for (int i = 0; i < n; i++) nonzero += got[i] != 0;
    }
    return nonzero;
}

static void test_mic() {
    uint32_t seed = 1;
    {
        Mic m;  // default gate, threshold 0.15
        CHECK(feed(m, 70, 0.005, 0, seed) == 0);  // learning the floor, then a quiet room: the game hears silence
        CHECK(feed(m, 5, 0.6, 0, seed) > 0);      // a blow: it hears it
        CHECK(m.meter().open);
        feed(m, 30, 0.005, 0, seed);              // quiet again: closes after the hold
        CHECK(!m.meter().open);
    }
    {
        Mic m;
        feed(m, 70, 0.005, 0, seed);
        // The game's own sound leaking into the mic, louder than the threshold alone (0.4 of the speaker's level):
        // learned in the first blocks, then kept out.
        feed(m, 60, 0.2, 0.5, seed);
        CHECK(feed(m, 40, 0.25, 0.6, seed) == 0);
        // Someone blowing while the game plays: still heard.
        int heard = feed(m, 5, 0.6, 0.2, seed);
        if (!heard) fprintf(stderr, "  meter: level %.3f floor %.3f bar %.3f\n", m.meter().level, m.meter().floor, m.meter().bar);
        CHECK(heard > 0);
    }
    {
        // BananaOS #14 (Nintendogs): speech on the RG DS Plus. The rk817 at its 18 dB gain gives a ~0.0001 noise floor
        // (measured: -77 dBFS) and speech far below a blow; at Settings' Medium the game must hear a voice at 0.008
        // (-42 dBFS), not only a blow. Before mic.gain the gate wanted floor + 0.05 and gave the game silence.
        Mic m;
        feed(m, 70, 0.0001, 0, seed);
        std::vector<int16_t> in(1024), got(4096);
        int heard = 0;
        double sum = 0;
        for (int b = 0; b < 10; b++) {
            for (size_t i = 0; i < in.size(); i++)
                in[i] = (int16_t)(0.008 * 1.4142 * 32767 * std::sin(2 * M_PI * 300 * (b * 1024 + i) / 44100.0));
            m.push(in.data(), (int)in.size(), 44100);
            int n = m.read(got.data(), (int)got.size());
            for (int i = 0; i < n; i++) heard += got[i] != 0, sum += (double)got[i] * got[i];
        }
        if (!heard) fprintf(stderr, "  speech: level %.4f floor %.4f bar %.4f\n", m.meter().level, m.meter().floor, m.meter().bar);
        CHECK(heard > 0);
        // and loud enough to count: the game gets it with the gain (10x: ~0.08 RMS), as a DS's own mic amp would
        CHECK(heard > 0 && std::sqrt(sum / heard) / 32768.0 > 0.05);
    }
    {
        // a blow at the gain: clipped to full scale, never wrapped round to the other sign
        Mic m;
        feed(m, 70, 0.0001, 0, seed);
        std::vector<int16_t> in(1024, 20000), got(4096);
        int wrapped = 0, n = 0;
        for (int b = 0; b < 4; b++) {
            m.push(in.data(), (int)in.size(), 44100);
            n = m.read(got.data(), (int)got.size());
        }
        // (the DC high-pass lets a held level sag; the first block after the step is what a sign wrap would show in)
        for (int i = 0; i < n; i++) wrapped += got[i] < -100;
        CHECK(wrapped == 0);
    }
    {
        MicTuning t;
        t.threshold = 0;  // gate off: everything passes
        Mic m(t);
        CHECK(feed(m, 3, 0.01, 0, seed) > 0);
    }
    {
        Mic m;
        m.blow(100);  // the menu's Blow, without a mic
        std::vector<int16_t> got(8192);
        int n = m.read(got.data(), (int)got.size());
        CHECK(n == (int)(100 * Mic::kDSRate / 1000));
        double sum = 0;
        for (int i = 0; i < n; i++) sum += (double)got[i] * got[i];
        CHECK(std::sqrt(sum / n) > 2000);  // loud enough for a game's blow check
        CHECK(m.read(got.data(), 100) == 0);
    }
    {
        Mic m;  // resampling: 44.1 kHz in, ~47.7 kHz out
        MicTuning t;
        t.threshold = 0;
        m.set_tuning(t);
        std::vector<int16_t> in(1024, 1000), got(60000);
        int n = 0;
        for (int i = 0; i < 43; i++) {  // a second, read as it comes (as the emulator does)
            m.push(in.data(), (int)in.size(), 44100);
            n += m.read(got.data(), (int)got.size());
        }
        CHECK(std::abs(n - (int)(44032 * Mic::kDSRate / 44100)) < 64);
    }
    {
        Mic m;  // a second recorded while the game reads nothing: it then gets the newest kMaxLag samples, not
        MicTuning t;  // the whole second late
        t.threshold = 0;
        m.set_tuning(t);
        std::vector<int16_t> in(44100, 1000), got(60000);
        m.push(in.data(), (int)in.size(), 44100);
        CHECK(m.read(got.data(), (int)got.size()) == Mic::kMaxLag);
        CHECK(m.read(got.data(), (int)got.size()) == 0);
    }
}

// kms.ff_speed as the in-game menu saves it ("max" for Max) and as numbers (BananaLinux: Max came back as 2x)
static void test_ff_speed() {
    CHECK(ff_speed_of("max") == 99);
    CHECK(ff_speed_of("3") == 3);
    CHECK(ff_speed_of("2") == 2);
    CHECK(ff_speed_of("99") == 99);
    CHECK(ff_speed_of("4") == 99);
    CHECK(ff_speed_of("") == 2);
    CHECK(ff_speed_of("fast") == 2);
}

// cia_parse on a made-up .cia and on crafted ones: a 64-bit content size near 2^64 wrapped the bounds check and the
// TMD was read past the end of the file (ASan: SEGV in be32)
static void put32le(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void put32be(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static std::vector<uint8_t> make_cia(uint64_t content_field, uint32_t content_len) {
    const uint32_t tmd = 4 + 0x13C + 0xC4 + 64 * 0x24 + 0x30;  // RSA-2048 signature, header, info and one chunk record
    const size_t o_tmd = 0x2040, o_con = (o_tmd + tmd + 63) & ~(size_t)63;
    std::vector<uint8_t> d(o_con + content_len);
    put32le(&d[0], 0x2020);
    put32le(&d[16], tmd);
    put32le(&d[24], (uint32_t)content_field);
    put32le(&d[28], (uint32_t)(content_field >> 32));
    uint8_t* t = &d[o_tmd];
    put32be(t, 0x10004);
    uint8_t* h = t + 4 + 0x13C;
    h[0x9F] = 1;  // one content
    uint8_t* rec = h + 0xC4 + 64 * 0x24;
    put32be(rec + 12, content_len);
    return d;
}
static void test_cia() {
    CiaContent c;
    std::vector<uint8_t> ok = make_cia(0x400, 0x400);
    CHECK(cia_parse(ok.data(), ok.size(), c));
    CHECK(c.len == 0x400 && c.off + c.len == ok.size() && !c.encrypted);
    // the content size near 2^64: o_con + content wrapped below the file's size
    std::vector<uint8_t> wrap = make_cia(~(uint64_t)0 - 0x1000, 0x400);
    CHECK(!cia_parse(wrap.data(), wrap.size(), c));
    // the same with the TMD's offset pushed past the end by a large certificate chain
    std::vector<uint8_t> far = make_cia(0, 0x400);
    put32le(&far[8], 0x7FFFFFC0);
    const uint64_t far_tmd = ((uint64_t)0x2020 + 0x7FFFFFC0 + 63) & ~(uint64_t)63, far_con = (far_tmd + (4 + 0x13C + 0xC4 + 64 * 0x24 +
        0x30) + 63) & ~(uint64_t)63, far_content = (uint64_t)0 - far_con + 0x100;  // o_con + content == 0x100
    put32le(&far[24], (uint32_t)far_content);
    put32le(&far[28], (uint32_t)(far_content >> 32));
    CHECK(!cia_parse(far.data(), far.size(), c));
    // a content longer than the file
    std::vector<uint8_t> big = make_cia(0x400, 0x400);
    put32be(&big[0x2040 + 4 + 0x13C + 0xC4 + 64 * 0x24 + 12], 0x10000);
    CHECK(!cia_parse(big.data(), big.size(), c));
    // a TMD too short for its records
    std::vector<uint8_t> shorttmd = make_cia(0x400, 0x400);
    put32le(&shorttmd[16], 0x300);
    CHECK(!cia_parse(shorttmd.data(), shorttmd.size(), c));
}

int main() {
    test_config();
    test_wifi_names();
    test_dns_frames();
    test_mic();
    test_ff_speed();
    test_cia();
    if (fails) {
        fprintf(stderr, "%d check(s) failed\n", fails);
        return 1;
    }
    printf("all BananaDS host tests passed\n");
    return 0;
}
