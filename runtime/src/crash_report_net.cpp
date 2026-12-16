// Crash reports (crash_report.h): the address they go to and the HTTPS client that posts them. Only the game and the
// launcher build this file; the tests use a fake Sender and never reach it.
//
// NX_CRASH_REPORT_URL (CMakeLists.txt) is a Discord webhook, given at configure time by the release build (a GitHub
// secret) and never kept in the source. Empty, as in every build of a checkout: enabled() is false and nothing asks,
// shows a setting or sends. The address is the channel's key: it is never logged, shown or put in an error.
#include "crash_report.h"

#include "rustendo_http.h"

#ifndef NX_CRASH_REPORT_URL
#define NX_CRASH_REPORT_URL ""
#endif

namespace nx::crash_report {

const std::string& url() {
    static const std::string u = [] {
        std::string s = NX_CRASH_REPORT_URL;
        return s.rfind("https://", 0) == 0 ? s : std::string();  // https alone: the report crosses the internet
    }();
    return u;
}

bool enabled() { return !url().empty(); }

Sender https_sender() {
    return [](const std::string& address, const std::string& content_type, const std::string& body) {
        // 30 s at most, on the sender's own thread; the address handed to curl in a file (rustendo_http.cpp).
        const rustendo::HttpResponse r = rustendo::http_request("POST", address, {}, body, content_type, 30, true);
        SendResult s;
        s.status = r.status;
        if (r.status == 0) s.error = "no answer";  // rustendo_http's own text names Rustendo
        return s;
    };
}

}  // namespace nx::crash_report
