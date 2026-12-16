// Crash reports (crash_report.h).
#include "crash_report.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#if defined(_M_X64) || defined(__x86_64__)
#include <intrin.h>
#endif
#else
#include <fcntl.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#if defined(__ANDROID__)
#include <sys/system_properties.h>
#endif

#include "save_log.h"

namespace nx::crash_report {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string_view s) {
    std::string r(s);
    for (char& c : r) c = char(std::tolower(static_cast<unsigned char>(c)));
    return r;
}

bool word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
bool hex_digit(char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; }
bool digit(char c) { return c >= '0' && c <= '9'; }

bool starts_with(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) a++;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) b--;
    return std::string(s.substr(a, b - a));
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(at, end - at);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        at = end + 1;
    }
    return lines;
}

std::string read_file(const fs::path& p, size_t max_bytes = size_t(64) << 20) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::string s;
    char buf[65536];
    while (s.size() < max_bytes) {
        f.read(buf, sizeof buf);
        if (f.gcount() <= 0) break;
        s.append(buf, size_t(f.gcount()));
    }
    if (s.size() > max_bytes) s.resize(max_bytes);
    return s;
}

// Written whole under another name, then renamed over: a reader never sees half a file.
bool write_file(const fs::path& p, const std::string& data) {
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), std::streamsize(data.size()));
        if (!f) return false;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    if (ec) fs::remove(tmp, ec);
    return !ec;
}

fs::path in_dir(const std::string& dir, const char* name) { return fs::u8path(dir) / name; }

// ---- crash time: what arm() prepared, for note_line in the crash handler ----

std::atomic<bool> g_armed{false};
std::atomic<bool> g_noted{false};
#if defined(_WIN32)
wchar_t g_marker_path[1024];
#else
char g_marker_path[1024];
#endif
char g_log_path[1024];
char g_version[96];

// The end of a UTF-8 text cut at n bytes, without a character's first bytes left alone at the end.
size_t utf8_whole(const char* s, size_t n) {
    size_t k = n;
    while (k > 0 && (static_cast<unsigned char>(s[k - 1]) & 0xC0) == 0x80) k--;  // continuation bytes
    if (k == 0) return n;
    const unsigned char lead = static_cast<unsigned char>(s[k - 1]);
    const size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    return n - (k - 1) >= need ? n : k - 1;
}

// For the crash handler: appends to a fixed buffer, no allocation, no stdio.
struct Out {
    char* p;
    size_t n, cap;
    void add(const char* s, size_t len) {
        len = std::min(len, cap - n);
        std::memcpy(p + n, s, len);
        n += len;
    }
    void add(const char* s) { add(s, std::strlen(s)); }
    void add(long long v) {
        char b[24];
        size_t k = sizeof b;
        const bool neg = v < 0;
        unsigned long long u = neg ? 0ull - (unsigned long long)v : (unsigned long long)v;
        do b[--k] = char('0' + u % 10), u /= 10;
        while (u);
        if (neg) b[--k] = '-';
        add(b + k, sizeof b - k);
    }
};

}  // namespace

int64_t now_unix() { return int64_t(std::time(nullptr)); }

Policy parse_policy(std::string_view value) {
    const std::string v = lower(trim(value));
    if (v == "always") return Policy::Always;
    if (v == "never") return Policy::Never;
    return Policy::Ask;
}

const char* policy_name(Policy p) {
    switch (p) {
        case Policy::Always: return "always";
        case Policy::Never: return "never";
        default: return "ask";
    }
}

// ---- the marker -------------------------------------------------------------------------------------------------

namespace {
std::string one_line(std::string s) {
    for (char& c : s)
        if (c == '\n' || c == '\r') c = ' ';
    return s;
}
}  // namespace

std::string format_marker(const Marker& m) {
    std::string s;
    s += "kind=" + one_line(m.kind) + "\n";
    s += "time=" + std::to_string(m.time) + "\n";
    s += "version=" + one_line(m.version) + "\n";
    s += "log=" + one_line(m.log) + "\n";
    s += "attempts=" + std::to_string(m.attempts) + "\n";
    s += "sending=" + std::to_string(m.sending) + "\n";
    s += std::string("consent=") + (m.consent ? "1" : "0") + "\n";
    s += "signature=" + one_line(m.signature) + "\n";
    return s;
}

bool parse_marker(const std::string& text, Marker& out) {
    out = Marker{};
    bool has_sig = false, has_time = false;
    for (const std::string& line : split_lines(text)) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "kind") out.kind = v;
        else if (k == "time") out.time = std::strtoll(v.c_str(), nullptr, 10), has_time = true;
        else if (k == "version") out.version = v;
        else if (k == "log") out.log = v;
        else if (k == "attempts") out.attempts = std::atoi(v.c_str());
        else if (k == "sending") out.sending = std::strtoll(v.c_str(), nullptr, 10);
        else if (k == "consent") out.consent = v == "1";
        else if (k == "signature") out.signature = v, has_sig = true;
    }
    return has_sig && has_time && !out.signature.empty();
}

const char* crash_kind(const char* line) {
    if (!line) return nullptr;
    if (std::strncmp(line, "CRASH:", 6) == 0) return "crash";
    if (std::strncmp(line, "FATAL:", 6) == 0) return "fatal";
    if (std::strncmp(line, "nvn/vk: GPU hang (", 18) == 0) return "gpu_hang";
    return nullptr;
}

void arm(const std::string& data_dir, const std::string& log_path, const char* version, bool enabled) {
    if (!enabled || data_dir.empty() || g_armed.load()) return;
#if defined(_WIN32)
    const std::wstring w = in_dir(data_dir, kMarkerFile).wstring();
    if (w.size() >= std::size(g_marker_path)) return;
    std::wmemcpy(g_marker_path, w.c_str(), w.size() + 1);
#else
    const std::string m = in_dir(data_dir, kMarkerFile).string();
    if (m.size() >= sizeof g_marker_path) return;
    std::memcpy(g_marker_path, m.c_str(), m.size() + 1);
#endif
    std::snprintf(g_log_path, sizeof g_log_path, "%s", log_path.c_str());
    std::snprintf(g_version, sizeof g_version, "%s", version ? version : "");
    g_armed.store(true);
}

void note_line(const char* line) {
    if (!g_armed.load(std::memory_order_relaxed)) return;
    const char* kind = crash_kind(line);
    if (!kind || g_noted.exchange(true)) return;
    // In the crash handler: no allocation and no stdio, a plain open, write and close. The whole line, as long as
    // log()'s own buffer, its newlines (a fatal error's text) as spaces, never ending inside a character.
    static char sig[2048];
    size_t len = 0;
    while (len < sizeof sig - 1 && line[len]) sig[len] = line[len] == '\n' || line[len] == '\r' ? ' ' : line[len], len++;
    len = utf8_whole(sig, len);
    static char text[4096];
    Out o{text, 0, sizeof text};
    o.add("kind="), o.add(kind), o.add("\ntime="), o.add((long long)std::time(nullptr));
    o.add("\nversion="), o.add(g_version), o.add("\nlog="), o.add(g_log_path);
    o.add("\nattempts=0\nsending=0\nconsent=0\nsignature="), o.add(sig, len), o.add("\n");
#if defined(_WIN32)
    const HANDLE f = CreateFileW(g_marker_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, text, DWORD(o.n), &written, nullptr);
    CloseHandle(f);
#else
    const int f = ::open(g_marker_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (f < 0) return;
    for (size_t at = 0; at < o.n;) {
        const ssize_t w = ::write(f, text + at, o.n - at);
        if (w <= 0) break;
        at += size_t(w);
    }
    ::close(f);
#endif
}

// ---- privacy ----------------------------------------------------------------------------------------------------

ScrubContext scrub_context_from_env() {
    ScrubContext c;
    for (const char* e : {"HOME", "USERPROFILE"})
        if (const char* v = std::getenv(e); v && std::strlen(v) > 1) c.homes.push_back(v);
    for (const char* e : {"USER", "USERNAME", "LOGNAME"})
        if (const char* v = std::getenv(e); v && *v) c.users.push_back(v);
    // The home folder's last part is the user's name too (a Windows account's folder is often not its name).
    for (const std::string& h : c.homes) {
        std::string t = h;
        while (!t.empty() && (t.back() == '/' || t.back() == '\\')) t.pop_back();
        const size_t s = t.find_last_of("/\\");
        if (s != std::string::npos && s + 1 < t.size()) c.users.push_back(t.substr(s + 1));
    }
    return c;
}

namespace {

// Every occurrence of the folder `home` (case-insensitive) with its last part, keep_from on, as <user>; the rest as
// the text had it.
void replace_home(std::string& text, const std::string& home, size_t keep_from) {
    if (home.empty()) return;
    const std::string lw = lower(home);
    std::string lt = lower(text);
    std::string out;
    size_t at = 0;
    for (size_t f = lt.find(lw); f != std::string::npos; f = lt.find(lw, at)) {
        out.append(text, at, f - at);
        out.append(text, f, keep_from);
        out += "<user>";
        at = f + home.size();
    }
    if (at == 0) return;
    out.append(text, at, std::string::npos);
    text.swap(out);
}

// The lines that are only about names: dropped. Others: the name in them replaced.
bool drop_line(const std::string& line) {
    const std::string t = lower(trim(line));
    return starts_with(t, "discord:") || t.find("rich presence") != std::string::npos ||
           t.find("discord_presence") != std::string::npos || starts_with(t, "users:") ||
           starts_with(t, "account:") || t.find("nickname") != std::string::npos ||
           starts_with(t, "ldn:   user config") || starts_with(t, "ldn: setadvertisedata") ||
           t.find("player name") != std::string::npos || t.find("island name") != std::string::npos;
}

// What follows `key` (case-insensitive) up to the end of the line, as `with`.
void rest_after(std::string& line, const char* key, const char* with) {
    const size_t at = lower(line).find(key);
    if (at != std::string::npos) line = line.substr(0, at + std::strlen(key)) + with;
}

// The quoted text after `key` ("island \"Pallet\"") as `with`; `quote` ends it.
void quoted_after(std::string& line, const char* key, const char* with, char quote = '"') {
    std::string l = lower(line);
    for (size_t at = l.find(key); at != std::string::npos; at = l.find(key, at + 1)) {
        const size_t q = at + std::strlen(key);
        const size_t e = line.find(quote, q);
        if (e == q) continue;  // empty: nothing to hide
        if (e == std::string::npos) return;
        line = line.substr(0, q) + with + line.substr(e);
        l = lower(line);
    }
}

// What stands between `key` and `until` (case-insensitive; "": the end of the line) as `with`, unless it starts with
// `unless` (another wording of the same line, with no name in it).
void between(std::string& line, const char* key, const char* until, const char* with, const char* unless = nullptr) {
    const std::string l = lower(line);
    const size_t at = l.find(key);
    if (at == std::string::npos) return;
    const size_t s = at + std::strlen(key);
    size_t e = line.size();
    if (*until && (e = l.find(until, s)) == std::string::npos) return;  // another line
    if (e <= s || (unless && l.compare(s, std::strlen(unless), unless) == 0)) return;
    line = line.substr(0, s) + with + line.substr(e);
}

// A path the player chose, from `key` to the end of the line, as <path> with its file's extension alone
// ("<path>.zip"): its folders may name anyone (OneDrive - <company>, a drive's label).
void chosen_path(std::string& line, const char* key) {
    const size_t at = lower(line).find(key);
    if (at == std::string::npos) return;
    const size_t s = at + std::strlen(key);
    std::string_view p(line);
    p.remove_prefix(s);
    if (p.empty()) return;
    const size_t slash = p.find_last_of("/\\");
    const std::string_view file = slash == std::string_view::npos ? p : p.substr(slash + 1);
    // Only an extension the game's pickers take: a folder's "Ana.Smith" is a name, not an extension.
    const size_t dot = file.rfind('.');
    std::string ext;
    if (dot != std::string_view::npos && dot > 0) {
        const std::string e = lower(std::string(file.substr(dot + 1)));
        for (const char* known : {"zip", "dat", "bin", "nfc", "json", "sav", "7z"})
            if (e == known) ext = "." + e;
    }
    line = line.substr(0, s) + "<path>" + ext;
}

// The word after `key` as `with`, when `key` starts a word.
void word_after(std::string& line, const char* key, const char* with) {
    std::string l = lower(line);
    const size_t klen = std::strlen(key);
    for (size_t at = l.find(key); at != std::string::npos; at = l.find(key, at + 1)) {
        if (at > 0 && word_char(line[at - 1])) continue;
        size_t e = at + klen;
        while (e < line.size() && !std::isspace(static_cast<unsigned char>(line[e])) && line[e] != ',' && line[e] != ')' &&
               line[e] != ':' && line[e] != '\'')
            e++;
        if (e == at + klen) continue;
        line = line.substr(0, at + klen) + with + line.substr(e);
        l = lower(line);
    }
}

std::string scrub_names(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find('\n', at);
        const bool nl = end != std::string::npos;
        if (!nl) end = text.size();
        std::string line = text.substr(at, end - at);
        at = end + 1;
        if (drop_line(line)) continue;
        // The lines of runtime/src that print a name (crash_report_test feeds their format strings); the names the
        // game folder knows are also replaced wherever they stand (ScrubContext::names).
        const std::string head = lower(trim(line));
        rest_after(line, "signed in as ", "<user>");                         // rustendo_client.cpp
        rest_after(line, "island backup saved as ", "<backup>");             // hle_olsc.cpp
        quoted_after(line, "island \"", "<island>");                          // ldn_lan.cpp
        quoted_after(line, "player \"", "<player>");
        quoted_after(line, "user \"", "<user>");
        if (starts_with(head, "save_profiles:"))                              // save_profiles.cpp
            word_after(line, "profile ", "<profile>"), word_after(line, "profile, ", "<profile>");
        if (starts_with(head, "saves:")) {                                    // saves.cpp: <island>/<backup>
            rest_after(line, "saves: backup ", "<backup>");
            between(line, "cannot move the backup ", " into its island folder", "<backup>");
        }
        if (starts_with(head, "olsc:")) {                                     // hle_olsc.cpp
            between(line, "restored the island backup ", "", "<backup>", "from rustendo");
            between(line, "cannot restore the island backup ", ": ", "<backup>", "from rustendo");
            between(line, "cannot zip the island backup ", " for rustendo", "<backup>");
            between(line, "olsc: island backup ", " stored on rustendo", "<backup>", "not stored");
        }
        if (starts_with(head, "am: playerselect")) rest_after(line, " -> ", "<player>");  // svc_am.cpp
        // Paths the player picked, anywhere on the disk (saves.cpp, ui/amiibo_importer.cpp).
        if (starts_with(head, "saves: imported ")) chosen_path(line, "saves: imported ");
        if (starts_with(head, "saves: exported to ")) chosen_path(line, "saves: exported to ");
        if (starts_with(head, "amiibo: picked ")) chosen_path(line, "amiibo: picked ");
        if (starts_with(head, "online:")) quoted_after(line, "code '", "<dodo>", '\'');  // games/acnh/online.cpp
        out += line;
        if (nl) out += '\n';
    }
    return out;
}

// /home/<name>, /Users/<name>, C:\Users\<name>, /var/home/<name>, /media/<name>, /run/media/<name>: the name, of
// any length, as <user>.
std::string scrub_user_dirs(const std::string& text) {
    static const char* const kDirs[] = {"/home/", "/users/", "\\users\\", "\\\\users\\\\", "/var/home/",
                                        "/run/media/", "/media/", "\\documents and settings\\"};
    const std::string l = lower(text);
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        const char* d = nullptr;
        for (const char* k : kDirs)
            if (l.compare(i, std::strlen(k), k) == 0) {
                d = k;
                break;
            }
        if (!d) {
            out += text[i++];
            continue;
        }
        const bool windows = std::strchr(d, '\\') != nullptr;  // a Windows account's folder may have spaces
        const size_t s = i + std::strlen(d);
        size_t e = s;
        while (e < text.size() && text[e] != '/' && text[e] != '\\' && text[e] != '"' && text[e] != '\'' && text[e] != '\n' &&
               text[e] != ',' && text[e] != ')' && (windows || text[e] != ' ') && text[e] != ':' && text[e] != ';')
            e++;
        out.append(text, i, s - i);
        if (e > s) out += "<user>";  // also over a <user> already there: the same
        i = e;
    }
    return out;
}

// A name standing alone ("alice-pc", "by alice", "Pallet's"), case-insensitive, as `with`. Word: not inside a longer
// word. Component: only as a whole part of a path ("/mnt/al/"), for names too short to look for anywhere else.
enum class Match { Word, Component };
bool path_sep(char c) { return c == '/' || c == '\\'; }
void replace_name(std::string& text, const std::string& name, const std::string& with, Match how) {
    if (name.empty() || name == with) return;
    const std::string ln = lower(name);
    const std::string l = lower(text);
    std::string out;
    size_t at = 0;
    for (size_t f = l.find(ln); f != std::string::npos; f = l.find(ln, f + 1)) {
        if (f < at) continue;
        const size_t e = f + ln.size();
        const char before = f ? text[f - 1] : '\n', after = e < text.size() ? text[e] : '\n';
        bool ok;
        if (how == Match::Word)
            ok = (!word_char(before) && before != '<') && (!word_char(after) && after != '>');
        else
            ok = path_sep(before) && (path_sep(after) || std::isspace(static_cast<unsigned char>(after)) ||
                                      after == '"' || after == '\'' || after == ')' || after == ',');
        if (!ok) continue;
        out.append(text, at, f - at);
        out += with;
        at = e;
    }
    if (at == 0) return;
    out.append(text, at, std::string::npos);
    text.swap(out);
}

// The computer's user names: alone from 3 characters, in paths at any length.
void scrub_user_names(std::string& text, const std::vector<std::string>& users) {
    for (const std::string& u : users) replace_name(text, u, "<user>", u.size() < 3 ? Match::Component : Match::Word);
}

// The names the game folder knows, the longest first ("Pallet Town" before "Pallet"): alone from 2 characters.
void scrub_known_names(std::string& text, std::vector<std::pair<std::string, std::string>> names) {
    std::sort(names.begin(), names.end(), [](const auto& a, const auto& b) { return a.first.size() > b.first.size(); });
    for (const auto& [name, with] : names)
        replace_name(text, name, with, name.size() < 2 ? Match::Component : Match::Word);
}

bool email_local(char c) { return std::isalnum(static_cast<unsigned char>(c)) || std::strchr("._%+-", c); }
bool domain_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-'; }

std::string scrub_emails(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t copied = 0;
    for (size_t at = text.find('@'); at != std::string::npos; at = text.find('@', at + 1)) {
        if (at < copied) continue;
        size_t a = at;
        while (a > copied && email_local(text[a - 1])) a--;
        size_t e = at + 1;
        while (e < text.size() && domain_char(text[e])) e++;
        while (e > at + 1 && (text[e - 1] == '.' || text[e - 1] == '-')) e--;
        const std::string dom = text.substr(at + 1, e - at - 1);
        const size_t dot = dom.rfind('.');
        bool tld = dot != std::string::npos && dot > 0 && dom.size() - dot - 1 >= 2;
        for (size_t k = dot + 1; tld && k < dom.size(); k++) tld = std::isalpha(static_cast<unsigned char>(dom[k])) != 0;
        if (a == at || !tld) continue;
        out.append(text, copied, a - copied);
        out += "<email>";
        copied = e;
        at = e - 1;
    }
    out.append(text, copied, std::string::npos);
    return out;
}

// A run of 4 digits at i, not part of a longer number.
bool four_digits(const std::string& t, size_t i) {
    if (i + 4 > t.size()) return false;
    for (size_t k = 0; k < 4; k++)
        if (!digit(t[i + k])) return false;
    return true;
}

// SW-1234-5678-9012 and the same without SW-.
std::string scrub_friend_codes(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        if (i == 0 || !word_char(text[i - 1])) {
            size_t s = i;
            const bool sw = i + 3 <= text.size() && (text[i] == 'S' || text[i] == 's') && (text[i + 1] == 'W' || text[i + 1] == 'w') &&
                            text[i + 2] == '-';
            if (sw) s = i + 3;
            if (four_digits(text, s) && s + 4 < text.size() && text[s + 4] == '-' && four_digits(text, s + 5) &&
                s + 9 < text.size() && text[s + 9] == '-' && four_digits(text, s + 10) &&
                (s + 14 >= text.size() || !word_char(text[s + 14]))) {
                out += "<friend-code>";
                i = s + 14;
                continue;
            }
        }
        out += text[i++];
    }
    return out;
}

std::string scrub_ipv4(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        if (digit(text[i]) && (i == 0 || (!word_char(text[i - 1]) && text[i - 1] != '.'))) {
            size_t k = i;
            int parts[4], n = 0;
            bool ok = true;
            for (; n < 4; n++) {
                size_t d = k;
                int v = 0;
                while (d < text.size() && digit(text[d]) && d - k < 4) v = v * 10 + (text[d] - '0'), d++;
                if (d == k || d - k > 3 || v > 255) {
                    ok = false;
                    break;
                }
                parts[n] = v;
                k = d;
                if (n < 3) {
                    if (k >= text.size() || text[k] != '.') {
                        ok = false;
                        break;
                    }
                    k++;
                }
            }
            // Not followed by more of a version number ("1.2.3.4.5") or a letter.
            if (ok && k < text.size() && (word_char(text[k]) || (text[k] == '.' && k + 1 < text.size() && digit(text[k + 1]))))
                ok = false;
            if (ok) {
                const bool local = parts[0] == 127 || (parts[0] == 0 && parts[1] == 0 && parts[2] == 0 && parts[3] == 0);
                out += local ? text.substr(i, k - i) : "<ip>";
                i = k;
                continue;
            }
            // Skip the rest of this number, so its tail digits are not taken for an address of their own.
            while (i < text.size() && (digit(text[i]) || text[i] == '.')) out += text[i++];
            continue;
        }
        out += text[i++];
    }
    return out;
}

std::string scrub_ipv6(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if ((hex_digit(c) || c == ':') && (i == 0 || (!word_char(text[i - 1]) && text[i - 1] != '.' && text[i - 1] != ':'))) {
            size_t e = i;
            while (e < text.size() && (hex_digit(text[e]) || text[e] == ':')) e++;
            const std::string run = text.substr(i, e - i);
            const bool bounded = e >= text.size() || !word_char(text[e]);
            int colons = 0, groups = 0;
            bool small_groups = true;
            size_t g = 0;
            for (size_t k = 0; k <= run.size(); k++) {
                if (k == run.size() || run[k] == ':') {
                    if (k > g) groups++;
                    if (k - g > 4) small_groups = false;
                    if (k < run.size()) colons++;
                    g = k + 1;
                }
            }
            const bool compressed = run.find("::") != std::string::npos;
            if (bounded && small_groups && colons >= 2 && ((compressed && groups >= 2) || groups >= 6)) {
                out += "<ip>";
                i = e;
                continue;
            }
            out += run;
            i = e;
            continue;
        }
        out += text[i++];
    }
    return out;
}

bool upper_or_digit(char c) { return (c >= 'A' && c <= 'Z') || digit(c); }

// Dodo Codes: five letters and digits ("4XK2P"). Alone with both letters and digits anywhere; on a line that names a
// Dodo Code, any five-character word after it.
std::string scrub_dodo(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t line_start = 0;
    size_t i = 0;
    size_t dodo_from = std::string::npos;  // on this line, where a "dodo" was seen
    while (i < text.size()) {
        if (i == line_start) {
            const size_t end = text.find('\n', i);
            const std::string l = lower(text.substr(i, end == std::string::npos ? std::string::npos : end - i));
            size_t d = l.find("dodo code"), dl = 9;
            if (d == std::string::npos) d = l.find("dodo_code");
            if (d == std::string::npos) d = l.find("dodocode"), dl = 8;
            dodo_from = d == std::string::npos ? std::string::npos : i + d + dl;
        }
        if (text[i] == '\n') {
            out += '\n';
            line_start = ++i;
            continue;
        }
        // (Not a placeholder of the passes before: <email>.)
        if (std::isalnum(static_cast<unsigned char>(text[i])) && (i == 0 || (!word_char(text[i - 1]) && text[i - 1] != '<')) &&
            i + 5 <= text.size() &&
            (i + 5 == text.size() || !word_char(text[i + 5]))) {
            bool all = true, letter = false, num = false;
            bool loose = true;  // after "dodo": any case
            for (size_t k = i; k < i + 5; k++) {
                all = all && upper_or_digit(text[k]);
                loose = loose && std::isalnum(static_cast<unsigned char>(text[k]));
                letter = letter || std::isalpha(static_cast<unsigned char>(text[k]));
                num = num || digit(text[k]);
            }
            const bool after_dodo = dodo_from != std::string::npos && i >= dodo_from && loose;
            if ((all && letter && num) || after_dodo) {
                out += "<dodo>";
                i += 5;
                continue;
            }
        }
        out += text[i++];
    }
    return out;
}

// Long hex dumps (a network's configuration: 48 bytes and more, longer than any hash) and long tokens with upper,
// lower and digits (a key or a bearer token).
std::string scrub_blobs(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    auto token_char = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || std::strchr("_-+=", c); };
    while (i < text.size()) {
        if (token_char(text[i]) && (i == 0 || !token_char(text[i - 1]))) {
            size_t e = i;
            bool hex = true, up = false, lo = false, num = false;
            while (e < text.size() && token_char(text[e])) {
                const char c = text[e];
                hex = hex && hex_digit(c);
                up = up || (c >= 'A' && c <= 'Z');
                lo = lo || (c >= 'a' && c <= 'z');
                num = num || digit(c);
                e++;
            }
            const size_t n = e - i;
            if (hex && n >= 96) {
                out += "<hex " + std::to_string(n / 2) + " bytes>";
                i = e;
                continue;
            }
            // Not a C++ symbol (_ZN2nx...) of a host stack: those are the report's point.
            if (!hex && n >= 40 && up && lo && num && text.compare(i, 2, "_Z") != 0) {
                out += "<token>";
                i = e;
                continue;
            }
            out.append(text, i, n);
            i = e;
            continue;
        }
        out += text[i++];
    }
    return out;
}

}  // namespace

std::string scrub(const std::string& text, const ScrubContext& ctx) {
    std::string t = scrub_names(text);
    // The home folders first, whole (also with / for \), then any other user's folder, then the names alone.
    for (const std::string& h : ctx.homes) {
        std::string home = h;
        while (home.size() > 1 && (home.back() == '/' || home.back() == '\\')) home.pop_back();
        if (home.size() < 2) continue;
        // Its last part as <user>; one directly under the root ("/data", Android's) is no user's folder.
        const size_t s = home.find_last_of("/\\");
        if (s == std::string::npos || s == 0) continue;
        replace_home(t, home, s + 1);
        std::string fwd = home;
        std::replace(fwd.begin(), fwd.end(), '\\', '/');
        if (fwd != home) replace_home(t, fwd, s + 1);
    }
    scrub_known_names(t, ctx.names);
    t = scrub_user_dirs(t);
    scrub_user_names(t, ctx.users);
    t = scrub_emails(t);
    t = scrub_friend_codes(t);
    t = scrub_ipv4(t);
    t = scrub_ipv6(t);
    t = scrub_dodo(t);
    t = scrub_blobs(t);
    return t;
}

// The names the game folder knows (crash_report.h).
namespace {

// An island's name as the save keeps it in landname.dat: UTF-16LE, at most 10 characters (save_storage.cpp).
std::string land_name(const fs::path& device_save) {
    const std::string b = read_file(device_save / "landname.dat", 20);
    std::string out;
    for (size_t i = 0; i + 1 < b.size(); i += 2) {
        const uint32_t c = uint32_t(static_cast<unsigned char>(b[i])) | uint32_t(static_cast<unsigned char>(b[i + 1])) << 8;
        if (!c) break;
        if (c < 0x80) out += char(c);
        else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 0x3F));
        else out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 0x3F)), out += char(0x80 | (c & 0x3F));
    }
    return out;
}

std::string json_string_value(const std::string& j, const char* key) {
    const size_t k = j.find(std::string("\"") + key + "\"");
    if (k == std::string::npos) return {};
    size_t q = j.find('"', j.find(':', k) == std::string::npos ? j.size() : j.find(':', k));
    if (q == std::string::npos) return {};
    std::string v;
    for (size_t i = q + 1; i < j.size() && j[i] != '"'; i++) v += j[i] == '\\' && i + 1 < j.size() ? j[++i] : j[i];
    return v;
}

}  // namespace

void collect_names(const std::string& data_dir, ScrubContext& ctx) {
    if (data_dir.empty()) return;
    auto add = [&](const std::string& raw, const char* with) {
        const std::string n = trim(raw);
        if (n.empty() || n.size() > 64) return;
        // The names given when there is none (users.cpp, saves.cpp): words every log has, and no one's.
        for (const char* d : {"player", "user", "island", "unnamed island", "default"})
            if (lower(n) == d) return;
        for (const auto& [have, w] : ctx.names)
            if (lower(have) == lower(n)) return;
        ctx.names.emplace_back(n, with);
    };
    const fs::path root = fs::u8path(data_dir), user = root / "user";
    // The players: users.txt, "<32 hex digits> <nickname>" a line (users.cpp); NX_USER_NAME names the first.
    for (const std::string& line : split_lines(read_file(root / "users.txt", 64 << 10)))
        if (line.size() > 33 && line[32] == ' ') add(line.substr(33), "<player>");
    if (const char* n = std::getenv("NX_USER_NAME")) add(n, "<player>");
    // The islands: the save in play's name and the save profiles', and the backup folders' (saves.cpp island_folder).
    // An island's name as a folder has it (saves.cpp island_folder, save_unlink.cpp backup_unaltered).
    auto add_island = [&](const std::string& n) {
        add(n, "<island>");
        std::string safe = n;
        for (char& ch : safe)
            if (static_cast<unsigned char>(ch) < 0x20 || std::strchr("<>:\"/\\|?*", ch)) ch = '_';
        while (!safe.empty() && (safe.back() == ' ' || safe.back() == '.')) safe.pop_back();
        add(safe, "<island>");
    };
    auto folder_name = [](const fs::path& p) {
        auto u = p.filename().u8string();
        return std::string(u.begin(), u.end());
    };
    std::error_code ec;
    add_island(land_name(user / "device_save"));
    for (fs::directory_iterator it(user / "profiles", ec), end; !ec && it != end; it.increment(ec))
        add_island(land_name(it->path() / "device_save"));
    ec.clear();
    // save_unlink.cpp: backups/save-link-fix/<island> <YYYY-MM-DD HH-MM-SS>[ (n)].
    for (fs::directory_iterator it(user / "backups" / "save-link-fix", ec), end; !ec && it != end; it.increment(ec)) {
        std::string folder = folder_name(it->path());
        if (folder.size() > 4 && folder.compare(folder.size() - 4, 4, ".tmp") == 0) folder.resize(folder.size() - 4);
        if (const size_t n = folder.rfind(" ("); !folder.empty() && folder.back() == ')' && n != std::string::npos)
            folder.resize(n);
        if (folder.size() > 20 && folder[folder.size() - 20] == ' ' && digit(folder[folder.size() - 19]))
            add(folder.substr(0, folder.size() - 20), "<island>");
    }
    ec.clear();
    for (fs::directory_iterator it(user / "backups", ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (!it->is_directory(e2)) continue;
        std::string folder = folder_name(it->path());
        if (folder == "save-link-fix") continue;  // save_unlink.cpp's, above
        // "<island> <hash>" (saves.cpp): the island's name, and a reserved one's without the '_' it was given.
        const size_t sp = folder.rfind(' ');
        bool hashed = sp != std::string::npos && sp > 0 && folder.size() - sp - 1 >= 4;
        for (size_t k = sp + 1; hashed && k < folder.size(); k++) hashed = std::isxdigit(static_cast<unsigned char>(folder[k])) != 0;
        std::string name = hashed ? folder.substr(0, sp) : folder;
        add(name, "<island>");
        while (!name.empty() && name.back() == '_') name.pop_back();
        add(name, "<island>");
    }
    // The Rustendo account (rustendo_client.cpp: <data root>/rustendo_network_account.json or rustendo_account.json).
    for (const char* f : {"rustendo_network_account.json", "rustendo_account.json"})
        add(json_string_value(read_file(root / f, 64 << 10), "username"), "<user>");
}

std::string valid_utf8(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
        bool ok = n > 0 && i + n <= s.size();
        for (size_t k = 1; ok && k < n; k++) ok = (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
        if (ok && n == 2) ok = c >= 0xC2;  // no overlong forms
        if (ok && n == 3) {
            const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
            ok = !(c == 0xE0 && c1 < 0xA0) && !(c == 0xED && c1 >= 0xA0);  // nor surrogates
        }
        if (ok && n == 4) {
            const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
            ok = c <= 0xF4 && !(c == 0xF0 && c1 < 0x90) && !(c == 0xF4 && c1 >= 0x90);
        }
        if (!ok) {
            o += '?';
            i++;
            continue;
        }
        o.append(s, i, n);
        i += n;
    }
    return o;
}

// ---- the report -------------------------------------------------------------------------------------------------

namespace {

#if defined(__APPLE__)
std::string sysctl_string(const char* name) {
    char buf[256] = {};
    size_t n = sizeof buf - 1;
    return sysctlbyname(name, buf, &n, nullptr, 0) == 0 ? std::string(buf) : std::string();
}
#endif

#if defined(__ANDROID__)
std::string prop(const char* name) {
    char v[PROP_VALUE_MAX] = {};
    return __system_property_get(name, v) > 0 ? std::string(v) : std::string();
}
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
// A "key : value" line of a /proc or /etc file.
std::string file_value(const char* path, const char* key, char sep) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        if (line.compare(0, std::strlen(key), key) != 0) continue;
        const size_t s = line.find(sep);
        if (s == std::string::npos) continue;
        std::string v = trim(line.substr(s + 1));
        if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
        return v;
    }
    return {};
}
#endif

}  // namespace

SystemInfo system_info() {
    SystemInfo s;
    const std::string threads = std::to_string(std::thread::hardware_concurrency()) + " threads";
#if defined(_WIN32)
    s.platform = "Windows";
    using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    if (HMODULE nt = GetModuleHandleW(L"ntdll.dll"))
        if (auto fn = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void*>(GetProcAddress(nt, "RtlGetVersion"))))
            fn(&v);
    s.os = "Windows " + std::to_string(v.dwMajorVersion) + "." + std::to_string(v.dwMinorVersion) + " build " +
           std::to_string(v.dwBuildNumber);
#if defined(_M_X64) || defined(__x86_64__)
    int regs[12] = {};
    __cpuid(regs, 0x80000000);
    if (unsigned(regs[0]) >= 0x80000004u) {
        __cpuid(regs, 0x80000002), __cpuid(regs + 4, 0x80000003), __cpuid(regs + 8, 0x80000004);
        char brand[49] = {};
        std::memcpy(brand, regs, 48);
        s.cpu = trim(brand);
    }
#endif
#elif defined(__APPLE__)
    s.platform = "macOS";
    s.os = "macOS " + sysctl_string("kern.osproductversion") + " (" + sysctl_string("kern.osversion") + "), " +
           sysctl_string("hw.model");
    s.cpu = sysctl_string("machdep.cpu.brand_string");
#elif defined(__ANDROID__)
    s.platform = "Android";
    s.os = "Android " + prop("ro.build.version.release") + " (API " + prop("ro.build.version.sdk") + "), " +
           prop("ro.product.manufacturer") + " " + prop("ro.product.model");
    s.cpu = prop("ro.soc.model");
    if (s.cpu.empty()) s.cpu = prop("ro.board.platform");
    if (s.cpu.empty()) s.cpu = file_value("/proc/cpuinfo", "Hardware", ':');
#else
    s.platform = "Linux";
    s.os = file_value("/etc/os-release", "PRETTY_NAME", '=');
    utsname u{};
    if (uname(&u) == 0) s.os += std::string(s.os.empty() ? "" : ", ") + u.sysname + " " + u.release + " " + u.machine;
    s.cpu = file_value("/proc/cpuinfo", "model name", ':');
#endif
    s.cpu = (s.cpu.empty() ? std::string("unknown") : s.cpu) + ", " + threads;
    if (s.os.empty()) s.os = "unknown";
    return s;
}

std::string video_settings(const std::string& config_ini) {
    std::string out, section;
    for (const std::string& raw : split_lines(config_ini)) {
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line.front() == '[' && line.back() == ']') {
            section = lower(trim(line.substr(1, line.size() - 2)));
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq));
        const std::string value = trim(line.substr(eq + 1));
        if (key.find('.') == std::string::npos && !section.empty()) key = section + "." + key;
        if (!starts_with(lower(key), "video.")) continue;
        out += key + " = " + value + "\n";
    }
    return out;
}

std::string utf8_cut(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) n--;  // not inside a character
    return s.substr(0, n);
}

namespace {

std::string read_log(const fs::path& p) {
    constexpr uintmax_t kWhole = uintmax_t(32) << 20, kHead = 256 << 10, kTail = uintmax_t(16) << 20;
    std::error_code ec;
    const uintmax_t size = fs::file_size(p, ec);
    if (ec) return {};
    if (size <= kWhole) return read_file(p, size_t(kWhole));
    // A long log: its start (the GPU and the driver) and its end (the crash).
    std::ifstream f(p, std::ios::binary);
    std::string head(size_t(kHead), '\0'), tail(size_t(kTail), '\0');
    f.read(head.data(), std::streamsize(head.size()));
    head.resize(size_t(f.gcount()));
    f.clear();
    f.seekg(std::streamoff(size - kTail));
    f.read(tail.data(), std::streamsize(tail.size()));
    tail.resize(size_t(f.gcount()));
    const size_t cut = head.rfind('\n');
    if (cut != std::string::npos) head.resize(cut + 1);
    const size_t nl = tail.find('\n');
    if (nl != std::string::npos) tail.erase(0, nl + 1);
    return head + "[...]\n" + tail;
}

// The log's line is the marker's signature: the same, or (a line as long as log()'s buffer) the same up to the last
// character's bytes the marker left out (note_line never ends inside a character).
bool has_line(const std::string& text, const std::string& line) {
    for (size_t at = text.find(line); at != std::string::npos; at = text.find(line, at + 1)) {
        const size_t e = at + line.size();
        size_t end = text.find('\n', e);
        if (end == std::string::npos) end = text.size();
        if (end > e && text[end - 1] == '\r') end--;
        if ((at == 0 || text[at - 1] == '\n') && end >= e && (end == e || (line.size() >= 2000 && end - e < 4)))
            return true;
    }
    return false;
}

bool is_signature(const std::string& l, const std::string& sig) {
    return starts_with(l, sig) && l.size() - sig.size() < 4 && (l.size() == sig.size() || sig.size() >= 2000);
}

std::string json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    o += b;
                } else {
                    o += char(c);
                }
        }
    }
    return o;
}

std::string utc_time(int64_t t) {
    const std::time_t tt = std::time_t(t);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &tt);
#else
    gmtime_r(&tt, &tm);
#endif
    char b[40];
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S UTC", &tm);
    return b;
}

}  // namespace

std::string read_crash_log(const Marker& m, std::string& name) {
    name.clear();
    if (m.log.empty()) return {};
    for (const std::string& path : {m.log, m.log + ".prev"}) {
        const fs::path p = fs::u8path(path);
        std::string text = read_log(p);
        if (!text.empty() && has_line(text, m.signature)) {
            auto u = p.filename().u8string();
            name.assign(u.begin(), u.end());
            return text;
        }
    }
    return {};
}

Report build_report(const ReportInput& in, const ScrubContext& ctx) {
    const Marker& m = in.marker;
    const std::vector<std::string> lines = split_lines(in.log_text);
    // The GPU in use and its driver (nvn_gpu_pick.cpp, nvn_vk.cpp): the last time the log said so.
    std::string gpu = "unknown", driver = "unknown";
    size_t sig = std::string::npos;
    for (size_t k = 0; k < lines.size(); k++) {
        const std::string& l = lines[k];
        if (starts_with(l, "nvn/vk: using GPU ")) {
            const size_t c = l.find(", "), e = l.find(" (NX_GPU");
            if (c != std::string::npos) gpu = l.substr(c + 2, e == std::string::npos || e < c ? std::string::npos : e - c - 2);
        } else if (starts_with(l, "nvn/vk: driver ")) {
            driver = l.substr(15);
        }
        if (is_signature(l, m.signature)) sig = k;
    }
    // The crash's own lines: the indented ones after it (registers, guest and host stacks) and a GPU hang's.
    std::string stack;
    if (sig != std::string::npos)
        for (size_t k = sig + 1, n = 0; k < lines.size() && n < 64; k++, n++) {
            if (!starts_with(lines[k], " ") && !starts_with(lines[k], "nvn/vk: hang")) break;
            stack += lines[k] + "\n";
        }
    // The end of the log; the crash line in it (a log that went on after it: some before, some after).
    size_t from = lines.size() > kLogLines ? lines.size() - kLogLines : 0, to = lines.size();
    if (sig != std::string::npos && sig < from) from = sig > 300 ? sig - 300 : 0, to = std::min(lines.size(), from + kLogLines);
    std::string tail;
    for (size_t k = from; k < to; k++) tail += lines[k] + "\n";

    std::string head;
    head += "Project Dodo crash report\n";
    head += "Version: " + (m.version.empty() ? std::string("unknown") : m.version) + "\n";
    head += "Platform: " + in.system.platform + "\n";
    head += "OS: " + in.system.os + "\n";
    head += "CPU: " + in.system.cpu + "\n";
    head += "GPU: " + gpu + "\n";
    head += "Driver: " + driver + "\n";
    head += "When: " + utc_time(m.time) + "\n";
    head += "Kind: " + (m.kind.empty() ? std::string("crash") : m.kind) + "\n";
    head += "\n[video]\n" + video_settings(in.config_ini);
    head += "\nSignature:\n" + m.signature + "\n";
    head += "\nStack:\n" + (stack.empty() ? std::string("(none in the log)\n") : stack);
    head += "\nLog: " + (in.log_name.empty() ? std::string("(the log with the crash was not found)")
                                              : "lines " + std::to_string(from + 1) + "-" + std::to_string(to) + " of " +
                                                    in.log_name) +
            "\n";

    Report r;
    head = scrub(head, ctx);
    tail = scrub(tail, ctx);
    // Under the size limit: the log's first lines go first, then (never needed in practice) the end is cut.
    if (head.size() + tail.size() > kMaxReportBytes) {
        const size_t room = head.size() < kMaxReportBytes ? kMaxReportBytes - head.size() : 0;
        size_t cut = tail.size() - std::min(tail.size(), room);
        const size_t nl = tail.find('\n', cut);
        cut = nl == std::string::npos ? tail.size() : nl + 1;
        tail.erase(0, cut);
    }
    r.text = utf8_cut(valid_utf8(head + tail), kMaxReportBytes);

    std::string summary = "Version: " + (m.version.empty() ? std::string("unknown") : m.version) + "\n";
    summary += "OS: " + in.system.os + "\n";
    summary += "GPU: " + gpu + " (" + driver + ")\n";
    summary += "Kind: " + (m.kind.empty() ? std::string("crash") : m.kind) + "\n";
    summary += "Signature: " + m.signature;
    r.summary = utf8_cut(valid_utf8(scrub(summary, ctx)), kMaxEmbedChars);
    // No mentions at all: a log line with @everyone must not ping the channel.
    r.payload_json = std::string("{\"content\":\"\",\"allowed_mentions\":{\"parse\":[]},\"embeds\":[{\"title\":\"") +
                     json_escape(utf8_cut(valid_utf8("Crash report: " + in.system.platform), 200)) + "\",\"description\":\"" +
                     json_escape(r.summary) + "\",\"color\":14423100}],\"attachments\":[{\"id\":0,\"filename\":\"" +
                     kReportFileName + "\"}]}";
    return r;
}

// ---- limits and decisions ---------------------------------------------------------------------------------------

std::vector<int64_t> parse_sent(const std::string& text) {
    std::vector<int64_t> t;
    for (const std::string& line : split_lines(text)) {
        const std::string v = trim(line);
        if (v.empty()) continue;
        char* end = nullptr;
        const long long n = std::strtoll(v.c_str(), &end, 10);
        if (end && *end == 0 && n > 0) t.push_back(int64_t(n));
    }
    return t;
}

int sent_in_last_day(const std::vector<int64_t>& times, int64_t now) {
    int n = 0;
    for (int64_t t : times)
        if (t <= now + 60 && now - t < 24 * 3600) n++;  // a clock set back a little still counts
    return n;
}

Action decide(bool enabled, Policy policy, bool has_marker, bool consented, bool in_progress, bool maybe_delivered,
              int sent_last_day) {
    if (!enabled || !has_marker || in_progress) return Action::None;
    if (maybe_delivered || policy == Policy::Never || sent_last_day >= kMaxPerDay) return Action::Drop;
    if (policy == Policy::Always || consented) return Action::Send;
    return Action::Ask;
}

// ---- sending ----------------------------------------------------------------------------------------------------

std::string multipart_body(const std::string& boundary, const std::string& payload_json, const std::string& file_name,
                           const std::string& file) {
    std::string b;
    b.reserve(file.size() + payload_json.size() + 512);
    b += "--" + boundary + "\r\n";
    b += "Content-Disposition: form-data; name=\"payload_json\"\r\n";
    b += "Content-Type: application/json\r\n\r\n";
    b += payload_json + "\r\n";
    b += "--" + boundary + "\r\n";
    b += "Content-Disposition: form-data; name=\"files[0]\"; filename=\"" + file_name + "\"\r\n";
    b += "Content-Type: text/plain; charset=utf-8\r\n\r\n";
    b += file + "\r\n";
    b += "--" + boundary + "--\r\n";
    return b;
}

namespace {

bool load_marker(const std::string& dir, Marker& m) {
    const std::string text = read_file(in_dir(dir, kMarkerFile), 64 << 10);
    return !text.empty() && parse_marker(text, m);
}

bool same_crash(const Marker& a, const Marker& b) { return a.time == b.time && a.signature == b.signature; }

// The marker removed, unless it is another crash's by now.
void remove_marker(const std::string& dir, const Marker& m) {
    Marker cur;
    std::error_code ec;
    if (load_marker(dir, cur) && !same_crash(cur, m)) return;
    for (const char* f : {kMarkerFile, kTextFile, kPayloadFile}) fs::remove(in_dir(dir, f), ec);
}

std::string boundary_for(const std::string& a, const std::string& b) {
    std::random_device rd;
    for (;;) {
        char s[48];
        std::snprintf(s, sizeof s, "dodo-%08x%08x%08x", rd(), rd(), rd());
        if (a.find(s) == std::string::npos && b.find(s) == std::string::npos) return s;
    }
}

std::mutex g_sends_lock;
std::condition_variable g_sends_cv;
int g_sends = 0;

}  // namespace

Pending check(const std::string& data_dir, Policy policy, bool enabled, int64_t now) {
    Pending p;
    if (!enabled || data_dir.empty()) return p;
    std::error_code ec;
    if (!fs::exists(in_dir(data_dir, kMarkerFile), ec)) return p;
    if (!load_marker(data_dir, p.marker)) {
        fs::remove(in_dir(data_dir, kMarkerFile), ec);  // unreadable: nothing to report
        return p;
    }
    // A send claimed and never finished: still going (another program), or ended with the program mid-way and maybe
    // delivered (dropped: never twice).
    const bool claimed = p.marker.sending != 0;
    const bool in_progress = claimed && now >= p.marker.sending && now - p.marker.sending < kSendingStale;
    const bool maybe_delivered = claimed && !in_progress;
    const int sent = sent_in_last_day(parse_sent(read_file(in_dir(data_dir, kSentFile), 64 << 10)), now);
    p.action = decide(enabled, policy, true, p.marker.consent, in_progress, maybe_delivered, sent);
    // A retry sends what the player saw, as it was stored at Send: never a report built again from the logs.
    if (p.action == Action::Send && p.marker.consent) {
        p.report.text = read_file(in_dir(data_dir, kTextFile), kMaxReportBytes + 1);
        p.report.payload_json = read_file(in_dir(data_dir, kPayloadFile), 64 << 10);
        if (p.report.text.empty() || p.report.payload_json.empty()) p.action = Action::Drop;
    }
    if (p.action == Action::Drop) {
        log("crash report: not sent (%s)", maybe_delivered           ? "a send that may have arrived was cut short"
                                           : policy == Policy::Never ? "turned off"
                                           : sent >= kMaxPerDay      ? "daily limit"
                                                                     : "the stored report is gone");
        remove_marker(data_dir, p.marker);
    }
    if (p.action != Action::Ask && p.action != Action::Send) return p;
    if (!p.report.text.empty()) return p;
    ReportInput in;
    in.marker = p.marker;
    in.system = system_info();
    in.config_ini = read_file(in_dir(data_dir, "config.ini"), 1 << 20);
    in.log_text = read_crash_log(p.marker, in.log_name);
    ScrubContext ctx = scrub_context_from_env();
    collect_names(data_dir, ctx);
    p.report = build_report(in, ctx);
    return p;
}

void dismiss(const std::string& data_dir, const Marker& m) {
    log("crash report: not sent (the player said no)");
    remove_marker(data_dir, m);
}

bool send(const std::string& data_dir, const Pending& p, const std::string& url, const Sender& sender, int64_t now) {
    if (url.empty() || !sender) return false;
    // Claimed: another program starting meanwhile (the game after the launcher) leaves it alone.
    Marker m;
    if (!load_marker(data_dir, m) || !same_crash(m, p.marker)) return false;
    if (m.sending && now - m.sending < kSendingStale && now >= m.sending) return false;
    const fs::path sent_path = in_dir(data_dir, kSentFile);
    std::vector<int64_t> sent = parse_sent(read_file(sent_path, 64 << 10));
    if (sent_in_last_day(sent, now) >= kMaxPerDay) {
        log("crash report: not sent (daily limit)");
        remove_marker(data_dir, m);
        return false;
    }
    m.attempts++, m.sending = now, m.consent = true;
    // What goes, as it is now, beside the marker: a retry sends exactly this.
    if (!write_file(in_dir(data_dir, kTextFile), p.report.text) ||
        !write_file(in_dir(data_dir, kPayloadFile), p.report.payload_json) ||
        !write_file(in_dir(data_dir, kMarkerFile), format_marker(m))) {
        log("crash report: not sent (its files can't be written)");
        remove_marker(data_dir, m);
        return false;
    }

    const std::string boundary = boundary_for(p.report.payload_json, p.report.text);
    const SendResult r = sender(url, "multipart/form-data; boundary=" + boundary,
                                multipart_body(boundary, p.report.payload_json, kReportFileName, p.report.text));
    const bool ok = r.status >= 200 && r.status < 300;
    if (ok) {
        std::vector<int64_t> keep;
        for (int64_t t : sent)
            if (now - t < 24 * 3600) keep.push_back(t);
        keep.push_back(now);
        std::string text;
        for (int64_t t : keep) text += std::to_string(t) + "\n";
        write_file(sent_path, text);
        remove_marker(data_dir, m);
        log("crash report: sent");
        return true;
    }
    // The status alone, never the address (it is the channel's key).
    log("crash report: not delivered (HTTP %d%s%s), %s", r.status, r.error.empty() ? "" : ", ", r.error.c_str(),
        m.attempts >= kMaxAttempts ? "dropped" : "one more try at the next start");
    if (m.attempts >= kMaxAttempts) {
        remove_marker(data_dir, m);
    } else {
        Marker cur;
        if (load_marker(data_dir, cur) && same_crash(cur, m)) m.sending = 0, write_file(in_dir(data_dir, kMarkerFile), format_marker(m));
    }
    return false;
}

void send_async(const std::string& data_dir, const Pending& p, const std::string& url, const Sender& sender) {
    {
        std::lock_guard lk(g_sends_lock);
        g_sends++;
    }
    std::thread([data_dir, p, url, sender] {
        send(data_dir, p, url, sender, now_unix());
        std::lock_guard lk(g_sends_lock);
        g_sends--;
        g_sends_cv.notify_all();
    }).detach();
}

void wait_sends_at_exit() {
    if (!wait_sends(5)) log("crash report: the program ends during a send");
}

bool wait_sends(double seconds) {
    std::unique_lock lk(g_sends_lock);
    return g_sends_cv.wait_for(lk, std::chrono::duration<double>(seconds), [] { return g_sends == 0; });
}

}  // namespace nx::crash_report
