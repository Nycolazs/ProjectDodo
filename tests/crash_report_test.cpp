// Crash reports (runtime/src/crash_report.cpp): what is scrubbed, what the report holds and how big it gets, the daily
// limit, what is decided at start and what sending does with the marker. The sender is a fake: never the network.
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>

#include "crash_report.h"

namespace fs = std::filesystem;
namespace cr = nx::crash_report;

namespace nx {
void log(const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    std::vprintf(fmt, a);
    va_end(a);
    std::printf("\n");
}
}  // namespace nx

static int failures = 0;
#define CHECK(c) ((c) ? void() : void((std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), failures++)))

static std::string read(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}
static void put(const fs::path& p, const std::string& data) { std::ofstream(p, std::ios::binary | std::ios::trunc) << data; }
static bool has(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }
static std::string u8(const fs::path& p) {  // u8string is char8_t from C++20
    auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

static fs::path temp_dir(const char* name) {
    std::random_device rd;
    fs::path d = fs::temp_directory_path() / (std::string("crash_report_test_") + name + "_" + std::to_string(rd()));
    fs::create_directories(d);
    return d;
}

static const char* const kFakeUrl = "https://example.invalid/fake-webhook";

// ---- config ----

static void policy_parsing() {
    CHECK(cr::parse_policy("") == cr::Policy::Ask);
    CHECK(cr::parse_policy("ask") == cr::Policy::Ask);
    CHECK(cr::parse_policy("always") == cr::Policy::Always);
    CHECK(cr::parse_policy(" Always\r") == cr::Policy::Always);
    CHECK(cr::parse_policy("NEVER") == cr::Policy::Never);
    CHECK(cr::parse_policy("yes") == cr::Policy::Ask);  // unknown: asks (the default)
    CHECK(cr::parse_policy("0") == cr::Policy::Ask);
    for (cr::Policy p : {cr::Policy::Ask, cr::Policy::Always, cr::Policy::Never})
        CHECK(cr::parse_policy(cr::policy_name(p)) == p);
    CHECK(std::string(cr::kConfigKey) == "crash.report");
}

// ---- the marker ----

static void marker_round_trip() {
    cr::Marker m;
    m.kind = "fatal", m.signature = "FATAL: host exception: bad\nthing", m.version = "v0.13.0", m.log = "/x/nx.log";
    m.time = 1765000000, m.attempts = 1, m.sending = 0, m.consent = true;
    cr::Marker back;
    CHECK(cr::parse_marker(cr::format_marker(m), back));
    CHECK(back.signature == "FATAL: host exception: bad thing");  // one line
    CHECK(back.kind == "fatal" && back.version == "v0.13.0" && back.log == "/x/nx.log");
    CHECK(back.time == 1765000000 && back.attempts == 1 && back.consent);
    CHECK(!cr::parse_marker("", back));
    CHECK(!cr::parse_marker("time=5\n", back));         // no signature
    CHECK(!cr::parse_marker("signature=CRASH\n", back));  // no time
    // A signature with '=' in it.
    m.signature = "CRASH: a=b";
    CHECK(cr::parse_marker(cr::format_marker(m), back) && back.signature == "CRASH: a=b");
}

static void crash_kinds() {
    CHECK(std::string(cr::crash_kind("CRASH: signal 11 at acnh+1234")) == "crash");
    CHECK(std::string(cr::crash_kind("FATAL: no game folder")) == "fatal");
    CHECK(std::string(cr::crash_kind("nvn/vk: GPU hang (fence wait): stopping")) == "gpu_hang");
    CHECK(cr::crash_kind("nvn/vk: hang: submit -2 drew 3 programs") == nullptr);
    CHECK(cr::crash_kind("CRASHED earlier") == nullptr);
    CHECK(cr::crash_kind("report: CRASH: in the middle") == nullptr);
    CHECK(cr::crash_kind(nullptr) == nullptr);
}

// note_line, as loader.cpp calls it: once armed, the first crash line writes the marker; later ones don't.
static void crash_writes_marker() {
    const fs::path d = temp_dir("note");
    cr::note_line("CRASH: before arming");  // not armed: nothing
    CHECK(!fs::exists(d / cr::kMarkerFile));
    cr::arm(u8(d), u8(d / "nx.log"), "v9.9.9", true);
    cr::note_line("config: 12 settings");
    CHECK(!fs::exists(d / cr::kMarkerFile));
    // As long as log()'s buffer (2048, its end cut by vsnprintf inside an "é"), with a newline in it.
    std::string line = "CRASH: x\nyz ";
    while (line.size() < 2045) line += "\xc3\xa9";
    line += "\xc3";
    CHECK((static_cast<unsigned char>(line.back()) & 0xC0) == 0xC0);  // half a character at the end
    cr::note_line(line.c_str());
    cr::note_line("FATAL: a second one");
    cr::Marker m;
    CHECK(cr::parse_marker(read(d / cr::kMarkerFile), m));
    std::string want = line.substr(0, 2046);
    want[8] = ' ';
    CHECK(m.signature == want);  // whole, but never half a character
    CHECK(cr::valid_utf8(m.signature) == m.signature);
    CHECK(m.kind == "crash" && m.version == "v9.9.9" && m.log == u8(d / "nx.log"));
    CHECK(m.attempts == 0 && m.sending == 0 && !m.consent && m.time > 0);
    // The log has the line as log() wrote it (its newline a space as the log's own lines are split): found.
    std::string logged = line;
    logged[8] = ' ';
    put(d / "nx.log", "a\n" + logged + "\n  host #0 acnh+10\n");
    std::string name;
    const std::string text = cr::read_crash_log(m, name);
    CHECK(name == "nx.log");
    cr::ReportInput in;
    in.marker = m, in.log_name = name, in.log_text = text;
    CHECK(has(cr::build_report(in, {}).text, "Stack:\n  host #0 acnh+10\n"));
    fs::remove_all(d);
}

// ---- privacy ----

static std::string s(const std::string& text, cr::ScrubContext ctx = {}) { return cr::scrub(text, ctx); }

static void scrub_paths() {
    cr::ScrubContext ctx;
    ctx.homes = {"/home/alice", "C:\\Users\\Alice"};
    ctx.users = {"alice"};
    CHECK(s("config: 3 settings from /home/alice/.local/share/ACNHRecomp/Game/config.ini", ctx) ==
          "config: 3 settings from /home/<user>/.local/share/ACNHRecomp/Game/config.ini");
    CHECK(s("C:\\Users\\Alice\\AppData\\Local\\ACNHRecomp", ctx) == "C:\\Users\\<user>\\AppData\\Local\\ACNHRecomp");
    CHECK(s("c:/users/alice/AppData/x", ctx) == "c:/users/<user>/AppData/x");
    // Other users' folders, without knowing their names.
    CHECK(s("/Users/bob/Library/Application Support/x") == "/Users/<user>/Library/Application Support/x");
    CHECK(s("/home/carol/acnh") == "/home/<user>/acnh");
    CHECK(s("/var/home/dave/x") == "/var/home/<user>/x");
    CHECK(s("D:\\Users\\Eve Smith\\Games") == "D:\\Users\\<user>\\Games");  // a Windows name may have spaces
    CHECK(s("from /home/gina (the data)") == "from /home/<user> (the data)");
    CHECK(s("C:\\\\Users\\\\Frank\\\\x") == "C:\\\\Users\\\\<user>\\\\x");  // escaped, as in JSON
    // The name alone.
    CHECK(s("host alice-pc ready, by alice.", ctx) == "host <user>-pc ready, by <user>.");
    CHECK(s("malice and alicex stay", ctx) == "malice and alicex stay");
    CHECK(s("ALICE logged", ctx) == "<user> logged");
    // Removable drives: /media/<user>, /run/media/<user>.
    CHECK(s("game folder /media/zoe/USB/acnh") == "game folder /media/<user>/USB/acnh");
    CHECK(s("game folder /run/media/zoe/USB/acnh") == "game folder /run/media/<user>/USB/acnh");
    CHECK(s("/home/al/x and /media/jo/y") == "/home/<user>/x and /media/<user>/y");  // short names too
    // A short name is not looked for alone (it would hit ordinary words), only as a part of a path.
    cr::ScrubContext short_name;
    short_name.users = {"al"};
    CHECK(s("all al ok", short_name) == "all al ok");
    CHECK(s("from /mnt/al/games and D:\\al\\acnh, /mnt/alx/y", short_name) ==
          "from /mnt/<user>/games and D:\\<user>\\acnh, /mnt/alx/y");
    CHECK(s("C:\\Users\\Al\\AppData", short_name) == "C:\\Users\\<user>\\AppData");
    // A home folder directly under the root (Android's HOME=/data) is no user's.
    cr::ScrubContext root_home;
    root_home.homes = {"/data"};
    CHECK(s("/storage/emulated/0/Android/data/x", root_home) == "/storage/emulated/0/Android/data/x");
    // From the environment: the home folder and the name, whatever they are here.
    cr::ScrubContext env = cr::scrub_context_from_env();
    if (const char* h = std::getenv("HOME"); h && std::string(h).size() > 6) CHECK(!has(s(std::string(h) + "/x", env), h));
}

static void scrub_contacts() {
    CHECK(s("mail john.doe+acnh@example.co.uk.") == "mail <email>.");
    CHECK(s("a@b.io and x@y.com") == "<email> and <email>");
    CHECK(s("at x@0x1234 and lr@main+0x10") == "at x@0x1234 and lr@main+0x10");  // no domain
    CHECK(s("SW-1234-5678-9012") == "<friend-code>");
    CHECK(s("friend sw-1234-5678-9012, ok") == "friend <friend-code>, ok");
    CHECK(s("code 1234-5678-9012!") == "code <friend-code>!");
    CHECK(s("12345-5678-9012") == "12345-5678-9012");
}

static void scrub_addresses() {
    CHECK(s("ldn: from 192.168.1.20:5000") == "ldn: from <ip>:5000");
    CHECK(s("dns 8.8.8.8, gw 10.0.0.1") == "dns <ip>, gw <ip>");
    CHECK(s("loopback 127.0.0.1 any 0.0.0.0") == "loopback 127.0.0.1 any 0.0.0.0");
    CHECK(s("driver 31.0.15.5222") == "driver 31.0.15.5222");  // no octet over 255
    CHECK(s("version 1.2.3.4.5") == "version 1.2.3.4.5");
    CHECK(s("v1.2.3.4") == "v1.2.3.4");
    CHECK(s("999.1.1.1") == "999.1.1.1");
    CHECK(s("addr fe80::1c2b:3a4d%2") == "addr <ip>%2");
    CHECK(s("[2804:14c:5b82:8f00:1234:5678:9abc:def0]:443") == "[<ip>]:443");
    CHECK(s("mac aa:bb:cc:dd:ee:ff") == "mac <ip>");
    CHECK(s("at nx::plat::run and std::deque") == "at nx::plat::run and std::deque");
    CHECK(s("12:34:56 ok") == "12:34:56 ok");
    CHECK(s("loopback ::1") == "loopback ::1");
}

static void scrub_codes() {
    CHECK(s("online: Dodo Code 4XK2P") == "online: Dodo Code <dodo>");
    CHECK(s("dodo code is rqgfl, ok") == "dodo code is <dodo>, ok");  // on a Dodo Code's line: any five
    CHECK(s("Dodo Code 4XK2P by bob@mail.com from 10.1.1.1") == "Dodo Code <dodo> by <email> from <ip>");
    CHECK(s("join JH7QW now") == "join <dodo> now");                 // letters and digits: anywhere
    CHECK(s("FATAL: CRASH in GPU hang") == "FATAL: CRASH in GPU hang");
    CHECK(s("Project Dodo crash report") == "Project Dodo crash report");
    CHECK(s("format R8G8B8A8 BC7_U a1b2c") == "format R8G8B8A8 BC7_U a1b2c");
}

static void scrub_names() {
    CHECK(s("discord: rich presence on\nkept\n") == "kept\n");
    CHECK(s("x\nDiscord Rich Presence: Playing on Pallet\ny") == "x\ny");
    CHECK(s("users: 0123abcd Alice\naccount: preselected user Alice\nkept") == "kept");
    CHECK(s("ldn: address test: island \"Pallet\" answered from 10.0.0.2 in 5 ms") ==
          "ldn: address test: island \"<island>\" answered from <ip> in 5 ms");
    CHECK(s("rustendo: signed in as Nook123") == "rustendo: signed in as <user>");
    CHECK(s("olsc: Island Backup saved as Pallet 2026-12-01") == "olsc: Island Backup saved as <backup>");
    CHECK(s("save_profiles: activated profile Pallet") == "save_profiles: activated profile <profile>");
    CHECK(s("save_profiles: the save in play is profile Pallet's") == "save_profiles: the save in play is profile <profile>'s");
    CHECK(s("save_profiles: it has its own profile, Pallet") == "save_profiles: it has its own profile, <profile>");
    CHECK(s("ldn:   user config 4142434445") == "");
    CHECK(s("game: the player name is X\nok") == "ok");
    CHECK(s("line\r\nnext\r\n") == "line\r\nnext\r\n");
}

// Every line of runtime/src that prints a name, with its format string as it is there (grep 'log(' for nickname,
// island, backup, user, profile, account): the name never comes out, whatever it is.
static std::string fmt(const char* f, ...) {
    char b[2048];
    va_list a;
    va_start(a, f);
    std::vsnprintf(b, sizeof b, f, a);
    va_end(a);
    return b;
}

static void scrub_runtime_lines() {
    const char* const nick = "Zelphine";
    const char* const backup = "Zorbaville 1a2b3c4d/2026-12-01 10-20-30";  // saves.cpp: "<island> <hash>/<file>"
    const char* const island = "Zorbaville";
    const char* const lines[][2] = {
        // users.cpp, svc_account.cpp, svc_am.cpp: the players' nicknames
        {"users: %s %s", nullptr},
        {"users: created user %s %s", nullptr},
        {"account: preselected user %s", nick},
        {"am: playerSelect UserCreator -> %s", nick},
        {"am: playerSelect UserSelector -> %s", nick},
        // saves.cpp: the backups, in their island's folder
        {"saves: backup %s", backup},
        {"saves: cannot move the backup %s into its island folder", backup},
        // hle_olsc.cpp: the Island Backups
        {"olsc: Island Backup saved as %s", backup},
        {"olsc: restored the Island Backup %s", backup},
        {"olsc: Island Backup %s stored on Rustendo (%zu KB)", backup},
        // ldn_lan.cpp: the island in a LAN session
        {"ldn: address test: island \"%s\" answered from %s in %lld ms", island},
        // rustendo_client.cpp: the account's name
        {"rustendo: signed in as %s", nick},
    };
    for (const auto& l : lines) {
        std::string line;
        const std::string f = l[0];
        if (!l[1]) line = fmt(l[0], "0123456789abcdef0123456789abcdef", nick);
        else if (has(f, "%zu")) line = fmt(l[0], l[1], size_t(42));
        else if (has(f, "%lld")) line = fmt(l[0], l[1], "10.0.0.2", 5ll);
        else line = fmt(l[0], l[1]);
        const std::string out = s(line + "\n");
        CHECK(!has(out, "Zelphine") && !has(out, "Zorbaville") && !has(out, "1a2b3c4d"));
        if (has(out, "Zelphine") || has(out, "Zorbaville")) std::printf("  leaked: %s", out.c_str());
    }
    // With an error after the name.
    CHECK(s(fmt("olsc: cannot restore the Island Backup %s: %s", backup, "no such file")) ==
          "olsc: cannot restore the Island Backup <backup>: no such file");
    CHECK(s(fmt("olsc: cannot zip the Island Backup %s for Rustendo: %s", backup, "disk full")) ==
          "olsc: cannot zip the Island Backup <backup> for Rustendo: disk full");
    CHECK(s(fmt("olsc: Island Backup %s stored on Rustendo (%zu KB)", backup, size_t(42))) ==
          "olsc: Island Backup <backup> stored on Rustendo (42 KB)");
    CHECK(s(fmt("saves: cannot move the backup %s into its island folder", ("/x/" + std::string(backup)).c_str())) ==
          "saves: cannot move the backup <backup> into its island folder");
    CHECK(s(fmt("am: playerSelect UserSelector -> %s", nick)) == "am: playerSelect UserSelector -> <player>");
    CHECK(s(fmt("am: playerSelect UserCreator -> %s", "no room (8 users)")) ==
          "am: playerSelect UserCreator -> <player>");
    // The same lines with no name in them stay as they are.
    for (const char* kept : {"olsc: Island Backup not stored on Rustendo (timeout): retried at the next boot",
                             "olsc: cannot restore the Island Backup from Rustendo: 404",
                             "olsc: restored the Island Backup from Rustendo",
                             "olsc: cannot back up the island: disk full"})
        CHECK(s(kept) == kept);
    // Paths the player picked anywhere (saves.cpp, ui/amiibo_importer.cpp): the file's extension alone.
    CHECK(s(fmt("saves: imported %s", "C:\\Users\\x\\OneDrive - Contoso Ltd\\ACNH\\Zorbaville save.zip")) ==
          "saves: imported <path>.zip");
    CHECK(s(fmt("saves: imported %s", "/mnt/Zelphine's disk/saves/main")) == "saves: imported <path>");
    CHECK(s(fmt("saves: exported to %s", "D:\\Backups Contoso\\Zorbaville 2026-12-01.zip")) ==
          "saves: exported to <path>.zip");
    CHECK(s(fmt("amiibo: picked %s", "/Volumes/Zelphine/amiibo/Raymond.bin")) == "amiibo: picked <path>.bin");
    CHECK(s(fmt("amiibo: picked %s", "content://com.android.providers/document/primary%3AZelphine")) ==
          "amiibo: picked <path>");
    CHECK(s(fmt("saves: imported %s", "/mnt/x/Ana.Smith")) == "saves: imported <path>");  // a folder, not an extension
    CHECK(s(fmt("amiibo: picked %s", "C:\\Users\\x\\Raymond.NFC")) == "amiibo: picked <path>.nfc");
    CHECK(s("saves: import failed: not a save") == "saves: import failed: not a save");

    // games/acnh/online.cpp: the Dodo Code, quoted.
    CHECK(s(fmt("online: %s, gate %d, %d of %d players, code '%s'", "hosting", 1, 2, 8, "HQ4XW")) ==
          "online: hosting, gate 1, 2 of 8 players, code '<dodo>'");
    CHECK(s(fmt("online: %s, gate %d, %d of %d players, code '%s'", "home", 0, 1, 8, "")) ==
          "online: home, gate 0, 1 of 8 players, code ''");
}

// The names this game folder knows, wherever a line prints them (one no rule above knows of).
static void scrub_known_names() {
    const fs::path d = temp_dir("names");
    put(d / "users.txt", "0123456789abcdef0123456789abcdef Zelphine\n"
                         "fedcba9876543210fedcba9876543210 Bo\n"
                         "00000000000000000000000000000001 Player\n");
    fs::create_directories(d / "user" / "backups" / "Zorbaville 1a2b3c4d" / "2026-12-01 10-20-30");
    fs::create_directories(d / "user" / "backups" / "Pallet Town 99887766");
    fs::create_directories(d / "user" / "backups" / "con_ 0badf00d");  // a reserved name, made safe
    fs::create_directories(d / "user" / "backups" / "Unnamed island 00000000");
    fs::create_directories(d / "user" / "device_save");
    fs::create_directories(d / "user" / "backups" / "save-link-fix" / "Quuxholm 2026-12-01 10-20-30 (2)");
    fs::create_directories(d / "user" / "profiles" / "island-2" / "device_save");
    // An island with a '?' in its name and no backup: its folder name (save_unlink.cpp) is "Why_Not".
    put(d / "user" / "profiles" / "island-2" / "device_save" / "landname.dat", std::string("W\0h\0y\0?\0N\0o\0t\0", 14));
    // landname.dat: UTF-16LE, "Café" (the save in play may have no backup yet).
    put(d / "user" / "device_save" / "landname.dat", std::string("C\0a\0f\0\xe9\0\0\0", 10));
    put(d / "rustendo_network_account.json", "{\"access_token\":\"x\",\"username\":\"nook_fan42\",\"friend_code\":\"1\"}");
    cr::ScrubContext ctx;
    cr::collect_names(u8(d), ctx);
    auto known = [&](const std::string& n, const std::string& with) {
        for (const auto& [name, w] : ctx.names)
            if (name == n && w == with) return true;
        return false;
    };
    CHECK(known("Zelphine", "<player>") && known("Bo", "<player>"));
    CHECK(known("Zorbaville", "<island>") && known("Pallet Town", "<island>") && known("con", "<island>"));
    CHECK(known("Caf\xc3\xa9", "<island>") && known("nook_fan42", "<user>"));
    CHECK(!known("Player", "<player>") && !known("Unnamed island", "<island>"));  // the defaults: no one's
    CHECK(s("game: welcome back to Zorbaville, ZELPHINE!", ctx) == "game: welcome back to <island>, <player>!");
    CHECK(s("x: Pallet Town and Pallet, Caf\xc3\xa9 Bo", ctx) == "x: <island> and Pallet, <island> <player>");
    CHECK(s("friend nook_fan42 joined", ctx) == "friend <user> joined");
    CHECK(s(fmt("save_unlink: unaltered save kept in %s", "/g/user/backups/save-link-fix/Why_Not 2026-12-01 10-20-30"),
            ctx) == "save_unlink: unaltered save kept in /g/user/backups/save-link-fix/<island> 2026-12-01 10-20-30");
    CHECK(s("island Why?Not and Quuxholm", ctx) == "island <island> and <island>");
    CHECK(s("backups/save-link-fix/", ctx) == "backups/save-link-fix/");
    CHECK(s("Bob booked a boat", ctx) == "Bob booked a boat");  // a short name only as a word
    CHECK(s("input: player 1: Xbox pad", ctx) == "input: player 1: Xbox pad");
    // check() collects them itself.
    put(d / "nx.log", "game: welcome to Zorbaville\nCRASH: signal 11 at acnh+10\n");
    cr::Marker m;
    m.kind = "crash", m.signature = "CRASH: signal 11 at acnh+10", m.log = u8(d / "nx.log"), m.time = 1765000000;
    put(d / cr::kMarkerFile, cr::format_marker(m));
    const cr::Pending p = cr::check(u8(d), cr::Policy::Ask, true, 1765000060);
    CHECK(p.action == cr::Action::Ask && has(p.report.text, "welcome to <island>") && !has(p.report.text, "Zorbaville"));
    fs::remove_all(d);
}

static void scrub_blobs() {
    const std::string dump(128, 'a');
    CHECK(s("ldn: CreateNetwork network config " + dump) == "ldn: CreateNetwork network config <hex 64 bytes>");
    const std::string sha = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08";
    CHECK(s("pak " + sha) == "pak " + sha);  // a hash stays
    CHECK(s("auth eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9xyzQ7 done") == "auth <token> done");
    const std::string sym = "_ZN2nx3nvn12CommandQueue6SubmitEPNS0_13CommandBufferEj+0x24";
    CHECK(s("  host #0 " + sym) == "  host #0 " + sym);
}

// ---- the report ----

static std::string log_lines(int n, int width, const std::string& crash_line) {
    std::string t = "nvn/vk: GPU 0: AMD Radeon RX 6600 (discrete, Vulkan 1.3, driver 00800000)\n"
                    "nvn/vk: using GPU 0, AMD Radeon RX 6600 (NX_GPU=discrete|integrated|<index>|<name part>)\n"
                    "nvn/vk: driver radv, Mesa 24.0.5\n"
                    "rustendo: signed in as SecretName\n";
    for (int k = 0; k < n; k++) t += "frame " + std::to_string(k) + " " + std::string(size_t(width), 'x') + "\n";
    t += crash_line + "\n";
    t += "  guest lr main+0x1234  sp 7fff0000\n";
    t += "  host #0 acnh+0x55 at /home/alice/acnh\n";
    return t;
}

static cr::ReportInput input(const std::string& log) {
    cr::ReportInput in;
    in.marker.kind = "crash";
    in.marker.signature = "CRASH: signal 11 at /home/alice/acnh+1f00 (?), data address 0";
    in.marker.version = "v0.13.0";
    in.marker.time = 1765000000;
    in.system = {"Linux", "Ubuntu 24.04, Linux 6.8.0 x86_64", "AMD Ryzen 5 5600, 12 threads"};
    in.config_ini = "# settings\n[game]\nlanguage = en-US\n[video]\nmode = docked\nupscaler = fsr\n[online]\n"
                    "rustendo.server = 203.0.113.5\n";
    in.log_name = "nx.log";
    in.log_text = log;
    return in;
}

static void report_contents() {
    cr::ScrubContext ctx;
    ctx.homes = {"/home/alice"};
    ctx.users = {"alice"};
    const cr::ReportInput in = input(log_lines(600, 20, "CRASH: signal 11 at /home/alice/acnh+1f00 (?), data address 0"));
    const cr::Report r = cr::build_report(in, ctx);
    CHECK(has(r.text, "Version: v0.13.0\n"));
    CHECK(has(r.text, "Platform: Linux\n"));
    CHECK(has(r.text, "CPU: AMD Ryzen 5 5600, 12 threads\n"));
    CHECK(has(r.text, "GPU: AMD Radeon RX 6600\n"));
    CHECK(has(r.text, "Driver: radv, Mesa 24.0.5\n"));
    CHECK(has(r.text, "When: 2025-12-06 05:46:40 UTC\n"));
    CHECK(has(r.text, "[video]\nvideo.mode = docked\nvideo.upscaler = fsr\n"));
    CHECK(!has(r.text, "language = en-US") && !has(r.text, "rustendo.server") && !has(r.text, "203.0.113.5"));
    CHECK(has(r.text, "Signature:\nCRASH: signal 11 at /home/<user>/acnh+1f00 (?), data address 0\n"));
    CHECK(has(r.text, "Stack:\n  guest lr main+0x1234  sp 7fff0000\n  host #0 acnh+0x55 at /home/<user>/acnh\n"));
    CHECK(!has(r.text, "alice") && !has(r.text, "SecretName"));
    // The last 400 lines of the log: the first frames are not there, the last ones are.
    CHECK(!has(r.text, "frame 0 ") && !has(r.text, "frame 202 ") && has(r.text, "frame 203 ") && has(r.text, "frame 599 "));
    CHECK(has(r.text, "Log: lines 208-607 of nx.log\n"));
    // The embed: short, scrubbed, never mentions anyone.
    CHECK(r.summary.size() <= cr::kMaxEmbedChars);
    CHECK(has(r.summary, "Version: v0.13.0") && has(r.summary, "GPU: AMD Radeon RX 6600") && has(r.summary, "<user>"));
    CHECK(has(r.payload_json, "\"allowed_mentions\":{\"parse\":[]}"));
    CHECK(has(r.payload_json, "\"filename\":\"crash-report.txt\""));
    CHECK(!has(r.payload_json, "alice"));
    CHECK(has(r.payload_json, "\\n"));  // newlines escaped in the JSON
}

static void report_size_cap() {
    // 400 lines of 4 KB: more than the limit. The oldest lines go, the crash stays, under kMaxReportBytes.
    const cr::ReportInput in = input(log_lines(2000, 4000, "CRASH: signal 11 at /home/alice/acnh+1f00 (?), data address 0"));
    const cr::Report r = cr::build_report(in, {});
    CHECK(r.text.size() <= cr::kMaxReportBytes);
    CHECK(r.text.size() > cr::kMaxReportBytes - 8000);
    CHECK(has(r.text, "Signature:\n"));
    CHECK(has(r.text, "  host #0 acnh+0x55"));
    CHECK(r.text.compare(r.text.size() - 1, 1, "\n") == 0);  // whole lines
    // A signature long enough to fill the embed: cut there.
    cr::ReportInput big = input("x\n");
    big.marker.signature = "FATAL: " + std::string(5000, 'z');
    CHECK(cr::build_report(big, {}).summary.size() <= cr::kMaxEmbedChars);
    // The crash far from the end (the log went on): some lines before and after it.
    std::string far = log_lines(100, 10, "CRASH: signal 11 at /home/alice/acnh+1f00 (?), data address 0");
    for (int k = 0; k < 1000; k++) far += "after " + std::to_string(k) + "\n";
    const cr::Report r2 = cr::build_report(input(far), {});
    CHECK(has(r2.text, "frame 50 ") && has(r2.text, "CRASH: signal 11") && has(r2.text, "after 10\n"));
    // No log found.
    cr::ReportInput none = input("");
    none.log_name.clear();
    const cr::Report r3 = cr::build_report(none, {});
    CHECK(has(r3.text, "(the log with the crash was not found)") && has(r3.text, "GPU: unknown"));
}

static void utf8_cuts() {
    CHECK(cr::utf8_cut("abc", 5) == "abc");
    CHECK(cr::utf8_cut("abc", 2) == "ab");
    CHECK(cr::utf8_cut("a\xc3\xa9", 2) == "a");  // never half of é
    CHECK(cr::utf8_cut("a\xe2\x82\xac" "b", 3) == "a");
    CHECK(cr::utf8_cut("a\xe2\x82\xac" "b", 4) == "a\xe2\x82\xac");
}

// Enough of a JSON parser to tell valid from not (RFC 8259), strings in valid UTF-8.
struct Json {
    const std::string& t;
    size_t i = 0;
    void ws() {
        while (i < t.size() && std::strchr(" \t\r\n", t[i])) i++;
    }
    bool lit(const char* w) {
        const size_t n = std::strlen(w);
        if (t.compare(i, n, w) != 0) return false;
        return i += n, true;
    }
    bool str() {
        if (i >= t.size() || t[i] != '"') return false;
        const size_t start = ++i;
        while (i < t.size() && t[i] != '"') {
            const unsigned char c = static_cast<unsigned char>(t[i]);
            if (c < 0x20) return false;
            if (c == '\\') {
                if (++i >= t.size() || !std::strchr("\"\\/bfnrtu", t[i])) return false;
                if (t[i] == 'u')
                    for (int k = 0; k < 4; k++)
                        if (++i >= t.size() || !std::isxdigit(static_cast<unsigned char>(t[i]))) return false;
            }
            i++;
        }
        if (i >= t.size()) return false;
        const std::string body = t.substr(start, i - start);
        i++;
        return cr::valid_utf8(body) == body;
    }
    bool num() {
        const size_t s0 = i;
        if (i < t.size() && t[i] == '-') i++;
        while (i < t.size() && (std::isdigit(static_cast<unsigned char>(t[i])) || std::strchr(".eE+-", t[i]))) i++;
        return i > s0;
    }
    bool value() {
        ws();
        if (i >= t.size()) return false;
        bool ok;
        if (t[i] == '{') {
            i++, ws();
            ok = true;
            if (t[i] == '}') i++;
            else {
                for (;;) {
                    ws();
                    if (!str()) return false;
                    ws();
                    if (!lit(":") || !value()) return false;
                    ws();
                    if (lit(",")) continue;
                    if (!lit("}")) return false;
                    break;
                }
            }
        } else if (t[i] == '[') {
            i++, ws();
            ok = true;
            if (t[i] == ']') i++;
            else {
                for (;;) {
                    if (!value()) return false;
                    ws();
                    if (lit(",")) continue;
                    if (!lit("]")) return false;
                    break;
                }
            }
        } else if (t[i] == '"') ok = str();
        else ok = lit("true") || lit("false") || lit("null") || num();
        ws();
        return ok;
    }
    static bool valid(const std::string& t) {
        Json j{t};
        return j.value() && j.i == t.size();
    }
};

static void json_always_valid() {
    CHECK(Json::valid("{\"a\":[1,\"x\\n\"],\"b\":{}}") && !Json::valid("{\"a\":\"\n\"}") && !Json::valid("{\"a\":\"\xff\"}"));
    // A summary cut at kMaxEmbedChars inside every width of character; quotes, backslashes, control and invalid
    // bytes around it.
    for (const char* ch : {"\xc3\xa9", "\xe2\x82\xac", "\xf0\x9f\xa6\xa4", "\"", "\\", "\x01", "\xff", "\xc3"}) {
        for (size_t pad = 0; pad < 4; pad++) {
            cr::ReportInput in = input("x\n");
            in.marker.signature = "FATAL: " + std::string(1500 - 60 - pad, 'q');
            for (int k = 0; k < 200; k++) in.marker.signature += ch;
            in.system.platform = std::string("Linux \"x\" ") + ch;
            const cr::Report r = cr::build_report(in, {});
            CHECK(r.summary.size() <= cr::kMaxEmbedChars);
            CHECK(cr::valid_utf8(r.summary) == r.summary && cr::valid_utf8(r.text) == r.text);
            CHECK(Json::valid(r.payload_json));
        }
    }
    CHECK(cr::valid_utf8("a\xff\xc3\xa9\xc3") == "a?\xc3\xa9?");
    CHECK(cr::valid_utf8("\xed\xa0\x80") == "???");  // a surrogate
    CHECK(cr::valid_utf8("\xf0\x9f\xa6\xa4") == "\xf0\x9f\xa6\xa4");
}

static void video_section() {
    CHECK(cr::video_settings("[video]\nmode = handheld\n[audio]\nvolume = 3\n") == "video.mode = handheld\n");
    CHECK(cr::video_settings("video.fsr = 1\n") == "video.fsr = 1\n");
    CHECK(cr::video_settings("[Video]\r\n hdr = off \r\n") == "video.hdr = off\n");
    CHECK(cr::video_settings("") == "");
}

static void picks_the_log() {
    const fs::path d = temp_dir("logs");
    cr::Marker m;
    m.signature = "CRASH: signal 11 at x";
    m.log = u8(d / "nx.log");
    std::string name;
    CHECK(cr::read_crash_log(m, name).empty() && name.empty());
    // The game started again: the crash is in nx.log.prev.
    put(d / "nx.log", "config: 1 settings\n");
    put(d / "nx.log.prev", "a\nCRASH: signal 11 at x\n  host #0\n");
    CHECK(has(cr::read_crash_log(m, name), "  host #0") && name == "nx.log.prev");
    // Not started again (the launcher asks first): nx.log itself.
    put(d / "nx.log", "b\nCRASH: signal 11 at x\n");
    CHECK(has(cr::read_crash_log(m, name), "b\n") && name == "nx.log");
    // A line that only starts like it is not it.
    put(d / "nx.log", "CRASH: signal 11 at xyz\n");
    put(d / "nx.log.prev", "CRASH: signal 11 at xy\n");
    CHECK(cr::read_crash_log(m, name).empty());
    fs::remove_all(d);
}

// ---- limits and decisions ----

static void daily_limit() {
    const int64_t now = 1765000000;
    CHECK(cr::parse_sent("1\n2\n\nx\n-5\n3 \n") == std::vector<int64_t>({1, 2, 3}));
    std::vector<int64_t> t;
    for (int k = 0; k < 5; k++) t.push_back(now - 3600 * k);
    CHECK(cr::sent_in_last_day(t, now) == 5);
    CHECK(cr::sent_in_last_day(t, now + 24 * 3600) == 0);
    CHECK(cr::sent_in_last_day({now - 24 * 3600 + 1, now - 24 * 3600}, now) == 1);
    CHECK(cr::sent_in_last_day({now + 3600}, now) == 0);  // from a clock that was ahead
}

static void decisions() {
    using cr::Action;
    using cr::Policy;
    CHECK(cr::decide(false, Policy::Always, true, true, false, false, 0) == Action::None);  // no address: inert
    CHECK(cr::decide(true, Policy::Ask, false, false, false, false, 0) == Action::None);    // no crash
    CHECK(cr::decide(true, Policy::Ask, true, false, true, false, 0) == Action::None);      // being sent elsewhere
    CHECK(cr::decide(true, Policy::Ask, true, false, false, false, 0) == Action::Ask);
    CHECK(cr::decide(true, Policy::Always, true, false, false, false, 0) == Action::Send);
    CHECK(cr::decide(true, Policy::Ask, true, true, false, false, 0) == Action::Send);  // a retry the player agreed to
    CHECK(cr::decide(true, Policy::Always, true, true, false, true, 0) == Action::Drop);  // it may have arrived
    CHECK(cr::decide(true, Policy::Never, true, true, false, false, 0) == Action::Drop);
    CHECK(cr::decide(true, Policy::Always, true, false, false, false, cr::kMaxPerDay) == Action::Drop);
    CHECK(cr::decide(true, Policy::Ask, true, false, false, false, cr::kMaxPerDay - 1) == Action::Ask);
}

// ---- the flow, with a fake sender ----

struct FakeSender {
    int status = 204;
    int calls = 0;
    std::string url, type, body;
    cr::Sender fn() {
        return [this](const std::string& u, const std::string& t, const std::string& b) {
            calls++, url = u, type = t, body = b;
            cr::SendResult r;
            r.status = status;
            return r;
        };
    }
};

static fs::path crashed_folder(const char* name, int64_t when) {
    const fs::path d = temp_dir(name);
    put(d / "nx.log", "nvn/vk: using GPU 0, Test GPU (NX_GPU=x)\nCRASH: signal 11 at acnh+10\n  host #0 acnh+10\n");
    put(d / "config.ini", "[video]\nmode = docked\n");
    cr::Marker m;
    m.kind = "crash", m.signature = "CRASH: signal 11 at acnh+10", m.version = "v1", m.log = u8(d / "nx.log");
    m.time = when;
    put(d / cr::kMarkerFile, cr::format_marker(m));
    return d;
}

static cr::Marker marker_in(const fs::path& d) {
    cr::Marker m;
    cr::parse_marker(read(d / cr::kMarkerFile), m);
    return m;
}

static void flow_ask_and_send() {
    const int64_t now = 1765000000;
    const fs::path d = crashed_folder("send", now - 60);
    CHECK(cr::check(u8(d), cr::Policy::Ask, false, now).action == cr::Action::None);  // inert without an address
    CHECK(fs::exists(d / cr::kMarkerFile));
    const cr::Pending p = cr::check(u8(d), cr::Policy::Ask, true, now);
    CHECK(p.action == cr::Action::Ask);
    CHECK(has(p.report.text, "GPU: Test GPU") && has(p.report.text, "  host #0 acnh+10"));
    FakeSender f;
    CHECK(cr::send(u8(d), p, kFakeUrl, f.fn(), now));
    CHECK(f.calls == 1 && f.url == kFakeUrl);
    CHECK(f.type.rfind("multipart/form-data; boundary=", 0) == 0);
    const std::string boundary = f.type.substr(std::string("multipart/form-data; boundary=").size());
    CHECK(f.body.rfind("--" + boundary + "\r\n", 0) == 0);
    CHECK(has(f.body, "Content-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n{"));
    CHECK(has(f.body, "name=\"files[0]\"; filename=\"crash-report.txt\"\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n"));
    CHECK(has(f.body, p.report.text));
    CHECK(f.body.size() >= 8 && f.body.compare(f.body.size() - boundary.size() - 6, std::string::npos, "--" + boundary + "--\r\n") == 0);
    CHECK(!fs::exists(d / cr::kMarkerFile));  // one report per crash
    CHECK(cr::parse_sent(read(d / cr::kSentFile)) == std::vector<int64_t>({now}));
    CHECK(cr::check(u8(d), cr::Policy::Ask, true, now).action == cr::Action::None);
    // Sent once: a second send of the same pending report does nothing.
    CHECK(!cr::send(u8(d), p, kFakeUrl, f.fn(), now) && f.calls == 1);
    fs::remove_all(d);
}

static void flow_dont_send() {
    const int64_t now = 1765000000;
    const fs::path d = crashed_folder("dismiss", now - 60);
    const cr::Pending p = cr::check(u8(d), cr::Policy::Ask, true, now);
    CHECK(p.action == cr::Action::Ask);
    cr::dismiss(u8(d), p.marker);
    CHECK(!fs::exists(d / cr::kMarkerFile));
    CHECK(!fs::exists(d / cr::kSentFile));
    // Another crash's marker written since is not removed by an older answer.
    const fs::path e = crashed_folder("dismiss2", now - 60);
    const cr::Pending old = cr::check(u8(e), cr::Policy::Ask, true, now);
    cr::Marker newer = old.marker;
    newer.time = now, newer.signature = "FATAL: newer";
    put(e / cr::kMarkerFile, cr::format_marker(newer));
    cr::dismiss(u8(e), old.marker);
    CHECK(fs::exists(e / cr::kMarkerFile) && marker_in(e).signature == "FATAL: newer");
    fs::remove_all(d), fs::remove_all(e);
}

static void flow_never_and_always() {
    const int64_t now = 1765000000;
    const fs::path d = crashed_folder("never", now - 60);
    CHECK(cr::check(u8(d), cr::Policy::Never, true, now).action == cr::Action::Drop);
    CHECK(!fs::exists(d / cr::kMarkerFile));
    const fs::path a = crashed_folder("always", now - 60);
    const cr::Pending p = cr::check(u8(a), cr::Policy::Always, true, now);
    CHECK(p.action == cr::Action::Send && !p.report.text.empty());
    fs::remove_all(d), fs::remove_all(a);
}

// The report's text in a multipart body (between the file part's header and the closing boundary).
static std::string read_text_of(const std::string& body) {
    const std::string mark = "Content-Type: text/plain; charset=utf-8\r\n\r\n";
    const size_t a = body.find(mark);
    if (a == std::string::npos) return "\x01never";
    const size_t b = body.rfind("\r\n--");
    return body.substr(a + mark.size(), b - a - mark.size());
}

static void flow_retry_once() {
    const int64_t now = 1765000000;
    const fs::path d = crashed_folder("retry", now - 60);
    FakeSender f;
    f.status = 0;  // no answer
    cr::Pending p = cr::check(u8(d), cr::Policy::Ask, true, now);
    CHECK(!cr::send(u8(d), p, kFakeUrl, f.fn(), now));
    CHECK(fs::exists(d / cr::kMarkerFile));
    cr::Marker m = marker_in(d);
    CHECK(m.attempts == 1 && m.sending == 0 && m.consent);
    // What the player saw, stored beside the marker.
    CHECK(read(d / cr::kTextFile) == p.report.text && read(d / cr::kPayloadFile) == p.report.payload_json);
    const std::string first_body = f.body;
    // The logs rotated since (two starts): the retry still sends the same report, not one built again.
    put(d / "nx.log", "another session\n");
    fs::remove(d / "nx.log.prev");
    p = cr::check(u8(d), cr::Policy::Ask, true, now + 100);  // no question again, the player said Send
    CHECK(p.action == cr::Action::Send);
    CHECK(has(p.report.text, "  host #0 acnh+10") && !has(p.report.text, "another session"));
    f.status = 500;
    CHECK(!cr::send(u8(d), p, kFakeUrl, f.fn(), now + 100));
    CHECK(f.calls == 2 && has(f.body, read_text_of(first_body)));
    CHECK(!fs::exists(d / cr::kMarkerFile));  // dropped after the second try, and its report with it
    CHECK(!fs::exists(d / cr::kTextFile) && !fs::exists(d / cr::kPayloadFile));
    CHECK(!fs::exists(d / cr::kSentFile));
    // The stored report gone (removed by hand): not sent, never built again.
    const fs::path e = crashed_folder("retry2", now - 60);
    FakeSender g;
    g.status = 0;
    cr::Pending q = cr::check(u8(e), cr::Policy::Ask, true, now);
    CHECK(!cr::send(u8(e), q, kFakeUrl, g.fn(), now));
    fs::remove(e / cr::kTextFile);
    CHECK(cr::check(u8(e), cr::Policy::Ask, true, now + 100).action == cr::Action::Drop);
    CHECK(!fs::exists(e / cr::kMarkerFile) && !fs::exists(e / cr::kPayloadFile));
    fs::remove_all(d), fs::remove_all(e);
}

static void flow_in_progress() {
    const int64_t now = 1765000000;
    const fs::path d = crashed_folder("progress", now - 60);
    cr::Marker m = marker_in(d);
    m.sending = now - 10, m.attempts = 1;
    put(d / cr::kMarkerFile, cr::format_marker(m));
    CHECK(cr::check(u8(d), cr::Policy::Always, true, now).action == cr::Action::None);  // the launcher sends it
    // Claimed long ago and never finished (the program was closed during it): it may have arrived, so it is dropped,
    // never sent twice.
    put(d / cr::kTextFile, "stored");
    put(d / cr::kPayloadFile, "{}");
    CHECK(cr::check(u8(d), cr::Policy::Always, true, now + cr::kSendingStale + 1).action == cr::Action::Drop);
    CHECK(!fs::exists(d / cr::kMarkerFile) && !fs::exists(d / cr::kTextFile) && !fs::exists(d / cr::kPayloadFile));
    // A send that the player agreed to, cut short by the game's end: the same.
    const fs::path e = crashed_folder("progress2", now - 60);
    const cr::Pending p = cr::check(u8(e), cr::Policy::Ask, true, now);
    cr::Sender never_returns = [&](const std::string&, const std::string&, const std::string&) {
        // The process ends here: what is on disk is what the next start sees.
        const cr::Marker during = marker_in(e);
        CHECK(during.consent && during.sending == now && fs::exists(e / cr::kTextFile));
        put(e / "snapshot", read(e / cr::kMarkerFile));
        return cr::SendResult{204, {}};
    };
    cr::send(u8(e), p, kFakeUrl, never_returns, now);
    put(e / cr::kMarkerFile, read(e / "snapshot"));  // as if the send never came back
    CHECK(cr::check(u8(e), cr::Policy::Always, true, now + 10).action == cr::Action::None);  // maybe still going
    CHECK(cr::check(u8(e), cr::Policy::Always, true, now + cr::kSendingStale).action == cr::Action::Drop);
    CHECK(!fs::exists(e / cr::kMarkerFile));
    fs::remove_all(d), fs::remove_all(e);
}

static void flow_daily_limit() {
    const int64_t now = 1765000000;
    const fs::path d = crashed_folder("limit", now - 60);
    std::string sent;
    for (int k = 0; k < cr::kMaxPerDay; k++) sent += std::to_string(now - 600 * (k + 1)) + "\n";
    put(d / cr::kSentFile, sent);
    CHECK(cr::check(u8(d), cr::Policy::Always, true, now).action == cr::Action::Drop);
    CHECK(!fs::exists(d / cr::kMarkerFile));
    // A day later there is room again; the old times are pruned when the next one is recorded.
    const fs::path e = crashed_folder("limit2", now - 60);
    put(e / cr::kSentFile, sent);
    const int64_t later = now + 24 * 3600;
    const cr::Pending p = cr::check(u8(e), cr::Policy::Always, true, later);
    CHECK(p.action == cr::Action::Send);
    FakeSender f;
    CHECK(cr::send(u8(e), p, kFakeUrl, f.fn(), later));
    CHECK(cr::parse_sent(read(e / cr::kSentFile)) == std::vector<int64_t>({later}));
    // The limit reached between the question and the answer: not sent.
    const fs::path g = crashed_folder("limit3", now - 60);
    const cr::Pending q = cr::check(u8(g), cr::Policy::Ask, true, now);
    put(g / cr::kSentFile, sent);
    FakeSender f2;
    CHECK(!cr::send(u8(g), q, kFakeUrl, f2.fn(), now) && f2.calls == 0 && !fs::exists(g / cr::kMarkerFile));
    fs::remove_all(d), fs::remove_all(e), fs::remove_all(g);
}

static void flow_async() {
    const int64_t now = cr::now_unix();
    const fs::path d = crashed_folder("async", now - 60);
    const cr::Pending p = cr::check(u8(d), cr::Policy::Ask, true, now);
    FakeSender f;
    cr::send_async(u8(d), p, kFakeUrl, f.fn());
    CHECK(cr::wait_sends(10));
    CHECK(f.calls == 1 && !fs::exists(d / cr::kMarkerFile));
    CHECK(cr::wait_sends(0));  // none running
    cr::wait_sends_at_exit();  // none running: returns at once
    fs::remove_all(d);
}

static void bad_marker() {
    const fs::path d = temp_dir("bad");
    put(d / cr::kMarkerFile, "garbage");
    CHECK(cr::check(u8(d), cr::Policy::Ask, true, 1765000000).action == cr::Action::None);
    CHECK(!fs::exists(d / cr::kMarkerFile));
    CHECK(cr::check("", cr::Policy::Ask, true, 1765000000).action == cr::Action::None);
    fs::remove_all(d);
}

static void system_lines() {
    const cr::SystemInfo i = cr::system_info();
    CHECK(!i.platform.empty() && !i.os.empty() && has(i.cpu, "threads"));
}

int main() {
    policy_parsing();
    marker_round_trip();
    crash_kinds();
    crash_writes_marker();
    scrub_paths();
    scrub_contacts();
    scrub_addresses();
    scrub_codes();
    scrub_names();
    scrub_runtime_lines();
    scrub_known_names();
    scrub_blobs();
    report_contents();
    report_size_cap();
    utf8_cuts();
    json_always_valid();
    video_section();
    picks_the_log();
    daily_limit();
    decisions();
    flow_ask_and_send();
    flow_dont_send();
    flow_never_and_always();
    flow_retry_once();
    flow_in_progress();
    flow_daily_limit();
    flow_async();
    bad_marker();
    system_lines();
    if (!failures) std::printf("crash_report: ok\n");
    return failures != 0;
}
