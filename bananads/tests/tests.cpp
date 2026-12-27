// Host tests for BananaDS's own parts (no ROM needed): settings, the Wi-Fi DNS bridge, the MAC, the mic gate, the
// WFC settings.
// Built and run by CMake's `ctest` (or ./bananads-tests).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "NDS.h"
#include "Platform.h"
#include "SPI_Firmware.h"
#include "cheats.h"
#include "cia.h"
#include "config.h"
#include "emu.h"
#include "ffspeed.h"
extern "C" {
#include "lang.h"  // (the menu's language, as menu.c has it)
}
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

#include "NDS.h"

// melonDS's square root unit (patches/melonds/0450, melonDS #2795): once the root passes 2^31, the trial value
// (root << 1) + 1 was made in 32 bits and lost its top bit, so a 64-bit root came out one too high.
namespace {
struct SqrtProbe : melonDS::NDS {
    uint32_t root64(uint64_t v) {
        SqrtCnt = 1;  // 64-bit mode
        SqrtVal[0] = (uint32_t)v;
        SqrtVal[1] = (uint32_t)(v >> 32);
        SqrtDone(0);
        return SqrtRes;
    }
};
}

static void test_sqrt64() {
    auto nds = std::make_unique<SqrtProbe>();
    CHECK(nds->root64(0xC000000000000000ull) == 0xDDB3D742u);  // was 0xDDB3D743
    CHECK(nds->root64(0xFFFFFFFFFFFFFFFFull) == 0xFFFFFFFFu);
    CHECK(nds->root64(0x4000000000000000ull) == 0x80000000u);
}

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

static long file_size(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 ? (long)st.st_size : -1;
}

static void put_file(const std::string& path, const std::vector<uint8_t>& b) {
    FILE* f = fopen(path.c_str(), "wb");
    if (f) {
        fwrite(b.data(), 1, b.size(), f);
        fclose(f);
    }
}

static bool has_id(const melonDS::Firmware& fw, const uint8_t* id) {
    const auto& ap = fw.GetAccessPoints()[0];
    return !memcmp(ap.NintendoWFCID, id, 6) && ap.Checksum == melonDS::CRC16(ap.Bytes, 0xFE, 0);
}

// The Nintendo WFC settings kept between sessions (BananaLinux #174): the game's write goes out the way the
// firmware's writes do (Platform::WriteFirmware), the next session's firmware has it; a damaged file or one of the
// wrong size is left out and the DS starts with fresh settings, as on its first start
static void test_wfc() {
    char dir[] = "/tmp/bananads-wfc-XXXXXX";
    CHECK(mkdtemp(dir) != nullptr);
    setenv("BANANADS_DATA", dir, 1);
    const std::string path = std::string(dir) + "/wfcsettings.bin";
    const uint8_t id[6] = {0x66, 0xdd, 0xbe, 0x04, 0x73, 0x0c};
    Config cfg;
    {
        Emu e(cfg);
        melonDS::Firmware fw(0);
        e.load_wfc_settings(fw);  // no file yet
        CHECK(file_size(path) == -1);
        auto& ap = fw.GetAccessPoints()[0];  // the game's first WFC connection: a WFC ID in connection 1
        memcpy(ap.NintendoWFCID, id, 6);
        ap.UpdateChecksum();
        const uint32_t off = fw.GetWifiAccessPointOffset();
        melonDS::Platform::WriteFirmware(fw, off, fw.Length() - off, &e);
        CHECK(file_size(path) == (long)kWfcSettingsSize);
    }
    std::vector<uint8_t> saved;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        saved.resize(kWfcSettingsSize);
        saved.resize(fread(saved.data(), 1, saved.size(), f));
        fclose(f);
    }
    CHECK(saved.size() == kWfcSettingsSize);
    {
        Emu e(cfg);  // the next session
        melonDS::Firmware fw(0);
        e.load_wfc_settings(fw);
        CHECK(has_id(fw, id));
        melonDS::Firmware dsi(1);  // a DSi game's firmware too
        Emu e2(cfg);
        e2.load_wfc_settings(dsi);
        CHECK(has_id(dsi, id));
    }
    const melonDS::Firmware fresh(0);
    const auto& fresh_ap = fresh.GetAccessPoints()[0];
    if (saved.size() == kWfcSettingsSize) {
        std::vector<uint8_t> bad = saved;  // connection 1's bytes damaged (its checksum no longer matches)
        bad[3 * 512 + 0x40] ^= 0x5a;
        put_file(path, bad);
        Emu e(cfg);
        melonDS::Firmware fw(0);
        e.load_wfc_settings(fw);
        CHECK(!has_id(fw, id));
        CHECK(!memcmp(fw.GetAccessPoints()[0].Bytes, fresh_ap.Bytes, sizeof fresh_ap.Bytes));
    }
    for (size_t n : {(size_t)0, (size_t)100, kWfcSettingsSize - 1, kWfcSettingsSize + 1}) {
        std::vector<uint8_t> b = saved;  // cut short or too long: not this file at all
        b.resize(n, 0);
        put_file(path, b);
        Emu e(cfg);
        melonDS::Firmware fw(0);
        e.load_wfc_settings(fw);
        CHECK(!memcmp(fw.GetAccessPoints()[0].Bytes, fresh_ap.Bytes, sizeof fresh_ap.Bytes));
        CHECK(file_size(path) == -1 && file_size(path + ".bad") == (long)n);  // set aside, not overwritten later
    }
    {
        setenv("BANANADS_WIFI_WFC_SETTINGS", "off", 1);  // off: nothing read or written
        put_file(path, saved);
        Emu e(cfg);
        melonDS::Firmware fw(0);
        e.load_wfc_settings(fw);
        CHECK(!has_id(fw, id));
        unlink(path.c_str());
        const uint32_t off = fw.GetWifiAccessPointOffset();
        memcpy(fw.GetAccessPoints()[0].NintendoWFCID, id, 6);
        melonDS::Platform::WriteFirmware(fw, off, fw.Length() - off, &e);
        CHECK(file_size(path) == -1);
        unsetenv("BANANADS_WIFI_WFC_SETTINGS");
    }
    unlink((path + ".bad").c_str());
    rmdir(dir);
    unsetenv("BANANADS_DATA");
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

#if defined(JIT_ENABLED) && !defined(BANANADS_JIT)
// melonDS #2816: Thumb's PC-relative LDR reads a word-aligned literal even at PC = 2 mod 4.
// Compiling a block interprets it once; enter it again to exercise the generated load.
static void test_thumb_literals() {
    using melonDS::CPUExecuteMode;
    auto nds = std::make_unique<melonDS::NDS>();
    nds->Reset();
    // Execute the ARM9 directly. Normally RunFrame sets the console for JIT memory accesses.
    auto* previous = melonDS::NDS::Current;
    melonDS::NDS::Current = nds.get();
    nds->CurCPU = 0;
    CHECK(nds->IsJITEnabled());
    CHECK(nds->JIT.LiteralOptimizationsEnabled());
    auto& cpu = nds->ARM9;
    for (uint32_t offset : {0u, 2u}) {
        const uint32_t base = 0x02001000 + offset * 0x100;
        const uint32_t pool = base + 64;
        // ldr r0, [pc, #60]; b .  (preceded by a nop in the halfword-offset case)
        cpu.DataWrite32(base, offset ? 0x480f46c0 : 0xe7fe480f);
        cpu.DataWrite32(base + 4, 0xe7fee7fe);
        auto load = [&](bool jit) {
            cpu.R[0] = 0;
            cpu.JumpTo((base + offset) | 1);
            nds->ARM9Target = nds->ARM9Timestamp + 128;
            if (jit) cpu.Execute<CPUExecuteMode::JIT>();
            else cpu.Execute<CPUExecuteMode::Interpreter>();
            return cpu.R[0];
        };
        for (uint32_t value : {0x12345678u, 0x4a8u, 0x76543210u}) {
            cpu.DataWrite32(pool, value);
            CHECK(load(false) == value);
            CHECK(load(true) == value);
            uint32_t actual = load(true);
            if (actual != value)
                fprintf(stderr, "Thumb LDR at +%u: compiled %#x, expected %#x\n", offset, actual, value);
            CHECK(actual == value);
        }
    }
    // ARM code's literals, unchanged by the Thumb fix: ldr r0, [pc, #56]; b .
    const uint32_t base = 0x02002000;
    cpu.DataWrite32(base, 0xe59f0038);
    cpu.DataWrite32(base + 4, 0xeafffffe);
    for (uint32_t value : {0x12345678u, 0x4a8u, 0x76543210u}) {
        cpu.DataWrite32(base + 64, value);
        for (int run = 0; run < 2; run++) {  // compile, then the compiled block
            cpu.R[0] = 0;
            cpu.JumpTo(base);
            nds->ARM9Target = nds->ARM9Timestamp + 128;
            cpu.Execute<CPUExecuteMode::JIT>();
            CHECK(cpu.R[0] == value);
        }
    }
    melonDS::NDS::Current = previous;
}
#endif

// the in-game Fast-forward row: the live state (Off, 2x, 3x, Max) and, while it is off, the speed saved for
// the next launch and for the hotkey (frontend_kms mh_opt_get / mh_opt_value_name / mh_opt_set, through ffspeed.h)
static void test_ff_menu() {
    static const int speeds[4] = {0, 2, 3, 99};  // the menu's Fast-forward values: Off, 2x, 3x, Max
    char label[32];
    // at a relaunch fast-forward is off: the row is Off, not the saved speed
    CHECK(ff_menu_value(speeds, 0) == 0);
    CHECK(ff_menu_value(speeds, speeds[3]) == 3);  // (Max is a value of the row, so the menu can still pick it)
    CHECK(ff_menu_value(speeds, 0) != ff_menu_value(speeds, speeds[3]));  // (the row is not the saved speed yet)
    CHECK(ff_menu_value(speeds, ff_speed_of("max")) == 3);  // (the saved "max" is the row's Max)
    // while it is off, the label names the speed saved for the next launch and for the hotkey
    ff_menu_label(label, sizeof label, speeds, 0, speeds[3]);
    CHECK(strcmp(label, "Off (Max saved)") == 0);
    ff_menu_label(label, sizeof label, speeds, 0, speeds[1]);
    CHECK(strcmp(label, "Off (2x saved)") == 0);
    ff_menu_label(label, sizeof label, speeds, 0, speeds[2]);
    CHECK(strcmp(label, "Off (3x saved)") == 0);
    // the hotkey or the row turns it on: the row follows the live speed
    CHECK(ff_menu_value(speeds, speeds[1]) == 1);
    CHECK(ff_menu_value(speeds, speeds[2]) == 2);
    CHECK(ff_menu_value(speeds, speeds[3]) == 3);
    ff_menu_label(label, sizeof label, speeds, 1, speeds[3]);
    CHECK(strcmp(label, "2x") == 0);
    ff_menu_label(label, sizeof label, speeds, 2, speeds[3]);
    CHECK(strcmp(label, "3x") == 0);
    ff_menu_label(label, sizeof label, speeds, 3, speeds[3]);
    CHECK(strcmp(label, "Max") == 0);
    // after a toggle-off (F + X, or R2 let go) the live state is off again: the same label as at a relaunch
    ff_menu_label(label, sizeof label, speeds, 0, speeds[3]);
    CHECK(strcmp(label, "Off (Max saved)") == 0);
    // the row's values: Off, 2x, 3x, Max, and the speed each one fast-forwards at
    CHECK(ff_menu_speed(speeds, 0) == 0);
    CHECK(ff_menu_speed(speeds, 1) == 2);
    CHECK(ff_menu_speed(speeds, 2) == 3);
    CHECK(ff_menu_speed(speeds, 3) == 99);
    char name[16];
    ff_menu_name(name, sizeof name, speeds, 0);
    CHECK(strcmp(name, "Off") == 0);
    ff_menu_name(name, sizeof name, speeds, 1);
    CHECK(strcmp(name, "2x") == 0);
    ff_menu_name(name, sizeof name, speeds, 2);
    CHECK(strcmp(name, "3x") == 0);
    ff_menu_name(name, sizeof name, speeds, 3);
    CHECK(strcmp(name, "Max") == 0);
    // every value fast-forwards at the speed it names, and reads back as itself
    for (int v = 1; v < 4; v++) CHECK(ff_menu_value(speeds, ff_menu_speed(speeds, v)) == v);
    // choosing a speed fast-forwards at it and saves it for the next launch; choosing Off only stops fast-forward for
    // this game, so the speed that is saved stays saved
    const FfChoice max = ff_menu_choose(speeds, 3);
    CHECK(max.speed == 99 && max.save == 99);
    const FfChoice three = ff_menu_choose(speeds, 2);
    CHECK(three.speed == 3 && three.save == 3);
    const FfChoice off = ff_menu_choose(speeds, 0);
    CHECK(off.speed == 0 && off.save == 0);
}

// the row's label in a language: it is built at runtime, so no table can hold it; it is looked up as a whole, else
// from its pieces, and the menu's own lookup of the value name must then leave the finished line alone. lang_init
// loads a language once per process, so each language runs in a child. `back` gets what the menu's lookup
// (lang_tr of the value name, menu.c) gives back for the label.
static bool label_in_language(const char* dir, const char* code, int value, int saved, char* out, size_t n,
                              char* back, size_t nb) {
    int fds[2];
    if (pipe(fds) != 0) return false;
    const pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return false; }
    if (pid == 0) {
        close(fds[0]);
        setenv("BANANA_LANGUAGE", code, 1);
        setenv("BANANA_LANG_DIR", dir, 1);
        lang_init("bananads");
        static const int speeds[4] = {0, 2, 3, 99};
        char label[FF_MENU_LABEL_MAX], buf[2 * FF_MENU_LABEL_MAX + 4];
        ff_menu_label_tr(label, sizeof label, speeds, value, saved, lang_tr, lang_keep);
        const int len = snprintf(buf, sizeof buf, "%s\n%s\n", label, lang_tr(label));
        if (len > 0 && write(fds[1], buf, (size_t)len) < 0) {}
        _exit(0);
    }
    close(fds[1]);
    char buf[2 * FF_MENU_LABEL_MAX + 4] = {0};
    const ssize_t got = read(fds[0], buf, sizeof buf - 1);
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (got <= 0) return false;
    char* nl = strchr(buf, '\n');
    if (!nl) return false;
    *nl = 0;
    char* second = nl + 1;
    if (char* nl2 = strchr(second, '\n')) *nl2 = 0;
    snprintf(out, n, "%s", buf);
    snprintf(back, nb, "%s", second);
    return true;
}

static bool write_text_file(const std::string& path, const std::string& text) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    return fclose(f) == 0 && ok;
}

// R065: no language may be left with an English Fast-forward row. The row's label is built at runtime ("Off (Max
// saved)"), which no table holds, so it is looked up here: as a whole when a language has a row for it, else from its
// pieces -- and the words the row is built from ("Off", "Max") are in every language's table.
static void test_ff_menu_language() {
    char dir_tmpl[] = "/tmp/bananads-lang-XXXXXX";
    char* dir = mkdtemp(dir_tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string d = dir;
    // a row for the composed line in a language whose words run long: the line is drawn whole, not cut short
    CHECK(write_text_file(d + "/ww.tsv", "bananads\t\tOff\tВыкл\nbananads\t\tMax\tМакс\n"
                                         "bananads\t\tOff (%s saved)\tВыкл (сохранена скорость %s)\n"));
    // an exact row for the English line, and no pattern
    CHECK(write_text_file(d + "/vv.tsv",
                          "bananads\t\tOff\tVVOFF\nbananads\t\tMax\tVVMAX\nbananads\t\tOff (Max saved)\tVVWHOLE\n"));
    // a language with the two words the row is built from and no row for the composed line: every language today
    CHECK(write_text_file(d + "/zz.tsv", "bananads\t\tOff\tZZOFF\nbananads\t\tMax\tZZMAX\n"));
    // a language that has a row for the composed line, as a pattern (one row translates every saved speed)
    CHECK(write_text_file(d + "/yy.tsv",
                          "bananads\t\tOff\tYYOFF\nbananads\t\tMax\tYYMAX\nbananads\t\tOff (%s saved)\tYYOFF %s YYSAVED\n"));
    // a language whose own words, put together, would match a row of its own if the finished line were looked up
    // again: a line the frontend composed is drawn as it is
    CHECK(write_text_file(d + "/xx.tsv",
                          "bananads\t\tOff\tXXOFF\nbananads\t\tMax\tXXMAX\nbananads\t\tXXOFF (%s)\tXXROW %s XXEND\n"));

    char label[64], back[64];
    // English: the line as it is
    CHECK(label_in_language(d.c_str(), "en", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "Off (Max saved)") == 0);
    // a language with the words but no row for the line: both translated, no English word left in the row
    CHECK(label_in_language(d.c_str(), "zz", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "ZZOFF (ZZMAX)") == 0);
    CHECK(strstr(label, "saved") == nullptr);
    CHECK(strcmp(back, label) == 0);  // the menu's own lookup gives the finished line back unchanged
    // at another saved speed too; and a live value is one piece, which the menu translates itself
    CHECK(label_in_language(d.c_str(), "zz", 0, 2, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "ZZOFF (2x)") == 0);
    CHECK(label_in_language(d.c_str(), "zz", 3, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "Max") == 0);
    CHECK(strcmp(back, "ZZMAX") == 0);
    // a language with a row for the line: one piece, and the saved speed's name in the language fills it in
    CHECK(label_in_language(d.c_str(), "yy", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "YYOFF YYMAX YYSAVED") == 0);  // the speed's name in the language, not the English "Max"
    CHECK(strcmp(back, label) == 0);
    CHECK(label_in_language(d.c_str(), "yy", 0, 2, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "YYOFF 2x YYSAVED") == 0);  // a name with no translation fills the row as it is
    CHECK(label_in_language(d.c_str(), "ww", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "Выкл (сохранена скорость Макс)") == 0);
    CHECK(strcmp(back, label) == 0);
    CHECK(label_in_language(d.c_str(), "vv", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "VVWHOLE") == 0);
    // the finished line is not looked up again: a row that would match it must not rewrite what the row shows
    CHECK(label_in_language(d.c_str(), "xx", 0, 99, label, sizeof label, back, sizeof back));
    CHECK(strcmp(label, "XXOFF (XXMAX)") == 0);
    CHECK(strcmp(back, label) == 0);

    unlink((d + "/zz.tsv").c_str());
    unlink((d + "/yy.tsv").c_str());
    unlink((d + "/xx.tsv").c_str());
    unlink((d + "/ww.tsv").c_str());
    unlink((d + "/vv.tsv").c_str());
    rmdir(d.c_str());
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

// DSiWare saves (R043): an external save of the wrong length must not replace the NAND's, and an export must never
// leave half a save where the good one was.
static std::string read_bytes(const std::string& path) {
    std::string out;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) out.append(buf, n);
        fclose(f);
    }
    return out;
}

static bool write_bytes(const std::string& path, size_t n, char c) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    std::vector<char> b(n, c);
    const bool ok = n == 0 || fwrite(b.data(), 1, n, f) == n;
    return fclose(f) == 0 && ok;
}

static bool write_str(const std::string& path, const std::string& b) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = b.empty() || fwrite(b.data(), 1, b.size(), f) == b.size();
    return fclose(f) == 0 && ok;
}

// the bytes are in one of the files of the folder (a save that was replaced is kept beside the new one)
static bool bytes_in_dir(const std::string& dir, const std::string& bytes) {
    DIR* dp = opendir(dir.c_str());
    if (!dp) return false;
    bool found = false;
    while (dirent* e = readdir(dp)) {
        if (read_bytes(dir + "/" + e->d_name) == bytes) {
            found = true;
            break;
        }
    }
    closedir(dp);
    return found;
}

static void test_dsi_saves() {
    char dir_tmpl[] = "/tmp/bananads-save-test-XXXXXX";
    char* dir = mkdtemp(dir_tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string d = dir;
    const std::string save = d + "/game.public.sav";
    const std::string tmp = save + ".tmp";
    const uint32_t full = 0x2000, half = full / 2;

    uint64_t actual = 1;
    CHECK(!dsi_save_file_ok(save, full));  // no file: nothing to import
    CHECK(write_bytes(save, 0, 0));
    CHECK(!dsi_save_file_ok(save, full, &actual));
    CHECK(actual == 0);  // a zero-length export is not this title's save
    CHECK(write_bytes(save, half, 'h'));
    CHECK(!dsi_save_file_ok(save, full, &actual));
    CHECK(actual == half);  // half of one isn't either
    CHECK(write_bytes(save, full, 'f'));
    CHECK(dsi_save_file_ok(save, full, &actual));
    CHECK(actual == full);
    CHECK(!dsi_save_file_ok(save, full + 1));  // nor is a longer file
    CHECK(!dsi_save_file_ok(save, 0));         // a title with no public save takes none

    // Until the whole save is in the temporary, the old file stays; a failure leaves no partial destination and
    // moves nothing aside.
    CHECK(write_bytes(save, 3, 'o'));  // a file this title never wrote
    const std::string bak = save + ".bak", rej = save + ".rejected";
    CHECK(!dsi_save_export_atomic(save, full, [&](const std::string& t) {
        return write_bytes(t, full, 'n') && false;  // the write failed after writing a whole save
    }));
    CHECK(read_bytes(save) == std::string(3, 'o'));
    CHECK(access(tmp.c_str(), F_OK) != 0);
    CHECK(access(bak.c_str(), F_OK) != 0);
    CHECK(access(rej.c_str(), F_OK) != 0);
    CHECK(!dsi_save_export_atomic(save, full, [&](const std::string& t) { return write_bytes(t, half, 'n'); }));
    CHECK(read_bytes(save) == std::string(3, 'o'));
    CHECK(access(tmp.c_str(), F_OK) != 0);
    CHECK(access(rej.c_str(), F_OK) != 0);
    // A good export replaces it, and a file the title never wrote goes to a name no export rotates: ".bak" is the
    // previous save of this title and the next export overwrites it.
    std::string kept_as;
    CHECK(dsi_save_export_atomic(save, full, [&](const std::string& t) { return write_bytes(t, full, 'n'); }, &kept_as));
    CHECK(read_bytes(save) == std::string(full, 'n'));
    CHECK(kept_as == rej);
    CHECK(read_bytes(rej) == std::string(3, 'o'));
    CHECK(access(bak.c_str(), F_OK) != 0);
    CHECK(access(tmp.c_str(), F_OK) != 0);
    // The next one replaces a save of this title's own length: that one becomes ".bak", and ".rejected" stays.
    CHECK(dsi_save_export_atomic(save, full, [&](const std::string& t) { return write_bytes(t, full, 'm'); }, &kept_as));
    CHECK(read_bytes(save) == std::string(full, 'm'));
    CHECK(kept_as == bak);
    CHECK(read_bytes(bak) == std::string(full, 'n'));
    CHECK(read_bytes(rej) == std::string(3, 'o'));
    bool called = false;
    CHECK(!dsi_save_export_atomic(save, 0, [&](const std::string&) { called = true; return true; }));
    CHECK(!called);
    // a first save has nothing to keep aside
    unlink(save.c_str());
    unlink(bak.c_str());
    unlink(rej.c_str());
    CHECK(dsi_save_export_atomic(save, full, [&](const std::string& t) { return write_bytes(t, full, 'z'); }));
    CHECK(read_bytes(save) == std::string(full, 'z'));
    CHECK(access(bak.c_str(), F_OK) != 0);
    CHECK(access(rej.c_str(), F_OK) != 0);

    unlink(save.c_str());
    rmdir(d.c_str());
}

// The whole lifecycle, more than once (R043): an external save of the wrong length is refused at the setup, the game
// plays on the NAND's own save, and the export at the quit must not destroy the user's file -- not in the first
// session and not in any later one. The first correction kept it for exactly one session, because every successful
// export rotated ".bak" over it, so this runs several import -> play -> quit -> export cycles.
static void test_dsi_save_cycles() {
    char dir_tmpl[] = "/tmp/bananads-save-rt-XXXXXX";
    char* dir = mkdtemp(dir_tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string d = dir;
    const std::string save = d + "/game.public.sav", kept = save + ".rejected";
    const uint32_t title_size = 0x2000;  // the title header's save size
    const size_t other = 0x1000;         // the user's file: of another tool's making, of another length
    const std::string user(other, 'u');  // the user's only copy

    CHECK(write_str(save, user));

    std::string nand(title_size, '\0');  // the NAND's save, as the game found it: blank
    for (int session = 1; session <= 5; session++) {
        // the setup: the external file is not this title's save, so it is not imported and the NAND's save is kept
        uint64_t actual = 0;
        const bool admitted = dsi_save_file_ok(save, title_size, &actual);
        if (admitted) nand = read_bytes(save);
        if (session == 1) {
            CHECK(!admitted);
            CHECK(actual == other);                       // the file was measured, not taken
            CHECK(nand == std::string(title_size, '\0'));  // the NAND's save is as it was
        }
        // the game plays: it writes its own save into the NAND (a different one every session)
        nand.assign(title_size, (char)('a' + session - 1));
        // the export at the quit
        std::string kept_as;
        CHECK(dsi_save_export_atomic(
            save, title_size, [&](const std::string& tmp) { return write_str(tmp, nand); }, &kept_as));
        CHECK(read_bytes(save) == nand);  // the game's save is in place
        CHECK(access((save + ".tmp").c_str(), F_OK) != 0);
        // the user's bytes must still be recoverable in every session, byte for byte
        CHECK(bytes_in_dir(d, user));
        CHECK(read_bytes(kept) == user);
    }

    // A foreign file the setup never even looked at -- older than the NAND's copy, so the import gate is skipped --
    // is still the export's to preserve: nothing may destroy it either.
    const std::string save2 = d + "/other.public.sav";
    const std::string user2(0x800, 'v');
    CHECK(write_str(save2, user2));
    for (int session = 1; session <= 3; session++) {
        const std::string nand2(title_size, (char)('x' + session - 1));
        CHECK(dsi_save_export_atomic(save2, title_size, [&](const std::string& tmp) { return write_str(tmp, nand2); }));
        CHECK(read_bytes(save2) == nand2);
        CHECK(bytes_in_dir(d, user2));
    }
    CHECK(read_bytes(save2 + ".rejected") == user2);

    // A second foreign file, later, must not overwrite the copy already kept.
    const std::string second(other, 'w');
    CHECK(write_str(save, second));
    std::string kept_as;
    CHECK(dsi_save_export_atomic(
        save, title_size, [&](const std::string& tmp) { return write_str(tmp, std::string(title_size, 'q')); },
        &kept_as));
    CHECK(kept_as == save + ".rejected.1");
    CHECK(read_bytes(kept) == user);  // the first copy is untouched
    CHECK(read_bytes(save + ".rejected.1") == second);

    for (const char* n : {"/game.public.sav", "/game.public.sav.bak", "/game.public.sav.rejected",
                          "/game.public.sav.rejected.1", "/other.public.sav", "/other.public.sav.bak",
                          "/other.public.sav.rejected"})
        unlink((d + n).c_str());
    rmdir(d.c_str());
}


// (issue #62: a European game got the USA's codes, which wrote into its code)
static void test_cheat_region() {
    char tmp[] = "/tmp/bananads-cheats-XXXXXX";
    CHECK(mkdtemp(tmp) != nullptr);
    const std::string dir = tmp;
    auto put = [&](const char* name) {
        FILE* f = fopen((dir + "/" + name + ".cht").c_str(), "w");
        CHECK(f != nullptr);
        if (!f) return;
        fputs("cheats = 1\ncheat0_desc = \"Money\"\ncheat0_code = \"02000000+00000001\"\n", f);
        fclose(f);
    };
    auto pick = [&](const char* game, char region) {
        Cheats c;
        c.load(game, region, dir + "/mch", {dir});
        const std::string s = c.source();
        return s.empty() ? s : s.substr(dir.size() + 1);
    };
    put("Game (USA)");
    CHECK(pick("Game (Undub)", 'E') == "Game (USA).cht");
    CHECK(pick("Game (Undub)", 'P') == "");  // (another region's codes: none)
    CHECK(pick("Game (USA)", 'P') == "Game (USA).cht");  // (the ROM's own name is the user's word)
    put("Other (Taiwan)");
    CHECK(pick("Other (Undub)", 'E') == "");  // (a region no DS game code stands for is another region too)
    put("Other (Netherlands)");
    CHECK(pick("Other (Undub)", 'H') == "Other (Netherlands).cht");
    CHECK(pick("Other (Undub)", 'P') == "");
    put("Game (Europe) (En,Fr)");
    CHECK(pick("Game (Undub)", 'P') == "Game (Europe) (En,Fr).cht");
    CHECK(pick("Game (Undub)", 'D') == "Game (Europe) (En,Fr).cht");
    CHECK(pick("Game (Undub)", 'J') == "");
    CHECK(pick("Game (Undub)", 'O') == "Game (USA).cht");
    put("Game (Germany)");
    CHECK(pick("Game (Undub)", 'D') == "Game (Germany).cht");
    put("Game");
    CHECK(pick("Game (Undub)", 'J') == "Game.cht");
    for (const char* n : {"Game (USA)", "Game (Europe) (En,Fr)", "Game (Germany)", "Game", "Other (Taiwan)", "Other (Netherlands)"})
        unlink((dir + "/" + n + ".cht").c_str());
    rmdir((dir + "/mch").c_str());
    CHECK(rmdir(tmp) == 0);
}

int main() {
    test_cheat_region();
    test_sqrt64();
    test_config();
#if defined(JIT_ENABLED) && !defined(BANANADS_JIT)
    test_thumb_literals();
#endif
    test_wifi_names();
    test_dns_frames();
    test_mic();
    test_wfc();
    test_ff_speed();
    test_ff_menu();
    test_ff_menu_language();
    test_cia();
    test_dsi_saves();
    test_dsi_save_cycles();
    if (fails) {
        fprintf(stderr, "%d check(s) failed\n", fails);
        return 1;
    }
    printf("all BananaDS host tests passed\n");
    return 0;
}
