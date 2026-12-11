// mf_netplay.cpp — Metroid Fusion PC online backend.
//
// Uses the uwucammie.com account system for sign-in (the same device-code
// flow the other Cammie games use) and a small HTTPS lobby + UDP relay for
// two-player co-op sessions. The shared recomp-net WebSocket backend is
// deliberately bypassed: this pin of recomp-net has no TLS client, while the
// account service is HTTPS.
//
// The launcher contract is still recomp-ui's RecompLauncherCNetplayCallbacks,
// so the existing lobby browser, sign-in page and seat table are reused.

#include "launcher_seam.h"
#include "multiplayer_launch.h"
#include "runtime.h"
#include "mini_json.h"
#include "mf_skin_pack.h"
#include "sha1.h"

#include <SDL.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <curl/curl.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gbarecomp_seam {
namespace {

using Clock = std::chrono::steady_clock;
namespace json = gbarecomp::json;
using json::Value;

constexpr const char* kDefaultApiBase = "https://uwucammie.com/api";
constexpr const char* kProject = "metroid-fusion";
constexpr const char* kVersion = "1.3.19";   // also the self-update version
constexpr int kMinPlayers = 2;
constexpr int kMaxPlayers = 4;

std::string api_base() {
    if (const char* e = std::getenv("MF_API_BASE"); e && *e) return e;
    return kDefaultApiBase;
}

// Optional per-request download progress (bytes received so far), set by the
// caller on its own thread around one http_request call.
thread_local void (*t_http_progress)(void* ctx, std::size_t bytes) = nullptr;
thread_local void* t_http_progress_ctx = nullptr;

struct HttpResponse {
    long status = 0;
    std::string body;
    std::string error;
    bool ok() const { return status >= 200 && status < 300; }
};

#if defined(_WIN32)
std::wstring wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

HttpResponse http_request(const std::string& method, const std::string& url,
                          const std::string& body, const std::string& bearer,
                          long timeout_seconds = 12, std::size_t max_bytes = SIZE_MAX) {
    HttpResponse out;
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    const std::wstring wurl = wide(url);
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &parts)) {
        out.error = "Invalid online URL";
        return out;
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    HINTERNET session = WinHttpOpen(L"MetroidFusionPC/1.0",
                                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        out.error = "Could not initialize WinHTTP";
        return out;
    }
    WinHttpSetTimeouts(session, 5000, 5000, timeout_seconds * 1000,
                       timeout_seconds * 1000);
    HINTERNET connection = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
    if (!connection) {
        WinHttpCloseHandle(session);
        out.error = "Could not reach uwucammie.com";
        return out;
    }
    const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    const std::wstring wmethod = wide(method);
    HINTERNET request = WinHttpOpenRequest(connection, wmethod.c_str(), path.c_str(),
                                           nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request) {
        WinHttpCloseHandle(connection);
        WinHttpCloseHandle(session);
        out.error = "Could not create the online request";
        return out;
    }
    std::wstring headers = L"Accept: application/json\r\n"
                           L"Content-Type: application/json\r\n"
                           L"Origin: https://uwucammie.com\r\n";
    if (!bearer.empty()) headers += L"Authorization: Bearer " + wide(bearer) + L"\r\n";
    WinHttpAddRequestHeaders(request, headers.c_str(), static_cast<DWORD>(-1),
                             WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    BOOL ok = WinHttpSendRequest(request,
                                 WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(),
                                 static_cast<DWORD>(body.size()),
                                 static_cast<DWORD>(body.size()), 0);
    if (ok) ok = WinHttpReceiveResponse(request, nullptr);
    if (ok) {
        DWORD status = 0, size = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                            WINHTTP_NO_HEADER_INDEX);
        out.status = static_cast<long>(status);
        DWORD available = 0;
        do {
            available = 0;
            if (!WinHttpQueryDataAvailable(request, &available) || available == 0) break;
            if (available > max_bytes - out.body.size()) {
                out.error = "Online response was too large";
                break;
            }
            std::string chunk(available, '\0');
            DWORD read = 0;
            if (!WinHttpReadData(request, chunk.data(), available, &read) || read == 0) break;
            chunk.resize(read);
            out.body += chunk;
            if (t_http_progress) t_http_progress(t_http_progress_ctx, out.body.size());
        } while (available > 0);
    } else {
        out.error = "Could not reach uwucammie.com";
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return out;
}
#else
struct ResponseBody {
    std::string& data;
    std::size_t max_bytes;
};

size_t write_body(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto& out = *static_cast<ResponseBody*>(userdata);
    const auto bytes = size * nmemb;
    if (bytes > out.max_bytes - out.data.size()) return 0;
    out.data.append(ptr, bytes);
    if (t_http_progress) t_http_progress(t_http_progress_ctx, out.data.size());
    return bytes;
}

void ensure_curl() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

HttpResponse http_request(const std::string& method, const std::string& url,
                          const std::string& body, const std::string& bearer,
                          long timeout_seconds = 12, std::size_t max_bytes = SIZE_MAX) {
    ensure_curl();
    HttpResponse out;
    CURL* curl = curl_easy_init();
    if (!curl) {
        out.error = "could not initialize HTTPS";
        return out;
    }
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Accept: application/json");
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "User-Agent: MetroidFusionPC/1.0");
    // The uwucammie site rejects state-changing requests without its Origin.
    headers = curl_slist_append(headers, "Origin: https://uwucammie.com");
    std::string auth;
    if (!bearer.empty()) {
        auth = "Authorization: Bearer " + bearer;
        headers = curl_slist_append(headers, auth.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_body);
    ResponseBody destination{out.body, max_bytes};
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &destination);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_seconds);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    if (method == "POST") {
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
    }
    const CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) out.error = curl_easy_strerror(rc);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &out.status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return out;
}
#endif

std::string quote(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    out.push_back('"');
    return out;
}

std::string error_from(const HttpResponse& r) {
    if (!r.error.empty()) return r.error;
    Value v;
    std::string parse_error;
    if (json::parse(r.body, v, &parse_error)) {
        std::string e = v.str("error");
        if (e.empty()) e = v.str("reason");
        if (e.empty()) e = v.str("message");
        if (!e.empty()) return e;
    }
    if (r.status == 401) return "Sign in with uwucammie to play online";
    if (r.status == 404) return "The online service is unavailable";
    if (r.status == 0) return "Could not reach uwucammie.com";
    return "Online request failed (" + std::to_string(r.status) + ")";
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string(std::istreambuf_iterator<char>(in), {});
}

void write_file(const std::filesystem::path& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (out) out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

struct Member {
    int slot = 0;
    std::string name;
    std::string account;
    bool ready = false;
    bool host = false;
    bool has_skin = false;
    // What the player will boot, as sent to the lobby (empty from older
    // launchers or servers that do not relay it).
    std::string rom;     // SHA-1 of the selected ROM file
    std::string build;   // exact game build (netplay build identity)
    int rtt = -1;        // the player's own round trip to the relay, ms
};

struct LobbyRoom {
    std::string id;
    std::string code;
    std::string name;
    std::string host;
    std::string relay;
    std::string rom;     // what the host boots (empty from older servers)
    std::string build;
    int players = 0;
    int max_slots = 2;
    int host_rtt = -1;
    bool is_private = false;
};

// Measures this machine's round trip to the room relay. The relay echoes
// "MFPING" datagrams without seating them, so this probe socket never takes
// a player's slot. Each player reports its own figure to the lobby, and the
// ping shown for another player is the sum: the path a link packet takes.
class RelayPinger {
public:
    // hostport "" pauses probing. A new target forgets old samples.
    void set_target(const std::string& hostport) {
        std::lock_guard<std::mutex> lock(mu_);
        last_wanted_ms_ = now();
        if (hostport == target_) return;
        target_ = hostport;
        ++generation_;
        rtt_.store(-1);
        if (!thread_started_ && !target_.empty()) {
            thread_started_ = true;
            // Detached and never destroyed: process exit must not wait on a
            // probe stuck resolving a host name.
            std::thread([this] { run(); }).detach();
        }
        cv_.notify_all();
    }
    int rtt() const { return rtt_.load(); }

private:
    static long long now() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   Clock::now().time_since_epoch()).count();
    }

#if defined(_WIN32)
    using Socket = SOCKET;
    static constexpr Socket kBad = INVALID_SOCKET;
    static void close_socket(Socket s) { closesocket(s); }
#else
    using Socket = int;
    static constexpr Socket kBad = -1;
    static void close_socket(Socket s) { close(s); }
#endif

    // One echo; returns ms or -1.
    static int probe(const std::string& hostport, uint32_t sequence) {
        const std::size_t colon = hostport.rfind(':');
        if (colon == std::string::npos) return -1;
        const std::string host = hostport.substr(0, colon);
        const std::string port = hostport.substr(colon + 1);
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* found = nullptr;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0 || !found) return -1;
        int result = -1;
        const Socket s = socket(found->ai_family, found->ai_socktype, found->ai_protocol);
        if (s != kBad) {
            char packet[16] = {'M', 'F', 'P', 'I', 'N', 'G'};
            std::memcpy(packet + 6, &sequence, sizeof(sequence));
            const auto sent = Clock::now();
            if (static_cast<long>(sendto(s, packet, sizeof(packet), 0, found->ai_addr,
                                         static_cast<int>(found->ai_addrlen))) ==
                static_cast<long>(sizeof(packet))) {
                for (;;) {
                    const auto waited = std::chrono::duration_cast<std::chrono::microseconds>(
                        Clock::now() - sent).count();
                    if (waited >= 1000000) break;
                    fd_set read_set;
                    FD_ZERO(&read_set);
                    FD_SET(s, &read_set);
                    timeval timeout{0, static_cast<long>(1000000 - waited)};
                    if (select(static_cast<int>(s) + 1, &read_set, nullptr, nullptr, &timeout) <= 0)
                        break;
                    char reply[64];
                    const long n = static_cast<long>(recv(s, reply, sizeof(reply), 0));
                    if (n == static_cast<long>(sizeof(packet)) && std::memcmp(reply, packet, sizeof(packet)) == 0) {
                        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                            Clock::now() - sent).count();
                        result = static_cast<int>((us + 500) / 1000);
                        break;
                    }
                    if (n < 0) break;
                }
            }
            close_socket(s);
        }
        freeaddrinfo(found);
        return result;
    }

    void run() {
#if defined(_WIN32)
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return;
#endif
        std::array<int, 5> samples{};
        std::size_t count = 0, next = 0;
        uint64_t seen_generation = 0;
        uint32_t sequence = 0;
        int misses = 0;
        for (;;) {
            std::string target;
            {
                std::unique_lock<std::mutex> lock(mu_);
                // Probe only while a netplay page keeps asking for it.
                cv_.wait_for(lock, std::chrono::milliseconds(count < 3 ? 300 : 2000));
                if (target_.empty() || now() - last_wanted_ms_ > 3000) continue;
                target = target_;
                if (generation_ != seen_generation) {
                    seen_generation = generation_;
                    count = next = 0;
                    misses = 0;
                }
            }
            const int ms = probe(target, ++sequence);
            std::lock_guard<std::mutex> lock(mu_);
            if (generation_ != seen_generation) continue;
            if (ms < 0) {
                if (++misses >= 3) rtt_.store(-1);  // relay gone or blocked
                continue;
            }
            misses = 0;
            samples[next] = ms;
            next = (next + 1) % samples.size();
            count = std::min(count + 1, samples.size());
            std::array<int, 5> sorted = samples;
            std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(count));
            rtt_.store(sorted[count / 2]);  // median ignores one-off spikes
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::string target_;
    uint64_t generation_ = 0;
    long long last_wanted_ms_ = 0;
    bool thread_started_ = false;
    std::atomic<int> rtt_{-1};
};

RelayPinger& pinger() {
    static RelayPinger* instance = new RelayPinger();  // intentionally leaked
    return *instance;
}

// Round trip between this player and another through the relay, or -1.
int pair_latency(int other_rtt) {
    const int mine = pinger().rtt();
    return mine >= 0 && other_rtt >= 0 ? mine + other_rtt : -1;
}

struct State {
    std::filesystem::path directory;
    std::filesystem::path store_path;
    std::string local_name = "Player";
    std::string account_name;
    std::string account_id;

    std::string session_id;
    std::string session_secret;
    std::string token;
    long long token_expires = 0;

    // device-code login
    bool login_pending = false;
    std::string device_id;
    std::string device_secret;
    std::string user_code;
    std::string verification_uri;
    long long poll_after = 0;
    int poll_interval = 2;
    int account_state = RECOMP_LAUNCHER_ACCOUNT_GUEST;
    std::string account_error;

    // lobby
    bool in_room = false;
    bool host = false;
    bool is_private = false;
    uint32_t host_game_options = 0;  // pre-create host selection (all off by default)
    uint32_t room_game_options = 0;  // active room's agreed multiplayer options
    int seat = 0;
    int max_slots = kMinPlayers;
    std::string code;
    std::string room_name;
    std::string relay;
    uint32_t session = 0;
    std::string bind_endpoint;
    bool started = false;
    bool local_coop = false;          // loopback launch armed by the launcher button
    bool local_coop_spawned = false;  // peer window already spawned for it
    unsigned local_port = 0;
    uint32_t local_session = 0;
    std::string local_rom_path;   // host's selected ROM (pinned for the peer)
    std::string local_bios_path;  // host's selected BIOS (pinned for the peer)
    bool local_ready = false;
    bool auto_ready_sent = false;
    bool launch_pending = false;
    std::vector<Member> members;
    std::string build;              // this game's netplay build identity
    std::string mismatch_warned;    // last lobby mismatch reported to the player
    std::string last_error;
    std::string lobby_url = "uwucammie.com";
    long long next_poll_ms = 0;
    long long next_list_ms = 0;
    std::vector<LobbyRoom> rooms;
    // The lobby server reports ping fields, so its relays echo ping probes.
    // An older relay would seat the probe socket as a player instead, so
    // nothing is probed until the server shows it knows about pings.
    bool server_echoes_ping = false;

    RecompLauncherCNetplayCallbacks callbacks{};
};

State g;

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               Clock::now().time_since_epoch())
        .count();
}

void save_store() {
    std::string s = "{\n";
    s += "  \"session_id\": " + quote(g.session_id) + ",\n";
    s += "  \"session_secret\": " + quote(g.session_secret) + ",\n";
    s += "  \"account_name\": " + quote(g.account_name) + ",\n";
    s += "  \"account_id\": " + quote(g.account_id) + ",\n";
    s += "  \"local_name\": " + quote(g.local_name) + ",\n";
    s += "  \"token\": " + quote(g.token) + ",\n";
    s += "  \"token_expires\": " + std::to_string(g.token_expires) + "\n";
    s += "}\n";
    write_file(g.store_path, s);
}

void load_store() {
    const std::string text = read_file(g.store_path);
    if (text.empty()) return;
    Value v;
    std::string err;
    if (!json::parse(text, v, &err)) return;
    g.session_id = v.str("session_id");
    g.session_secret = v.str("session_secret");
    g.account_name = v.str("account_name");
    g.account_id = v.str("account_id");
    g.local_name = v.str("local_name", "Player");
    g.token = v.str("token");
    g.token_expires = v.integer("token_expires", 0);
    if (g.token.empty() || g.token_expires <= std::time(nullptr)) g.token.clear();
    if (!g.session_id.empty() && !g.session_secret.empty())
        g.account_state = RECOMP_LAUNCHER_ACCOUNT_WAITING;
}

bool authenticate_session() {
    if (g.session_id.empty() || g.session_secret.empty()) return false;
    const std::string body =
        "{\"project\":" + quote(kProject) + ",\"session_id\":" +
        quote(g.session_id) + ",\"session_secret\":" + quote(g.session_secret) + "}";
    const HttpResponse r =
        http_request("POST", api_base() + "/mf/auth", body, {});
    if (!r.ok()) {
        if (r.status == 401) {
            g.account_state = RECOMP_LAUNCHER_ACCOUNT_GUEST;
            g.account_name.clear();
            g.account_id.clear();
            g.session_id.clear();
            g.session_secret.clear();
            g.token.clear();
            save_store();
        } else {
            g.account_state = RECOMP_LAUNCHER_ACCOUNT_FAILED;
            g.account_error = error_from(r);
        }
        return false;
    }
    Value v;
    std::string err;
    if (!json::parse(r.body, v, &err)) {
        g.account_state = RECOMP_LAUNCHER_ACCOUNT_FAILED;
        g.account_error = "Bad response from uwucammie.com";
        return false;
    }
    g.token = v.str("token");
    g.token_expires = v.integer("expires", 0);
    g.account_name = v.str("name", g.account_name);
    g.account_id = v.str("account_id", g.account_id);
    g.account_state = g.token.empty() ? RECOMP_LAUNCHER_ACCOUNT_GUEST
                                      : RECOMP_LAUNCHER_ACCOUNT_SIGNED_IN;
    g.account_error.clear();
    save_store();
    return !g.token.empty();
}

bool ensure_token() {
    if (!g.token.empty() && g.token_expires > std::time(nullptr)) return true;
    if (authenticate_session()) return true;
    if (g.account_state == RECOMP_LAUNCHER_ACCOUNT_GUEST)
        g.last_error = "Sign in with uwucammie to play online";
    else if (!g.account_error.empty())
        g.last_error = g.account_error;
    return false;
}

// A lobby token is in-memory on the site, so a site restart invalidates it
// before its wall-clock expiry. Retry a 401 once with the stored long-lived
// game session, then continue with the new token.
HttpResponse mf_api_request(const std::string& method, const std::string& path,
                            const std::string& body, long timeout_seconds = 12, std::size_t max_bytes = SIZE_MAX) {
    if (!ensure_token()) return {};
    const std::string url = api_base() + path;
    HttpResponse response = http_request(method, url, body, g.token, timeout_seconds, max_bytes);
    if (response.status == 401 && !g.session_id.empty()) {
        g.token.clear();
        g.token_expires = 0;
        if (authenticate_session())
            response = http_request(method, url, body, g.token, timeout_seconds, max_bytes);
    }
    return response;
}

void parse_members(const Value& v, bool is_host, int local_seat) {
    g.members.clear();
    const Value* arr = v.get("members");
    if (!arr || !arr->is_array()) return;
    for (const auto& row : arr->array) {
        Member m;
        m.slot = static_cast<int>(row.integer("seat", 0));
        m.name = row.str("name", "Player");
        m.account = row.str("account", "");
        m.ready = row.flag("ready", false);
        m.has_skin = row.flag("samus_skin", false);
        m.rom = row.str("rom", "");
        m.build = row.str("build", "");
        m.rtt = static_cast<int>(row.integer("rtt", -1));
        if (row.get("rtt")) g.server_echoes_ping = true;
        m.host = row.flag("host", false) || m.slot == 0;
        g.members.push_back(std::move(m));
    }
    std::sort(g.members.begin(), g.members.end(),
              [](const Member& a, const Member& b) { return a.slot < b.slot; });
    // Keep a stable local entry even before the first status poll.
    if (g.members.empty()) {
        Member m;
        m.slot = local_seat;
        m.name = g.account_name.empty() ? g.local_name : g.account_name;
        m.host = is_host;
        m.ready = g.local_ready;
        g.members.push_back(m);
    }
    for (auto& m : g.members)
        if (m.slot == local_seat) g.local_ready = m.ready;
}

bool poll_room() {
    if (!g.in_room) return false;
    std::string path = "/mf/lobby/room?code=" + g.code;
    if (const int rtt = pinger().rtt(); rtt >= 0) path += "&rtt=" + std::to_string(rtt);
    const HttpResponse r = mf_api_request("GET", path, {}, 8);
    if (!r.ok()) {
        g.last_error = error_from(r);
        if (r.status == 404) g.in_room = false;
        return false;
    }
    Value v;
    std::string err;
    if (!json::parse(r.body, v, &err)) return false;
    g.started = v.flag("started", false);
    g.is_private = v.flag("private", g.is_private);
    {
        uint32_t opts = 0;
        if (v.flag("healthlink", (g.room_game_options & 1u) != 0)) opts |= 1u;
        if (v.flag("deathlink", (g.room_game_options & 2u) != 0)) opts |= 2u;
        if (v.flag("instant_pickups", (g.room_game_options & 4u) != 0)) opts |= 4u;
        g.room_game_options = opts;
    }
    g.relay = v.str("relay", g.relay);
    g.room_name = v.str("name", g.room_name);
    g.session = static_cast<uint32_t>(v.integer("session_id", g.session));
    if (g.session == 0) g.session = 1;
    g.max_slots = std::clamp(static_cast<int>(v.integer("max_slots", g.max_slots)),
                             kMinPlayers, kMaxPlayers);
    // The server compacts wire seats when the host starts.
    g.seat = std::clamp(static_cast<int>(v.integer("seat", g.seat)), 0, kMaxPlayers - 1);
    parse_members(v, g.host, g.seat);
    if (g.started) g.launch_pending = true;
    return true;
}

int cb_account_available(void*) { return 1; }

int cb_account_login_begin(void*) {
    if (g.account_state == RECOMP_LAUNCHER_ACCOUNT_SIGNED_IN) return 0;
    const std::string body =
        "{\"project\":" + quote(kProject) + ",\"version\":" + quote(kVersion) + "}";
    const HttpResponse r = http_request("POST", api_base() + "/game-auth/start", body, {});
    if (!r.ok()) {
        g.account_state = RECOMP_LAUNCHER_ACCOUNT_FAILED;
        g.account_error = error_from(r);
        return -1;
    }
    Value v;
    std::string err;
    if (!json::parse(r.body, v, &err)) {
        g.account_state = RECOMP_LAUNCHER_ACCOUNT_FAILED;
        g.account_error = "Bad response from uwucammie.com";
        return -1;
    }
    g.device_id = v.str("device_id");
    g.device_secret = v.str("device_secret");
    g.user_code = v.str("user_code");
    g.verification_uri = v.str("verification_uri");
    g.poll_interval = std::max(2, static_cast<int>(v.integer("interval", 2)));
    g.poll_after = now_ms();
    g.login_pending = true;
    g.account_state = RECOMP_LAUNCHER_ACCOUNT_WAITING;
    g.account_error.clear();
    if (!g.verification_uri.empty()) SDL_OpenURL(g.verification_uri.c_str());
    return 0;
}

int cb_account_state(void*) { return g.account_state; }
const char* cb_account_handle(void*) {
    return g.account_name.empty() ? g.local_name.c_str() : g.account_name.c_str();
}
const char* cb_account_username(void*) {
    return g.account_name.empty() ? "" : g.account_name.c_str();
}
const char* cb_account_error(void*) { return g.account_error.c_str(); }

int cb_account_sign_out(void*) {
    g.login_pending = false;
    g.session_id.clear();
    g.session_secret.clear();
    g.token.clear();
    g.account_name.clear();
    g.account_id.clear();
    g.account_state = RECOMP_LAUNCHER_ACCOUNT_GUEST;
    g.account_error.clear();
    save_store();
    return 0;
}

int cb_account_set_handle(void*, const char* handle) {
    if (handle && *handle) {
        g.local_name = handle;
        save_store();
    }
    return 0;
}

void pump_login() {
    if (!g.login_pending) return;
    const long long now = now_ms();
    if (now < g.poll_after) return;
    g.poll_after = now + g.poll_interval * 1000LL;
    const std::string body =
        "{\"device_id\":" + quote(g.device_id) + ",\"device_secret\":" +
        quote(g.device_secret) + "}";
    const HttpResponse r = http_request("POST", api_base() + "/game-auth/poll", body, {}, 8);
    if (r.status == 401) {
        // Not approved yet is 200 {"status":"pending"}; 401 means the attempt
        // expired or was already consumed.
        g.login_pending = false;
        g.account_state = RECOMP_LAUNCHER_ACCOUNT_FAILED;
        g.account_error = error_from(r);
        return;
    }
    if (!r.ok()) {
        g.account_error = error_from(r);
        return;
    }
    Value v;
    std::string err;
    if (!json::parse(r.body, v, &err)) return;
    if (v.str("status") == "pending") return;
    if (v.str("status") != "approved") return;
    g.session_id = v.str("session_id");
    g.session_secret = v.str("session_secret");
    g.account_name = v.str("name", "Player");
    g.account_id = v.str("account_id");
    g.login_pending = false;
    if (authenticate_session()) {
        g.account_state = RECOMP_LAUNCHER_ACCOUNT_SIGNED_IN;
        g.account_error.clear();
    } else {
        g.account_state = RECOMP_LAUNCHER_ACCOUNT_FAILED;
        if (g.account_error.empty()) g.account_error = "Could not finish sign-in";
    }
}

const char* cb_default_url(void*) { return g.lobby_url.c_str(); }
void cb_set_url(void*, const char* url) {
    if (url && *url) g.lobby_url = url;
}
// ---- Same ROM / same build check --------------------------------------------
// Co-op needs byte-identical ROM files and the same game build. The match
// itself verifies both, but only after launch; sharing them in the lobby lets
// the launcher name the player who differs before anyone starts.
struct RomHashCache {
    std::string path;
    std::uintmax_t size = 0;
    long long mtime = 0;
    std::string sha1;
};
RomHashCache g_rom_hash;

std::string selected_rom_path() {
    std::ifstream cfg(g.directory / "rom.cfg");
    std::string line;
    if (cfg && std::getline(cfg, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) {
            std::filesystem::path path(line);
            return (path.is_absolute() ? path : g.directory / path).string();
        }
    }
    return (g.directory / "Metroid Fusion (USA).gba").string();
}

const std::string& local_rom_sha1() {
    const std::string path = selected_rom_path();
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec || size == 0 || size > 64u * 1024u * 1024u) {
        g_rom_hash = RomHashCache{};
        return g_rom_hash.sha1;
    }
    const auto stamp = std::filesystem::last_write_time(path, ec);
    const long long mtime = ec ? 0 : static_cast<long long>(stamp.time_since_epoch().count());
    if (path == g_rom_hash.path && size == g_rom_hash.size && mtime == g_rom_hash.mtime)
        return g_rom_hash.sha1;
    g_rom_hash = RomHashCache{path, size, mtime, {}};
    std::ifstream in(path, std::ios::binary);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        g_rom_hash.sha1 = gba::sha1(bytes.data(), bytes.size()).hex();
    return g_rom_hash.sha1;
}

// ,"rom":"<sha1>","build":"<id>" for lobby requests (fields left out if unknown).
std::string identity_fields() {
    std::string out;
    if (const std::string& rom = local_rom_sha1(); !rom.empty())
        out += ",\"rom\":" + quote(rom);
    if (!g.build.empty()) out += ",\"build\":" + quote(g.build);
    return out;
}

enum class Mismatch { None, Build, Rom };
Mismatch member_mismatch(const Member& m) {
    if (m.slot == g.seat) return Mismatch::None;
    if (!m.build.empty() && !g.build.empty() && m.build != g.build) return Mismatch::Build;
    const std::string& rom = local_rom_sha1();
    if (!m.rom.empty() && !rom.empty() && m.rom != rom) return Mismatch::Rom;
    return Mismatch::None;
}

// A sentence naming the first player whose build or ROM differs, or "".
std::string lobby_mismatch_message() {
    for (const auto& m : g.members) {
        const Mismatch kind = member_mismatch(m);
        const std::string who = m.name.empty() ? "Another player" : m.name;
        if (kind == Mismatch::Build)
            return who + " has a different version of the game. Install the same "
                   "version on every PC.";
        if (kind == Mismatch::Rom)
            return who + "'s ROM file is different from yours. Everyone needs the same .gba "
                   "file (for a randomizer seed, share one exported file).";
    }
    return {};
}

int compat_of(Mismatch kind) {
    return kind == Mismatch::Build ? RECOMP_LAUNCHER_COMPAT_BUILD
         : kind == Mismatch::Rom ? RECOMP_LAUNCHER_COMPAT_ROM : RECOMP_LAUNCHER_COMPAT_SAME;
}

int cb_connect(void*) { return ensure_token() ? 0 : -1; }
int cb_connected(void*) {
    return g.account_state == RECOMP_LAUNCHER_ACCOUNT_SIGNED_IN ? 1 : 0;
}
int cb_connecting(void*) { return 0; }
int cb_set_ready(void*, int ready);

void cb_pump(void*) {
    // In a room, time the room's relay. While browsing, every room's relay
    // runs on the same server, so the first one stands in for all of them.
    pinger().set_target(!g.server_echoes_ping ? std::string()
                        : g.in_room ? (g.started ? std::string() : g.relay)
                        : g.rooms.empty() ? std::string() : g.rooms.front().relay);
    pump_login();
    if (g.account_state == RECOMP_LAUNCHER_ACCOUNT_WAITING && !g.login_pending &&
        !g.session_id.empty()) {
        authenticate_session();
    }
    if (g.in_room && now_ms() >= g.next_poll_ms) {
        g.next_poll_ms = now_ms() + 1000;
        if (poll_room() && !g.host && !g.started && !g.local_ready &&
            !g.auto_ready_sent) {
            if (cb_set_ready(nullptr, 1) == 0) g.auto_ready_sent = true;
        }
        const std::string mismatch = g.started ? std::string() : lobby_mismatch_message();
        if (mismatch != g.mismatch_warned) {
            g.mismatch_warned = mismatch;
            if (!mismatch.empty()) g.last_error = mismatch;
        }
    }
}

void cb_set_player_name(void*, const char* name) {
    if (name && *name) {
        g.local_name = name;
        save_store();
    }
}
const char* cb_player_name(void*) {
    if (g.account_state == RECOMP_LAUNCHER_ACCOUNT_SIGNED_IN && !g.account_name.empty())
        return g.account_name.c_str();
    return g.local_name.c_str();
}

void cb_request_list(void*) {
    g.rooms.clear();
    const HttpResponse r = mf_api_request("GET", "/mf/lobby/list", {}, 8);
    if (!r.ok()) {
        g.last_error = error_from(r);
        return;
    }
    Value v;
    std::string err;
    if (!json::parse(r.body, v, &err)) return;
    const Value* arr = v.get("rooms");
    if (!arr || !arr->is_array()) return;
    for (const auto& row : arr->array) {
        LobbyRoom room;
        room.id = row.str("id");
        room.code = row.str("code");
        room.is_private = row.flag("private", false);
        room.name = row.str("name", "Metroid Fusion");
        room.host = row.str("host", "");
        room.relay = row.str("relay", "");
        room.host_rtt = static_cast<int>(row.integer("host_rtt", -1));
        if (row.get("host_rtt")) g.server_echoes_ping = true;
        room.rom = row.str("rom", "");
        room.build = row.str("build", "");
        room.players = static_cast<int>(row.integer("players", 1));
        room.max_slots = static_cast<int>(row.integer("max_slots", 2));
        if ((!room.code.empty() || !room.id.empty()) && room.players < room.max_slots)
            g.rooms.push_back(std::move(room));
    }
}
int cb_list_count(void*) { return static_cast<int>(g.rooms.size()); }
int cb_list_get(void*, int index, RecompLauncherCNetplayLobby* out) {
    if (!out || index < 0 || index >= static_cast<int>(g.rooms.size())) return 0;
    std::memset(out, 0, sizeof(*out));
    const auto& room = g.rooms[static_cast<std::size_t>(index)];
    if (room.is_private && !room.id.empty()) {
        std::snprintf(out->lobby_id, sizeof(out->lobby_id), "id:%s", room.id.c_str());
        out->has_password = 1;
    } else {
        std::snprintf(out->lobby_id, sizeof(out->lobby_id), "%s", room.code.c_str());
        out->has_password = room.is_private ? 1 : 0;
    }
    std::snprintf(out->name, sizeof(out->name), "%s", room.name.c_str());
    std::snprintf(out->game_name, sizeof(out->game_name), "Metroid Fusion");
    std::snprintf(out->game_version, sizeof(out->game_version), "%s", kVersion);
    out->player_count = room.players;
    out->max_slots = room.max_slots;
    std::snprintf(out->host_name, sizeof(out->host_name), "%s", room.host.c_str());
    Member host;
    host.slot = -1;
    host.rom = room.rom;
    host.build = room.build;
    out->compat = room.rom.empty() && room.build.empty() ? RECOMP_LAUNCHER_COMPAT_UNKNOWN
                                                          : compat_of(member_mismatch(host));
    out->latency_ms = pair_latency(room.host_rtt);
    return 1;
}

constexpr const char* kRelayBind = "0.0.0.0:0";

int cb_create(void*, const char* lobby_name, char* host_endpoint,
              const char* password, const RecompLauncherCSettings*, int lan_only,
              int max_slots) {
    const bool is_private = password && *password != '\0';
    if (lan_only) {
        g.last_error = "Use Online for Metroid Fusion link play";
        return -1;
    }
    if (!ensure_token()) return -1;
    max_slots = std::clamp(max_slots <= 0 ? kMinPlayers : max_slots,
                           kMinPlayers, kMaxPlayers);
    const std::string body =
        "{\"name\":" + quote(lobby_name && *lobby_name ? lobby_name : g.local_name) +
        ",\"max_slots\":" + std::to_string(max_slots) +
        ",\"private\":" + (is_private ? "true" : "false") +
        ",\"healthlink\":" + ((g.host_game_options & 1u) ? "true" : "false") +
        ",\"deathlink\":" + ((g.host_game_options & 2u) ? "true" : "false") +
        ",\"instant_pickups\":" + ((g.host_game_options & 4u) ? "true" : "false") +
        ",\"bind\":" + quote(kRelayBind) + ",\"version\":" + quote(kVersion) +
        identity_fields() + "}";
    const HttpResponse r = mf_api_request("POST", "/mf/lobby/create", body);
    if (!r.ok()) {
        g.last_error = error_from(r);
        return -1;
    }
    Value v;
    std::string err;
    if (!json::parse(r.body, v, &err)) {
        g.last_error = "Bad response from the lobby";
        return -1;
    }
    g.code = v.str("code");
    g.room_name = v.str("name");
    g.relay = v.str("relay");
    g.session = static_cast<uint32_t>(v.integer("session_id", 0));
    g.seat = static_cast<int>(v.integer("seat", 0));
    g.max_slots = std::clamp(static_cast<int>(v.integer("max_slots", max_slots)),
                             kMinPlayers, kMaxPlayers);
    g.host = true;
    g.is_private = v.flag("private", is_private);
    {
        uint32_t opts = 0;
        if (v.flag("healthlink", (g.host_game_options & 1u) != 0)) opts |= 1u;
        if (v.flag("deathlink", (g.host_game_options & 2u) != 0)) opts |= 2u;
        if (v.flag("instant_pickups", (g.host_game_options & 4u) != 0)) opts |= 4u;
        g.room_game_options = opts;
    }
    g.in_room = true;
    g.started = false;
    g.launch_pending = false;
    g.local_ready = false;
    g.auto_ready_sent = false;
    g.members.clear();
    g.bind_endpoint = kRelayBind;
    g.next_poll_ms = 0;
    if (g.code.empty() || g.relay.empty() || g.session == 0) {
        g.last_error = "The lobby returned an incomplete room";
        g.in_room = false;
        return -1;
    }
    if (host_endpoint) std::snprintf(host_endpoint, 64, "%s", g.relay.c_str());
    return 0;
}

std::string normalize_join_code(const char* raw) {
    std::string out;
    if (!raw) return out;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(raw); *p; ++p) {
        if (std::isalnum(*p)) {
            out.push_back(static_cast<char>(std::toupper(*p)));
            if (out.size() >= 8) break;
        }
    }
    return out;
}

int cb_join(void*, const char* lobby_id, const char* password, char* guest_bind) {
    if (!lobby_id || !*lobby_id) {
        g.last_error = "Enter a room code";
        return -1;
    }
    std::string body = "{";
    if (std::strncmp(lobby_id, "id:", 3) == 0) {
        const std::string room_id(lobby_id + 3);
        const std::string code = normalize_join_code(password);
        if (code.empty()) {
            g.last_error = "Enter the join code";
            return -2;
        }
        body += "\"room_id\":" + quote(room_id) + ",\"code\":" + quote(code);
    } else {
        const std::string code = normalize_join_code(lobby_id);
        if (code.empty()) {
            g.last_error = "Enter a room code";
            return -1;
        }
        body += "\"code\":" + quote(code);
    }
    body += ",\"name\":" + quote(g.account_name.empty() ? g.local_name : g.account_name) +
            ",\"bind\":" + quote(kRelayBind) + ",\"version\":" + quote(kVersion) +
            identity_fields() + "}";
    const HttpResponse r = mf_api_request("POST", "/mf/lobby/join", body);
    if (!r.ok()) {
        g.last_error = error_from(r);
        return r.status == 403 ? -2 : -1;
    }
    Value v;
    std::string err;
    if (!json::parse(r.body, v, &err)) {
        g.last_error = "Bad response from the lobby";
        return -1;
    }
    g.code = v.str("code");
    g.room_name = v.str("name");
    g.relay = v.str("relay");
    g.session = static_cast<uint32_t>(v.integer("session_id", 0));
    g.seat = std::clamp(static_cast<int>(v.integer("seat", 1)), 0, kMaxPlayers - 1);
    g.max_slots = std::clamp(static_cast<int>(v.integer("max_slots", kMinPlayers)),
                             kMinPlayers, kMaxPlayers);
    g.host = false;
    g.is_private = v.flag("private", false);
    {
        uint32_t opts = 0;
        if (v.flag("healthlink", false)) opts |= 1u;
        if (v.flag("deathlink", false)) opts |= 2u;
        if (v.flag("instant_pickups", false)) opts |= 4u;
        g.room_game_options = opts;
    }
    g.in_room = true;
    g.started = false;
    g.launch_pending = false;
    g.local_ready = false;
    g.auto_ready_sent = false;
    g.members.clear();
    g.bind_endpoint = kRelayBind;
    g.next_poll_ms = 0;
    if (g.code.empty() || g.relay.empty() || g.session == 0) {
        g.last_error = "The lobby returned an incomplete room";
        g.in_room = false;
        return -1;
    }
    if (guest_bind) std::snprintf(guest_bind, 64, "%s", kRelayBind);
    return 0;
}

int cb_leave(void*) {
    if (g.in_room) {
        const std::string body = "{\"code\":" + quote(g.code) + "}";
        (void)mf_api_request("POST", "/mf/lobby/leave", body, 5);
    }
    g.in_room = false;
    g.host = false;
    g.is_private = false;
    g.room_game_options = 0;
    g.started = false;
    g.launch_pending = false;
    g.local_ready = false;
    g.auto_ready_sent = false;
    g.members.clear();
    g.code.clear();
    g.room_name.clear();
    g.relay.clear();
    g.session = 0;
    g.max_slots = kMinPlayers;
    return 0;
}

int cb_in_lobby(void*) { return g.in_room ? 1 : 0; }
int cb_is_host(void*) { return g.host ? 1 : 0; }
int cb_member_count(void*) {
    return static_cast<int>(g.members.size());
}
int cb_member_get(void*, int index, RecompLauncherCNetplayMember* out) {
    if (!out || index < 0 || index >= static_cast<int>(g.members.size())) return 0;
    std::memset(out, 0, sizeof(*out));
    const auto& m = g.members[static_cast<std::size_t>(index)];
    out->slot = m.slot;
    const Mismatch kind = member_mismatch(m);
    // The lobby's ROM column (compat) says when this player's game differs.
    std::snprintf(out->display_name, sizeof(out->display_name), "%s", m.name.c_str());
    std::snprintf(out->account, sizeof(out->account), "%s", m.account.c_str());
    out->ready = m.ready ? 1 : 0;
    out->is_host = m.host ? 1 : 0;
    out->is_local = m.slot == g.seat ? 1 : 0;
    out->latency_ms = out->is_local ? -1 : pair_latency(m.rtt);
    out->compat = out->is_local || !m.rom.empty() || !m.build.empty()
                      ? compat_of(kind) : RECOMP_LAUNCHER_COMPAT_UNKNOWN;
    return 1;
}
int cb_move_member(void*, int, int) { return -1; }
int cb_local_ready(void*) { return g.local_ready ? 1 : 0; }
int cb_all_ready(void*) {
    if (g.members.size() < static_cast<std::size_t>(kMinPlayers)) return 0;
    if (g.members.size() > static_cast<std::size_t>(g.max_slots)) return 0;
    for (const auto& m : g.members)
        if (!m.ready) return 0;
    return 1;
}
int cb_set_ready(void*, int ready) {
    if (!g.in_room || !ensure_token()) return -1;
    std::string body =
        "{\"code\":" + quote(g.code) + ",\"ready\":" +
        (ready ? "true" : "false") + identity_fields();
    if (ready && !mf_local_skin_bytes().empty()) {
        constexpr char hex[] = "0123456789abcdef";
        body += ",\"samus_skin\":\"";
        body.reserve(body.size() + 2 * mf_local_skin_bytes().size() + 2);
        for (unsigned char byte : mf_local_skin_bytes()) {
            body.push_back(hex[byte >> 4]);
            body.push_back(hex[byte & 15]);
        }
        body.push_back('"');
    }
    body.push_back('}');
    const long timeout = mf_local_skin_bytes().size() > 65536 ? 20 : 8;
    const HttpResponse r = mf_api_request("POST", "/mf/lobby/ready", body, timeout);
    if (!r.ok()) {
        g.last_error = error_from(r);
        return -1;
    }
    g.local_ready = ready != 0;
    for (auto& m : g.members)
        if (m.slot == g.seat) m.ready = g.local_ready;
    return 0;
}
int cb_request_start(void*, const RecompLauncherCSettings*) {
    if (!g.in_room || !g.host) return -1;
    if (const std::string mismatch = lobby_mismatch_message(); !mismatch.empty()) {
        g.last_error = mismatch;
        return -1;
    }
    const std::string body = "{\"code\":" + quote(g.code) + "}";
    const HttpResponse r = mf_api_request("POST", "/mf/lobby/start", body);
    if (!r.ok()) {
        g.last_error = error_from(r);
        return -1;
    }
    Value room;
    std::string err;
    if (json::parse(r.body, room, &err) && room.flag("started", false)) {
        g.started = true;
        g.launch_pending = true;
        g.seat = std::clamp(static_cast<int>(room.integer("seat", g.seat)),
                            0, kMaxPlayers - 1);
        g.max_slots = std::clamp(static_cast<int>(room.integer("max_slots", g.max_slots)),
                                 kMinPlayers, kMaxPlayers);
        {
            uint32_t opts = 0;
            if (room.flag("healthlink", (g.room_game_options & 1u) != 0)) opts |= 1u;
            if (room.flag("deathlink", (g.room_game_options & 2u) != 0)) opts |= 2u;
            if (room.flag("instant_pickups", (g.room_game_options & 4u) != 0)) opts |= 4u;
            g.room_game_options = opts;
        }
        parse_members(room, g.host, g.seat);
    }
    // If the response was incomplete, confirm via the next room poll.
    g.next_poll_ms = 0;
    return 0;
}
int cb_launch_pending(void*) { return g.launch_pending ? 1 : 0; }
void cb_clear_launch_pending(void*) { g.launch_pending = false; }

std::filesystem::path self_executable_path() {
#if defined(_WIN32)
    char buf[1024] = {};
    const DWORD n = GetModuleFileNameA(nullptr, buf, sizeof(buf));
    if (n && n < sizeof(buf)) return buf;
#elif defined(__linux__)
    char buf[4096] = {};
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) return std::string(buf, static_cast<size_t>(n));
#endif
    return g.directory / "MetroidFusionPC.exe";
}

// Detached copy of this EXE as the local co-op peer window (seat 1).
// Paths are absolutized against the EXE directory (the child's working
// directory is not guaranteed), and the peer's stdout/stderr go to
// saves/local_coop_peer.log so a failed start is diagnosable.
bool spawn_local_coop_peer(unsigned port, std::uint32_t session) {
    const auto exe = self_executable_path();
    const auto exe_dir = exe.parent_path();
    auto absolutize = [&](const std::string& p) {
        std::filesystem::path path(p);
        if (path.is_relative()) path = exe_dir / path;
        std::error_code ec;
        auto abs = std::filesystem::absolute(path, ec);
        return ec ? path.string() : abs.string();
    };
    std::vector<std::string> argv = {
        exe.string(), "--window", "--save",
        absolutize("saves/local_coop_p2.sav"),
        "--netplay-bind", "127.0.0.1:" + std::to_string(port + 1),
        "--netplay-peer", "127.0.0.1:" + std::to_string(port),
        "--netplay-seat", "1",
        "--netplay-session", std::to_string(session),
        "--netplay-slots", "2",
        // Match-parameter parity: the handshake identity includes the
        // input delay, so the peer must use the host's fill_launch value.
        "--netplay-delay", "2",
        // Pin the peer to the host's exact files/options so the startup
        // identities match (the caches beside the EXE may resolve a
        // different ROM/BIOS than the launcher selection). Local co-op
        // always launches with game options 0 on both sides.
        "--netplay-game-options", "0",
        "--netplay-per-player-input",
    };
    if (!g.local_rom_path.empty()) {
        argv.push_back("--rom");
        argv.push_back(absolutize(g.local_rom_path));
    }
    if (!g.local_bios_path.empty()) {
        argv.push_back("--bios");
        argv.push_back(absolutize(g.local_bios_path));
    }
    const auto log_path = absolutize("saves/local_coop_peer.log");
    {
        std::error_code ec;
        std::filesystem::create_directories(
            std::filesystem::path(log_path).parent_path(), ec);
    }
#if defined(_WIN32)
    std::string cmd;
    for (const auto& a : argv) {
        if (!cmd.empty()) cmd += ' ';
        cmd += '"';
        for (char ch : a) {
            if (ch == '"') cmd += '\\';
            cmd += ch;
        }
        cmd += '"';
    }
    // No STARTF_USESTDHANDLES: a GUI parent's std handles are typically
    // NULL, and passing those through can kill the child at startup.
    // The peer redirects its own streams via MF_LOCAL_COOP_PEER_LOG.
    std::vector<char> env_block;
    if (LPSTR env = GetEnvironmentStringsA()) {
        // Copy every string in the block (each NUL-terminated, block
        // closed by an extra NUL), then append ours before the closer.
        for (const char* p = env; *p;) {
            const size_t len = std::strlen(p) + 1;
            env_block.insert(env_block.end(), p, p + len);
            p += len;
        }
        const std::string extra = "MF_LOCAL_COOP_PEER_LOG=" + log_path;
        env_block.insert(env_block.end(), extra.begin(), extra.end());
        env_block.push_back('\0');
        env_block.push_back('\0');
        FreeEnvironmentStringsA(env);
    }
    STARTUPINFOA si{};
    PROCESS_INFORMATION pi{};
    si.cb = sizeof(si);
    const bool ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0,
                                   env_block.empty() ? nullptr : env_block.data(),
                                   exe_dir.string().c_str(), &si, &pi) != 0;
    if (!ok) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    const pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        setenv("MF_LOCAL_COOP_PEER_LOG", log_path.c_str(), 1);
        std::vector<char*> cargv;
        for (auto& a : argv) cargv.push_back(a.data());
        cargv.push_back(nullptr);
        execv(cargv[0], cargv.data());
        _exit(127);
    }
    return true;
#endif
}

int cb_start_local_coop(void*, const char* rom_path, const char* bios_path) {
    g.local_coop = true;
    g.local_rom_path = rom_path ? rom_path : "";
    g.local_bios_path = bios_path ? bios_path : "";
    return 1;
}

int cb_fill_launch(void*, RecompLauncherCNetplayLaunch* out) {
    if (!out) return 0;
    if (g.local_coop && !g.in_room) {
        // Same-machine second window: host this loopback session (only
        // once), spawning the peer window as a side effect.
        if (!g.local_coop_spawned) {
            g.local_coop_spawned = true;
#if defined(_WIN32)
            const auto pid = static_cast<unsigned>(GetCurrentProcessId());
#else
            const auto pid = static_cast<unsigned>(getpid());
#endif
            g.local_port = 21000u + (pid % 15000u) * 2u;
            g.local_session =
                (pid * 2654435761u) ^ static_cast<std::uint32_t>(std::time(nullptr));
            if (!g.local_session) g.local_session = 1;
            if (!spawn_local_coop_peer(g.local_port, g.local_session)) {
                g.last_error = "Could not start the second window";
                return 0;
            }
            std::fprintf(stderr, "[mf] local co-op: hosting on 127.0.0.1:%u\n",
                         g.local_port);
        }
        std::memset(out, 0, sizeof(*out));
        out->enabled = 1;
        out->local_slot = 0;
        out->input_player = -1;
        std::snprintf(out->bind_hostport, sizeof(out->bind_hostport),
                      "127.0.0.1:%u", g.local_port);
        std::snprintf(out->peer_hostport, sizeof(out->peer_hostport),
                      "127.0.0.1:%u", g.local_port + 1);
        out->session_id = g.local_session;
        out->input_delay = 2;
        out->input_prediction = 6;
        out->max_slots = 2;
        out->player_count = 2;
        out->occupied_mask = 3;
        out->rollback = 1;
        out->slot_port_valid = 1;
        out->slot_port[0] = 0;
        out->slot_port[1] = 1;
        out->local_coop_per_player_input = 1;
#if defined(RECOMP_LAUNCHER_HAS_GAME_OPTIONS)
        out->game_options = 0;
#endif
        {
            std::ofstream host_log(g.directory / "saves" / "local_coop_host.log",
                                   std::ios::app);
            host_log << "local launch port=" << g.local_port
                     << " session=" << g.local_session
                     << " slot_port=" << out->slot_port[0] << "," << out->slot_port[1]
                     << " host_game_options=" << g.host_game_options << "\n";
        }
        return 1;
    }
    if (!g.in_room || !g.started) return 0;
    std::memset(out, 0, sizeof(*out));
    out->enabled = 1;
    out->local_slot = g.seat;
    out->input_player = -1;
    std::snprintf(out->bind_hostport, sizeof(out->bind_hostport), "%s", g.bind_endpoint.c_str());
    std::snprintf(out->peer_hostport, sizeof(out->peer_hostport), "%s", g.relay.c_str());
    out->session_id = g.session;
    out->input_delay = 6;
    out->input_prediction = 6;
    // Seed the match's adaptive input delay with the slowest measured path.
    int round_trip = -1;
    for (const auto& m : g.members)
        if (m.slot != g.seat) round_trip = std::max(round_trip, pair_latency(m.rtt));
    gbarecomp::g_gba_netplay_round_trip_hint.store(round_trip);
    // The server compacts seats to 0..N-1 before flipping started, so the
    // member list is the exact wire-seat set for this match.
    const int players = std::clamp(static_cast<int>(g.members.size()),
                                   kMinPlayers, kMaxPlayers);
    out->max_slots = std::clamp(g.max_slots, kMinPlayers, kMaxPlayers);
    out->player_count = players;
    out->occupied_mask = (1u << players) - 1u;
    out->force_input_relay = 0;
    out->force_turn = 0;
    out->rollback = 1;
    out->lobby_kind = 0;
    out->is_spectator = 0;
    out->spectator_wire_slot = 0;
    out->guest_memcard = 0;
    out->host_spectates = 0;
    out->slot_port_valid = 1;
    for (int seat = 0; seat < players; ++seat)
        out->slot_port[seat] = seat;
#if defined(RECOMP_LAUNCHER_HAS_GAME_OPTIONS)
    out->game_options = g.room_game_options;
#endif
    return 1;
}

const char* cb_last_error(void*) { return g.last_error.c_str(); }
void cb_clear_last_error(void*) { g.last_error.clear(); }
int cb_input_delay_get(void*) { return 6; }
int cb_input_delay_set(void*, int) { return 0; }
int cb_rollback_get(void*) { return 1; }
int cb_rollback_set(void*, int) { return 0; }
int cb_input_prediction_get(void*) { return 6; }
int cb_input_prediction_set(void*, int) { return 0; }
int cb_lobby_max_slots(void*) { return g.in_room ? g.max_slots : 0; }

RecompLauncherCNetplayCallbacks make_callbacks() {
    RecompLauncherCNetplayCallbacks c{};
    c.ctx = &g;
    c.default_url = cb_default_url;
    c.set_lobby_url = cb_set_url;
    c.connect = cb_connect;
    c.connected = cb_connected;
    c.pump = cb_pump;
    c.set_player_name = cb_set_player_name;
    c.player_name = cb_player_name;
    c.request_list = cb_request_list;
    c.list_count = cb_list_count;
    c.list_get = cb_list_get;
    c.server_relay_only = [](void*) { return 1; };
    c.create = cb_create;
    c.join = cb_join;
    c.leave = cb_leave;
    c.in_lobby = cb_in_lobby;
    c.is_host = cb_is_host;
    c.member_count = cb_member_count;
    c.member_get = cb_member_get;
    c.move_member = cb_move_member;
    c.local_ready = cb_local_ready;
    c.all_ready = cb_all_ready;
    c.set_ready = cb_set_ready;
    c.request_start = cb_request_start;
    c.launch_pending = cb_launch_pending;
    c.clear_launch_pending = cb_clear_launch_pending;
    c.fill_launch = cb_fill_launch;
    c.start_local_coop = cb_start_local_coop;
    c.last_error = cb_last_error;
    c.clear_last_error = cb_clear_last_error;
    c.input_delay_get = cb_input_delay_get;
    c.input_delay_set = cb_input_delay_set;
    c.force_input_relay_get = [] (void*) { return 0; };
    c.force_input_relay_set = [] (void*, int) { return 0; };
    c.lobby_max_slots = cb_lobby_max_slots;
    c.force_turn_get = [] (void*) { return 0; };
    c.force_turn_set = [] (void*, int) { return 0; };
    c.rollback_get = cb_rollback_get;
    c.rollback_set = cb_rollback_set;
    c.input_prediction_get = cb_input_prediction_get;
    c.input_prediction_set = cb_input_prediction_set;
    c.connecting = cb_connecting;
    c.account_available = cb_account_available;
    c.account_login_begin = cb_account_login_begin;
    c.account_state = cb_account_state;
    c.account_handle = cb_account_handle;
    c.account_username = cb_account_username;
    c.account_error = cb_account_error;
    c.account_sign_out = cb_account_sign_out;
    c.account_set_handle = cb_account_set_handle;
    c.lobby_code = [](void*) -> const char* { return g.in_room ? g.code.c_str() : ""; };
    c.lobby_name = [](void*) -> const char* { return g.in_room ? g.room_name.c_str() : ""; };
    c.lobby_is_private = [](void*) -> int { return g.in_room && g.is_private ? 1 : 0; };
#if defined(RECOMP_LAUNCHER_HAS_GAME_OPTIONS)
    c.lobby_game_options_get = [](void*) -> uint32_t {
        return g.in_room ? g.room_game_options : g.host_game_options;
    };
    c.lobby_game_options_set = [](void*, uint32_t options) {
        g.host_game_options = options & 7u;
    };
#endif
    return c;
}

}  // namespace

// Shared with mf_update.cpp (same HTTPS stack, same trust store).
bool mf_http_get(const std::string& url, long timeout_seconds, std::string* body,
                 long* status, std::string* error,
                 void (*on_bytes)(void* ctx, std::size_t bytes), void* ctx) {
    t_http_progress = on_bytes;
    t_http_progress_ctx = ctx;
    HttpResponse r = http_request("GET", url, "", "", timeout_seconds);
    t_http_progress = nullptr;
    t_http_progress_ctx = nullptr;
    if (body) *body = std::move(r.body);
    if (status) *status = r.status;
    if (error) *error = r.error;
    return r.error.empty() && r.status != 0;
}

// True when this session is the same-machine two-window local co-op
// (host armed by the launcher button, or the spawned peer window).
bool mf_local_coop_active() {
    return g.local_coop || std::getenv("MF_LOCAL_COOP_PEER_LOG") != nullptr;
}

void mf_download_peer_skins() {
    mf_clear_peer_skins();
    for (const auto& member : g.members) {
        if (member.slot < 0 || member.slot >= kMaxPlayers || member.slot == g.seat ||
            !member.has_skin) continue;
        const auto result = mf_api_request("GET", "/mf/lobby/samus-skin?code=" + g.code +
            "&seat=" + std::to_string(member.slot), {}, 12, MfSkinPack::max_bytes);
        MfSkinPack pack;
        if (result.ok() && pack.load(result.body))
            mf_set_peer_skin(static_cast<unsigned>(member.slot), std::move(pack));
        else
            std::fprintf(stderr, "[mf] could not load player %d's Samus skin\n", member.slot + 1);
    }
}

const char* mf_app_version() { return kVersion; }

void mf_configure_updater(RecompLauncherCGameInfo& gi, const std::filesystem::path& directory);

int mf_configure_netplay(RecompLauncherCGameInfo& gi,
                         const gbarecomp::RunOptions& opts,
                         const std::string& directory) {
    if (!opts.netplay) return -1;
    g.directory = std::filesystem::path(directory.empty() ? std::filesystem::current_path().string() : directory);
    g.store_path = g.directory / "online.json";
    g.build = opts.netplay->build_identity;
    load_store();
    g.callbacks = make_callbacks();
    gi.netplay = &g.callbacks;
    mf_configure_updater(gi, g.directory);
    gi.netplay_supported = 1;
    std::fprintf(stderr, "[mf] online backend ready (account=%s)\n",
                 g.account_state == RECOMP_LAUNCHER_ACCOUNT_SIGNED_IN
                     ? "signed-in" : "guest");
    return 0;
}

}  // namespace gbarecomp_seam

const char* mf_coop_seat_name(unsigned seat) {
    for (const auto& m : gbarecomp_seam::g.members) {
        if (m.slot >= 0 && static_cast<unsigned>(m.slot) == seat && !m.name.empty())
            return m.name.c_str();
    }
    return nullptr;
}
