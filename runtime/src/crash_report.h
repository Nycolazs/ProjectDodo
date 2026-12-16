// Crash reports, opt-in (README "Crash reports"): after a crash, a fatal error or a GPU hang, the next start asks the
// player whether to send a short report to the developers (a private Discord channel, through a webhook).
//
// The pieces, shared by the game (the settings screen asks, ui/settings.cpp) and the launcher (launcher/pages.cpp):
//   - at the crash, the log's first CRASH / FATAL / "GPU hang" line writes a marker (signature, time, version, which
//     log) into the data folder: note_line, from loader.cpp's log();
//   - at the next start, check() reads it and decides (crash.report in config.ini: ask, always or never; at most
//     kMaxPerDay reports a day) and builds the report: version, system, GPU, the [video] settings, the crash's lines
//     and the end of the log that holds it, scrubbed of anything personal (scrub) and kept under kMaxReportBytes;
//   - send() stores the report beside the marker, posts it (multipart/form-data: a short embed and the report as a
//     .txt) with the Sender it is given, and removes the marker; a failed send keeps it for one more try, which sends
//     the stored report; a send the program's end cut short may have arrived and is never sent again.
// Nothing here knows the address: crash_report_net.cpp holds it (NX_CRASH_REPORT_URL, empty: the feature is inert)
// and the HTTPS client. Tests use a fake Sender and never the network.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nx::crash_report {

constexpr const char* kConfigKey = "crash.report";      // config.ini: [crash] report = ask | always | never
constexpr const char* kMarkerFile = "crash_report.marker";  // in the data folder
constexpr const char* kSentFile = "crash_report.sent";      // when the last reports went (unix seconds, one a line)
// The report as the player saw it, written when it is sent: a retry sends these, never a report built again.
constexpr const char* kTextFile = "crash_report.txt";
constexpr const char* kPayloadFile = "crash_report.json";
constexpr int kMaxPerDay = 5;           // reports sent in any 24 hours
constexpr int kMaxAttempts = 2;         // a failed send is tried once more, at the next start
constexpr int kSendSeconds = 30;        // the post's time limit
// A send claimed this long ago that never said how it ended (the program was closed during it): it may have arrived,
// so it is dropped, never sent again. Younger: another program is sending it now.
constexpr int64_t kSendingStale = 2 * kSendSeconds;
constexpr size_t kLogLines = 400;
constexpr size_t kMaxReportBytes = 1000 * 1000;
constexpr size_t kMaxEmbedChars = 1500;
constexpr const char* kReportFileName = "crash-report.txt";

enum class Policy { Ask, Always, Never };
Policy parse_policy(std::string_view value);  // "always", "never"; anything else (empty too) is Ask
const char* policy_name(Policy p);

// ---- the marker -------------------------------------------------------------------------------------------------

struct Marker {
    std::string kind;       // crash, fatal or gpu_hang
    std::string signature;  // the log line that said so
    std::string version;    // of the game that crashed
    std::string log;        // the log file it was written to (this machine's path: never sent)
    int64_t time = 0;       // unix seconds
    int attempts = 0;       // sends tried
    int64_t sending = 0;    // a send in progress since then (0: none)
    bool consent = false;   // the player said Send: a retry needs no question
};
std::string format_marker(const Marker& m);
bool parse_marker(const std::string& text, Marker& out);
// The kind of crash a log line reports ("crash", "fatal", "gpu_hang"), nullptr when it reports none.
const char* crash_kind(const char* line);

// loader.cpp: arm when the log opens (enabled: an address is compiled in), then every log line goes to note_line,
// which writes the marker at the first crash line of the process. Only C file calls after arm: it runs in the crash
// handler.
void arm(const std::string& data_dir, const std::string& log_path, const char* version, bool enabled);
void note_line(const char* line);

// ---- privacy ----------------------------------------------------------------------------------------------------

struct ScrubContext {
    std::vector<std::string> homes;  // home folders ("/home/alice", "C:\\Users\\Alice")
    std::vector<std::string> users;  // user names ("alice")
    // Names known to this game folder and what replaces them: islands (<island>), players (<player>), the Rustendo
    // account (<user>). Replaced wherever they stand, whatever line prints them.
    std::vector<std::pair<std::string, std::string>> names;
};
ScrubContext scrub_context_from_env();  // HOME, USERPROFILE, USER, USERNAME, LOGNAME
// The names the game folder knows, added to ctx.names: the players' nicknames (users.txt), the islands' names (the
// saves' landname.dat, the backup folders under user/backups), the Rustendo account's user name. Read here only to be
// taken out; none of these files is ever sent.
void collect_names(const std::string& data_dir, ScrubContext& ctx);
// The text with the user's name in paths (and alone) as <user>, e-mail addresses, IP addresses, Dodo Codes and
// friend codes replaced, long hex dumps shortened, and the lines that may carry names (Discord Rich Presence, the
// island's, the players', accounts') dropped or with the name replaced.
std::string scrub(const std::string& text, const ScrubContext& ctx);

// ---- the report -------------------------------------------------------------------------------------------------

struct SystemInfo {
    std::string platform, os, cpu;
};
SystemInfo system_info();  // this machine's

struct ReportInput {
    Marker marker;
    SystemInfo system;
    std::string config_ini;  // the data folder's config.ini (only its [video] part is used)
    std::string log_name;    // "nx.log.prev"
    std::string log_text;    // the log that holds the crash (or its end)
};
struct Report {
    std::string text;        // the attachment, scrubbed, at most kMaxReportBytes
    std::string summary;     // the embed's text, scrubbed, at most kMaxEmbedChars
    std::string payload_json;
};
Report build_report(const ReportInput& in, const ScrubContext& ctx);
std::string video_settings(const std::string& config_ini);  // "video.key = value" lines
std::string utf8_cut(const std::string& s, size_t max_bytes);  // at most max_bytes, never inside a character
std::string valid_utf8(const std::string& s);                  // invalid bytes as '?': the JSON is always valid
// The log that holds the marker's crash: its own file, else the one the next start renamed to .prev. `name` gets the
// file's name; "" when neither has the crash line.
std::string read_crash_log(const Marker& m, std::string& name);

// ---- limits and decisions ---------------------------------------------------------------------------------------

std::vector<int64_t> parse_sent(const std::string& text);
int sent_in_last_day(const std::vector<int64_t>& times, int64_t now);

enum class Action { None, Ask, Send, Drop };
// enabled: an address is compiled in. in_progress: another process sends it now.
// maybe_delivered: a send was claimed and never said how it ended (dropped, never sent twice).
Action decide(bool enabled, Policy policy, bool has_marker, bool consented, bool in_progress, bool maybe_delivered,
              int sent_last_day);

// ---- sending ----------------------------------------------------------------------------------------------------

std::string multipart_body(const std::string& boundary, const std::string& payload_json, const std::string& file_name,
                           const std::string& file);
struct SendResult {
    int status = 0;     // HTTP status, 0: none came back
    std::string error;  // never holds the address
};
using Sender = std::function<SendResult(const std::string& url, const std::string& content_type, const std::string& body)>;

struct Pending {
    Action action = Action::None;
    Marker marker;
    Report report;  // for Ask and Send
};
// At start: the marker in data_dir, what to do with it (Drop: done here) and, to ask or send, the report (a retry: the
// one stored when the player said Send).
Pending check(const std::string& data_dir, Policy policy, bool enabled, int64_t now);
// The player's answer to Ask: Don't send removes the marker. (Send: send or send_async.)
void dismiss(const std::string& data_dir, const Marker& m);
// Posts the report (blocking): true when it was delivered. The marker is removed, or kept for one more try.
bool send(const std::string& data_dir, const Pending& p, const std::string& url, const Sender& sender, int64_t now);
// send() on a thread of its own; wait_sends gives running ones up to `seconds` to finish (a program about to exit).
void send_async(const std::string& data_dir, const Pending& p, const std::string& url, const Sender& sender);
bool wait_sends(double seconds);
// A program's normal end (not a crash): a report being sent gets up to 5 s more (platform exit_process).
void wait_sends_at_exit();

int64_t now_unix();

// crash_report_net.cpp (the game and the launcher; not the tests): the address compiled in and the HTTPS client.
bool enabled();
const std::string& url();
Sender https_sender();
// At start: the HTTPS client's temporary files that a program closed during a request left behind (rustendo_http).
void remove_stale_temp_files();

}  // namespace nx::crash_report
