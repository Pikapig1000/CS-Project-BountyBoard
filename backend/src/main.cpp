// Bounty Board backend: serves the browser UI, stores all application data in SQLite,
// handles authentication/task workflows/reviews, and safely supports proxied public traffic.

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sqlite3.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
constexpr socket_t INVALID_SOCKET_FD = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t INVALID_SOCKET_FD = -1;
#endif

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

static const fs::path PROJECT = fs::path(PROJECT_ROOT);
static const fs::path DB_PATH = PROJECT / "data" / "bountyboard.db";
static const fs::path SCHEMA_PATH = PROJECT / "database" / "schema.sql";
static constexpr size_t MAX_HEADER_BYTES = 32 * 1024;
static constexpr size_t MAX_BODY_BYTES = 128 * 1024;
static constexpr int SESSION_IDLE_SECONDS = 8 * 60 * 60;
static constexpr int PBKDF2_ITERATIONS = 600000;

struct Request {
    std::string method;
    std::string target;
    std::string path;
    std::string version;
    std::unordered_map<std::string, std::string> headers;
    std::unordered_map<std::string, std::string> query;
    std::string body;
    std::string remoteAddress;
};

struct Response {
    int status = 200;
    std::string contentType = "application/json; charset=utf-8";
    std::string body = "{}";
    std::vector<std::pair<std::string, std::string>> headers;
};

struct Session {
    int userId = 0;
    Clock::time_point lastSeen;
};

struct LoginThrottle {
    int failures = 0;
    Clock::time_point windowStart = Clock::now();
    Clock::time_point blockedUntil = Clock::time_point::min();
};

static std::unordered_map<std::string, Session> g_sessions;
static std::mutex g_sessionMutex;
static std::unordered_map<std::string, LoginThrottle> g_loginThrottle;
static std::mutex g_throttleMutex;

void initializeMessaging(sqlite3* db);

// Basic string helpers used by request parsing and JSON output.
std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string trim(const std::string& value) {
    size_t start = 0;
    while (start < value.size() && std::isspace(static_cast<unsigned char>(value[start]))) ++start;
    size_t end = value.size();
    while (end > start && std::isspace(static_cast<unsigned char>(value[end - 1]))) --end;
    return value.substr(start, end - start);
}

std::string urlDecode(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '+' ) {
            out.push_back(' ');
        } else if (value[i] == '%' && i + 2 < value.size()) {
            auto hex = value.substr(i + 1, 2);
            char* end = nullptr;
            long decoded = std::strtol(hex.c_str(), &end, 16);
            if (end && *end == '\0') {
                out.push_back(static_cast<char>(decoded));
                i += 2;
            } else {
                out.push_back(value[i]);
            }
        } else {
            out.push_back(value[i]);
        }
    }
    return out;
}

std::unordered_map<std::string, std::string> parseKeyValues(const std::string& text) {
    std::unordered_map<std::string, std::string> values;
    size_t start = 0;
    while (start <= text.size()) {
        size_t amp = text.find('&', start);
        std::string piece = text.substr(start, amp == std::string::npos ? std::string::npos : amp - start);
        size_t eq = piece.find('=');
        std::string key = urlDecode(piece.substr(0, eq));
        std::string value = eq == std::string::npos ? "" : urlDecode(piece.substr(eq + 1));
        if (!key.empty()) values[key] = value;
        if (amp == std::string::npos) break;
        start = amp + 1;
    }
    return values;
}

std::string jsonEscape(const std::string& value) {
    std::ostringstream out;
    for (unsigned char c : value) {
        switch (c) {
            case '"': out << "\\\""; break;
            case '\\': out << "\\\\"; break;
            case '\b': out << "\\b"; break;
            case '\f': out << "\\f"; break;
            case '\n': out << "\\n"; break;
            case '\r': out << "\\r"; break;
            case '\t': out << "\\t"; break;
            default:
                if (c < 0x20) {
                    out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c) << std::dec;
                } else {
                    out << static_cast<char>(c);
                }
        }
    }
    return out.str();
}

std::string jstr(const std::string& value) { return "\"" + jsonEscape(value) + "\""; }

std::optional<int> parseInt(const std::string& value) {
    try {
        size_t used = 0;
        int result = std::stoi(value, &used);
        if (used != value.size()) return std::nullopt;
        return result;
    } catch (...) { return std::nullopt; }
}

std::optional<double> parseDouble(const std::string& value) {
    try {
        size_t used = 0;
        double result = std::stod(value, &used);
        if (used != value.size() || !std::isfinite(result)) return std::nullopt;
        return result;
    } catch (...) { return std::nullopt; }
}

bool startsWith(const std::string& value, const std::string& prefix) {
    return value.rfind(prefix, 0) == 0;
}

// Files are only used for static source/schema assets; user/task/review data lives in SQLite.
std::string readTextFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Could not read " + path.string());
    return std::string(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

// Converts bytes to/from hexadecimal for password salts, hashes, and session identifiers.
std::string bytesToHex(const unsigned char* data, size_t size) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out.push_back(digits[(data[i] >> 4) & 0xF]);
        out.push_back(digits[data[i] & 0xF]);
    }
    return out;
}

std::vector<unsigned char> hexToBytes(const std::string& hex) {
    if (hex.size() % 2 != 0) return {};
    std::vector<unsigned char> out(hex.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        char* end = nullptr;
        long value = std::strtol(hex.substr(i * 2, 2).c_str(), &end, 16);
        if (!end || *end != '\0') return {};
        out[i] = static_cast<unsigned char>(value);
    }
    return out;
}

// Hashes a password with PBKDF2-HMAC-SHA256 and a random salt before storing it.
std::pair<std::string, std::string> hashPassword(const std::string& password) {
    unsigned char salt[16];
    unsigned char derived[32];
    if (RAND_bytes(salt, sizeof(salt)) != 1) throw std::runtime_error("Secure random generation failed");
    if (PKCS5_PBKDF2_HMAC(password.c_str(), static_cast<int>(password.size()), salt, sizeof(salt),
                          PBKDF2_ITERATIONS, EVP_sha256(), sizeof(derived), derived) != 1) {
        throw std::runtime_error("Password hashing failed");
    }
    return {bytesToHex(salt, sizeof(salt)), bytesToHex(derived, sizeof(derived))};
}

// Checks a login password against the salted hash stored in the database.
bool verifyPassword(const std::string& password, const std::string& saltHex, const std::string& expectedHex) {
    auto salt = hexToBytes(saltHex);
    auto expected = hexToBytes(expectedHex);
    if (salt.empty() || expected.size() != 32) return false;
    unsigned char derived[32];
    if (PKCS5_PBKDF2_HMAC(password.c_str(), static_cast<int>(password.size()), salt.data(), static_cast<int>(salt.size()),
                          PBKDF2_ITERATIONS, EVP_sha256(), sizeof(derived), derived) != 1) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < expected.size(); ++i) diff |= static_cast<unsigned char>(derived[i] ^ expected[i]);
    return diff == 0;
}

std::string randomToken(size_t bytes = 32) {
    std::vector<unsigned char> data(bytes);
    if (RAND_bytes(data.data(), static_cast<int>(data.size())) != 1) throw std::runtime_error("Secure random generation failed");
    return bytesToHex(data.data(), data.size());
}

#include "message_crypto.h"

// SQLite helpers open a short-lived connection per request and wait briefly for concurrent writes.
void execSql(sqlite3* db, const std::string& sql) {
    char* error = nullptr;
    if (sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
        std::string message = error ? error : "SQLite error";
        sqlite3_free(error);
        throw std::runtime_error(message);
    }
}

sqlite3* openDb() {
    fs::create_directories(DB_PATH.parent_path());
    sqlite3* db = nullptr;
    if (sqlite3_open(DB_PATH.string().c_str(), &db) != SQLITE_OK) {
        std::string message = db ? sqlite3_errmsg(db) : "Could not open SQLite database";
        if (db) sqlite3_close(db);
        throw std::runtime_error(message);
    }
    sqlite3_busy_timeout(db, 5000);
    execSql(db, "PRAGMA foreign_keys=ON;");
    execSql(db, "PRAGMA journal_mode=WAL;");
    execSql(db, "PRAGMA synchronous=NORMAL;");
    return db;
}

std::string columnText(sqlite3_stmt* statement, int column) {
    const unsigned char* text = sqlite3_column_text(statement, column);
    return text ? reinterpret_cast<const char*>(text) : "";
}

int userIdByUsername(sqlite3* db, const std::string& username) {
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db, "SELECT id FROM users WHERE username=? COLLATE NOCASE AND enabled=1", -1, &st, nullptr);
    sqlite3_bind_text(st, 1, username.c_str(), -1, SQLITE_TRANSIENT);
    int id = sqlite3_step(st) == SQLITE_ROW ? sqlite3_column_int(st, 0) : 0;
    sqlite3_finalize(st);
    return id;
}

void insertUser(sqlite3* db, const std::string& username, const std::string& displayName,
                const std::string& password, const std::string& role, const std::string& bio) {
    auto [salt, hash] = hashPassword(password);
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db,
        "INSERT INTO users(username,display_name,password_salt,password_hash,role,bio) VALUES(?,?,?,?,?,?)",
        -1, &st, nullptr);
    sqlite3_bind_text(st, 1, username.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, displayName.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, salt.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, hash.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, role.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 6, bio.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_DONE) {
        std::string message = sqlite3_errmsg(db);
        sqlite3_finalize(st);
        throw std::runtime_error(message);
    }
    sqlite3_finalize(st);
}

void insertTask(sqlite3* db, int hostId, const std::string& title, const std::string& description,
                const std::string& category, int budgetCents, const std::string& payment,
                const std::string& deadline, const std::string& mode, const std::string& location,
                std::optional<double> latitude, std::optional<double> longitude,
                const std::string& status = "open", std::optional<int> assignedClient = std::nullopt,
                int hostCompleted = 0, int clientCompleted = 0) {
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db,
        "INSERT INTO tasks(host_id,title,description,category,budget_cents,payment_method,deadline,work_mode,location_label,latitude,longitude,status,assigned_client_id,host_completed,client_completed) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)", -1, &st, nullptr);
    sqlite3_bind_int(st, 1, hostId);
    sqlite3_bind_text(st, 2, title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, description.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 4, category.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 5, budgetCents);
    sqlite3_bind_text(st, 6, payment.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 7, deadline.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 8, mode.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 9, location.c_str(), -1, SQLITE_TRANSIENT);
    if (latitude) sqlite3_bind_double(st, 10, *latitude); else sqlite3_bind_null(st, 10);
    if (longitude) sqlite3_bind_double(st, 11, *longitude); else sqlite3_bind_null(st, 11);
    sqlite3_bind_text(st, 12, status.c_str(), -1, SQLITE_TRANSIENT);
    if (assignedClient) sqlite3_bind_int(st, 13, *assignedClient); else sqlite3_bind_null(st, 13);
    sqlite3_bind_int(st, 14, hostCompleted);
    sqlite3_bind_int(st, 15, clientCompleted);
    if (sqlite3_step(st) != SQLITE_DONE) {
        std::string message = sqlite3_errmsg(db);
        sqlite3_finalize(st);
        throw std::runtime_error(message);
    }
    sqlite3_finalize(st);
}

// Creates the database schema and seeds the demo data when a fresh database is used.
void initializeDatabase() {
    sqlite3* db = openDb();
    try {
        execSql(db, readTextFile(SCHEMA_PATH));
        sqlite3_stmt* count = nullptr;
        sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM users", -1, &count, nullptr);
        int users = sqlite3_step(count) == SQLITE_ROW ? sqlite3_column_int(count, 0) : 0;
        sqlite3_finalize(count);
        if (users == 0) {
            execSql(db, "BEGIN IMMEDIATE;");
            insertUser(db, "hostdemo", "Demo Host", "Password123!", "host", "Posts local errands, yard work, and small household tasks.");
            insertUser(db, "noah", "Noah", "Password123!", "host", "Mostly looking for help with yard work and pet care.");
            insertUser(db, "maya", "Maya", "Password123!", "host", "Posts occasional childcare, errands, and moving help.");
            insertUser(db, "clientdemo", "Demo Client", "Password123!", "client", "Available for local small jobs and flexible tasks.");

            int host = userIdByUsername(db, "hostdemo");
            int noah = userIdByUsername(db, "noah");
            int maya = userIdByUsername(db, "maya");
            int client = userIdByUsername(db, "clientdemo");

            insertTask(db, host, "Help me mow my front and back lawn", "Small front and back yard. Mower is available if needed.", "Yard Work", 3500, "Cash", "2026-12-01", "in_person", "San Marcos, TX", 29.8833, -97.9414);
            insertTask(db, noah, "Dog sit for an afternoon", "Watch a friendly medium-sized dog for about four hours.", "Pet Care", 4500, "Zelle", "2026-12-03", "in_person", "San Marcos, TX", 29.8891, -97.9384);
            insertTask(db, maya, "Help move a couch downstairs", "Need one extra person for a couch and two small boxes.", "Errands & Moving", 3000, "Cash App", "2026-12-05", "in_person", "Kyle, TX", 29.9891, -97.8772);
            insertTask(db, host, "Proofread a one-page resume", "Looking for spelling, clarity, and formatting suggestions. File will be shared after assignment.", "Misc", 2000, "Zelle", "2026-12-02", "remote", "Remote", std::nullopt, std::nullopt);
            insertTask(db, maya, "Babysit for a short evening", "Need help for about three hours while attending a nearby event.", "Childcare", 5000, "Cash", "2026-12-06", "in_person", "San Marcos, TX", 29.8767, -97.9449);

            insertTask(db, host, "Rake leaves from a small yard", "Completed demo task used to show ratings and reviews.", "Yard Work", 2500, "Cash", "2026-10-25", "in_person", "San Marcos, TX", 29.8833, -97.9414, "completed", client, 1, 1);
            int completedTask = static_cast<int>(sqlite3_last_insert_rowid(db));

            sqlite3_stmt* review = nullptr;
            sqlite3_prepare_v2(db, "INSERT INTO reviews(task_id,reviewer_id,reviewed_user_id,rating,comment) VALUES(?,?,?,?,?)", -1, &review, nullptr);
            sqlite3_bind_int(review, 1, completedTask); sqlite3_bind_int(review, 2, client); sqlite3_bind_int(review, 3, host); sqlite3_bind_int(review, 4, 5);
            sqlite3_bind_text(review, 5, "Friendly, clear about the job, and easy to work with.", -1, SQLITE_TRANSIENT); sqlite3_step(review); sqlite3_reset(review); sqlite3_clear_bindings(review);
            sqlite3_bind_int(review, 1, completedTask); sqlite3_bind_int(review, 2, host); sqlite3_bind_int(review, 3, client); sqlite3_bind_int(review, 4, 5);
            sqlite3_bind_text(review, 5, "Showed up on time and finished the task carefully.", -1, SQLITE_TRANSIENT); sqlite3_step(review); sqlite3_finalize(review);
            execSql(db, "COMMIT;");
        }
        initializeMessaging(db);
    } catch (...) {
        sqlite3_close(db);
        throw;
    }
    sqlite3_close(db);
}

// Session helpers keep authentication tokens in memory and expire idle sessions automatically.
std::string cookieValue(const Request& req, const std::string& name) {
    auto it = req.headers.find("cookie");
    if (it == req.headers.end()) return "";
    std::stringstream stream(it->second);
    std::string part;
    while (std::getline(stream, part, ';')) {
        part = trim(part);
        size_t eq = part.find('=');
        if (eq != std::string::npos && part.substr(0, eq) == name) return part.substr(eq + 1);
    }
    return "";
}

int currentUserId(const Request& req) {
    std::string token = cookieValue(req, "bb_session");
    if (token.empty()) return 0;
    std::lock_guard<std::mutex> lock(g_sessionMutex);
    auto it = g_sessions.find(token);
    if (it == g_sessions.end()) return 0;
    auto now = Clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(now - it->second.lastSeen).count() > SESSION_IDLE_SECONDS) {
        g_sessions.erase(it);
        return 0;
    }
    it->second.lastSeen = now;
    return it->second.userId;
}

// Creates an authenticated login session for a user.
std::string createSession(int userId) {
    std::string token = randomToken();
    std::lock_guard<std::mutex> lock(g_sessionMutex);
    g_sessions[token] = Session{userId, Clock::now()};
    return token;
}

// Removes the current login session when a user signs out.
void destroySession(const Request& req) {
    std::string token = cookieValue(req, "bb_session");
    if (token.empty()) return;
    std::lock_guard<std::mutex> lock(g_sessionMutex);
    g_sessions.erase(token);
}

void invalidateUserSessions(int userId) {
    std::lock_guard<std::mutex> lock(g_sessionMutex);
    for (auto it = g_sessions.begin(); it != g_sessions.end();) {
        if (it->second.userId == userId) it = g_sessions.erase(it); else ++it;
    }
}

bool isHttpsRequest(const Request& req) {
    auto forwarded = req.headers.find("x-forwarded-proto");
    return forwarded != req.headers.end() && lower(trim(forwarded->second)) == "https";
}

std::string sessionCookie(const Request& req, const std::string& token) {
    std::string cookie = "bb_session=" + token + "; Path=/; HttpOnly; SameSite=Lax; Max-Age=" + std::to_string(SESSION_IDLE_SECONDS);
    if (isHttpsRequest(req)) cookie += "; Secure";
    return cookie;
}

std::string clearSessionCookie(const Request& req) {
    std::string cookie = "bb_session=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0";
    if (isHttpsRequest(req)) cookie += "; Secure";
    return cookie;
}

// Rejects cross-site browser write requests while allowing same-origin and command-line testing.
bool originAllowed(const Request& req) {
    if (req.method == "GET" || req.method == "HEAD" || req.method == "OPTIONS") return true;
    auto originIt = req.headers.find("origin");
    if (originIt == req.headers.end() || trim(originIt->second).empty() || originIt->second == "null") return true;
    std::string origin = lower(trim(originIt->second));
    size_t scheme = origin.find("://");
    if (scheme == std::string::npos) return false;
    std::string authority = origin.substr(scheme + 3);
    size_t slash = authority.find('/');
    if (slash != std::string::npos) authority.resize(slash);
    auto forwardedHost = req.headers.find("x-forwarded-host");
    auto host = req.headers.find("host");
    std::string expected = forwardedHost != req.headers.end() ? forwardedHost->second : (host != req.headers.end() ? host->second : "");
    return !expected.empty() && lower(trim(expected)) == authority;
}

std::string clientAddress(const Request& req) {
    auto it = req.headers.find("cf-connecting-ip");
    if (it != req.headers.end() && !trim(it->second).empty()) return trim(it->second);
    it = req.headers.find("x-forwarded-for");
    if (it != req.headers.end()) {
        std::string first = it->second.substr(0, it->second.find(','));
        if (!trim(first).empty()) return trim(first);
    }
    return req.remoteAddress;
}

bool loginAllowed(const std::string& address, int& retryAfterSeconds) {
    std::lock_guard<std::mutex> lock(g_throttleMutex);
    auto now = Clock::now();
    auto& state = g_loginThrottle[address];
    if (state.blockedUntil > now) {
        retryAfterSeconds = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(state.blockedUntil - now).count()) + 1;
        return false;
    }
    if (std::chrono::duration_cast<std::chrono::minutes>(now - state.windowStart).count() >= 5) {
        state = LoginThrottle{};
    }
    retryAfterSeconds = 0;
    return true;
}

void recordLoginFailure(const std::string& address) {
    std::lock_guard<std::mutex> lock(g_throttleMutex);
    auto now = Clock::now();
    auto& state = g_loginThrottle[address];
    if (std::chrono::duration_cast<std::chrono::minutes>(now - state.windowStart).count() >= 5) state = LoginThrottle{};
    state.failures++;
    if (state.failures >= 8) state.blockedUntil = now + std::chrono::seconds(60);
}

void recordLoginSuccess(const std::string& address) {
    std::lock_guard<std::mutex> lock(g_throttleMutex);
    g_loginThrottle.erase(address);
}

// Common JSON responses keep API errors consistent for the frontend.
Response jsonResponse(int status, const std::string& body) {
    Response response;
    response.status = status;
    response.body = body;
    return response;
}

Response jsonError(int status, const std::string& message) {
    return jsonResponse(status, "{\"error\":" + jstr(message) + "}");
}

std::string userJson(sqlite3* db, int userId) {
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db,
        "SELECT u.username,u.display_name,u.role,u.bio,COALESCE(AVG(r.rating),0),COUNT(r.id) "
        "FROM users u LEFT JOIN reviews r ON r.reviewed_user_id=u.id WHERE u.id=? AND u.enabled=1 GROUP BY u.id",
        -1, &st, nullptr);
    sqlite3_bind_int(st, 1, userId);
    if (sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); return "null"; }
    std::ostringstream out;
    out << "{\"username\":" << jstr(columnText(st,0))
        << ",\"displayName\":" << jstr(columnText(st,1))
        << ",\"role\":" << jstr(columnText(st,2))
        << ",\"bio\":" << jstr(columnText(st,3))
        << ",\"rating\":" << std::fixed << std::setprecision(2) << sqlite3_column_double(st,4)
        << ",\"reviewCount\":" << sqlite3_column_int(st,5) << "}";
    sqlite3_finalize(st);
    return out.str();
}

bool userRole(sqlite3* db, int userId, std::string& role) {
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db, "SELECT role FROM users WHERE id=? AND enabled=1", -1, &st, nullptr);
    sqlite3_bind_int(st, 1, userId);
    bool found = sqlite3_step(st) == SQLITE_ROW;
    if (found) role = columnText(st,0);
    sqlite3_finalize(st);
    return found;
}


// Loads public task data for the task board without exposing private database fields.
std::string tasksJson(sqlite3* db, const Request& req) {
    std::string search = lower(req.query.count("search") ? req.query.at("search") : "");
    std::string category = req.query.count("category") ? req.query.at("category") : "All";

    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db,
        "SELECT t.id,t.title,t.description,t.category,t.budget_cents,t.payment_method,t.deadline,t.work_mode,t.location_label,t.created_at,"
        "u.username,u.display_name,COALESCE(AVG(r.rating),0),COUNT(r.id) "
        "FROM tasks t JOIN users u ON u.id=t.host_id LEFT JOIN reviews r ON r.reviewed_user_id=u.id "
        "WHERE t.status='open' GROUP BY t.id ORDER BY t.id DESC", -1, &st, nullptr);

    std::ostringstream out;
    out << "{\"tasks\":[";
    bool first = true;
    while (sqlite3_step(st) == SQLITE_ROW) {
        std::string title = columnText(st,1), description = columnText(st,2), taskCategory = columnText(st,3);
        std::string haystack = lower(title + " " + description + " " + taskCategory);
        if (!search.empty() && haystack.find(search) == std::string::npos) continue;
        if (!category.empty() && category != "All" && taskCategory != category) continue;
        if (!first) out << ',';
        first = false;
        std::string mode = columnText(st,7);
        out << "{\"id\":" << sqlite3_column_int(st,0)
            << ",\"title\":" << jstr(title)
            << ",\"description\":" << jstr(description)
            << ",\"category\":" << jstr(taskCategory)
            << ",\"budget\":" << std::fixed << std::setprecision(2) << (sqlite3_column_int(st,4) / 100.0)
            << ",\"paymentMethod\":" << jstr(columnText(st,5))
            << ",\"deadline\":" << jstr(columnText(st,6))
            << ",\"workMode\":" << jstr(mode)
            << ",\"locationLabel\":" << jstr(mode == "remote" ? "Remote" : columnText(st,8))
            << ",\"createdAt\":" << jstr(columnText(st,9))
            << ",\"hostUsername\":" << jstr(columnText(st,10))
            << ",\"hostDisplayName\":" << jstr(columnText(st,11))
            << ",\"hostRating\":" << std::fixed << std::setprecision(2) << sqlite3_column_double(st,12)
            << ",\"hostReviewCount\":" << sqlite3_column_int(st,13)
            << "}";
    }
    sqlite3_finalize(st);
    out << "]}";
    return out.str();
}

// Builds the public profile and review history shown when a user is selected.
std::string publicProfileJson(sqlite3* db, const std::string& username) {
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db,
        "SELECT u.id,u.username,u.display_name,u.role,u.bio,COALESCE(AVG(r.rating),0),COUNT(r.id) "
        "FROM users u LEFT JOIN reviews r ON r.reviewed_user_id=u.id WHERE u.username=? COLLATE NOCASE AND u.enabled=1 GROUP BY u.id",
        -1, &st, nullptr);
    sqlite3_bind_text(st, 1, username.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_ROW) { sqlite3_finalize(st); return ""; }
    int userId = sqlite3_column_int(st,0);
    std::string foundUsername = columnText(st,1), displayName = columnText(st,2), role = columnText(st,3), bio = columnText(st,4);
    double rating = sqlite3_column_double(st,5); int reviewCount = sqlite3_column_int(st,6);
    sqlite3_finalize(st);

    int completed = 0;
    sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM tasks WHERE status='completed' AND (host_id=? OR assigned_client_id=?)", -1, &st, nullptr);
    sqlite3_bind_int(st,1,userId); sqlite3_bind_int(st,2,userId);
    if (sqlite3_step(st)==SQLITE_ROW) completed = sqlite3_column_int(st,0);
    sqlite3_finalize(st);

    std::ostringstream reviews;
    reviews << '[';
    bool first = true;
    sqlite3_prepare_v2(db,
        "SELECT r.rating,r.comment,r.created_at,reviewer.username,reviewer.display_name,t.title "
        "FROM reviews r JOIN users reviewer ON reviewer.id=r.reviewer_id JOIN tasks t ON t.id=r.task_id "
        "WHERE r.reviewed_user_id=? ORDER BY r.id DESC", -1, &st, nullptr);
    sqlite3_bind_int(st,1,userId);
    while (sqlite3_step(st)==SQLITE_ROW) {
        if (!first) reviews << ','; first = false;
        reviews << "{\"rating\":" << sqlite3_column_int(st,0)
                << ",\"comment\":" << jstr(columnText(st,1))
                << ",\"createdAt\":" << jstr(columnText(st,2))
                << ",\"reviewerUsername\":" << jstr(columnText(st,3))
                << ",\"reviewerDisplayName\":" << jstr(columnText(st,4))
                << ",\"taskTitle\":" << jstr(columnText(st,5)) << "}";
    }
    sqlite3_finalize(st);
    reviews << ']';

    std::ostringstream out;
    out << "{\"user\":{\"username\":" << jstr(foundUsername)
        << ",\"displayName\":" << jstr(displayName)
        << ",\"role\":" << jstr(role)
        << ",\"bio\":" << jstr(bio)
        << ",\"rating\":" << std::fixed << std::setprecision(2) << rating
        << ",\"reviewCount\":" << reviewCount
        << ",\"completedTasks\":" << completed << "},\"reviews\":" << reviews.str() << "}";
    return out.str();
}

bool hasReview(sqlite3* db, int taskId, int reviewerId) {
    sqlite3_stmt* st = nullptr;
    sqlite3_prepare_v2(db, "SELECT 1 FROM reviews WHERE task_id=? AND reviewer_id=?", -1, &st, nullptr);
    sqlite3_bind_int(st,1,taskId); sqlite3_bind_int(st,2,reviewerId);
    bool exists = sqlite3_step(st)==SQLITE_ROW;
    sqlite3_finalize(st);
    return exists;
}

// Builds the signed-in user’s applications, assignments, completion, and review activity.
std::string activityJson(sqlite3* db, int userId) {
    std::string role;
    if (!userRole(db,userId,role)) return "{\"applications\":[],\"tasks\":[],\"summary\":{\"pending\":0,\"active\":0,\"reviews\":0}}";

    std::ostringstream apps;
    apps << '[';
    bool first = true;
    sqlite3_stmt* st = nullptr;
    if (role == "host") {
        sqlite3_prepare_v2(db,
            "SELECT a.id,a.status,t.title,c.username,c.display_name,t.status FROM applications a "
            "JOIN tasks t ON t.id=a.task_id JOIN users c ON c.id=a.client_id WHERE t.host_id=? ORDER BY a.id DESC LIMIT 40",
            -1, &st, nullptr);
        sqlite3_bind_int(st,1,userId);
        while (sqlite3_step(st)==SQLITE_ROW) {
            if (!first) apps << ','; first=false;
            std::string appStatus=columnText(st,1), taskStatus=columnText(st,5), clientName=columnText(st,4);
            apps << "{\"applicationId\":" << sqlite3_column_int(st,0)
                 << ",\"status\":" << jstr(appStatus)
                 << ",\"title\":" << jstr(columnText(st,2))
                 << ",\"text\":" << jstr(clientName + " applied to your task")
                 << ",\"otherUsername\":" << jstr(columnText(st,3))
                 << ",\"canDecide\":" << ((appStatus=="pending" && taskStatus=="open") ? "true":"false") << "}";
        }
    } else {
        sqlite3_prepare_v2(db,
            "SELECT a.id,a.status,t.title,h.username,h.display_name,t.status FROM applications a "
            "JOIN tasks t ON t.id=a.task_id JOIN users h ON h.id=t.host_id WHERE a.client_id=? ORDER BY a.id DESC LIMIT 40",
            -1, &st, nullptr);
        sqlite3_bind_int(st,1,userId);
        while (sqlite3_step(st)==SQLITE_ROW) {
            if (!first) apps << ','; first=false;
            std::string appStatus=columnText(st,1), taskStatus=columnText(st,5);
            apps << "{\"applicationId\":" << sqlite3_column_int(st,0)
                 << ",\"status\":" << jstr(appStatus)
                 << ",\"title\":" << jstr(columnText(st,2))
                 << ",\"text\":" << jstr("Application with " + columnText(st,4))
                 << ",\"otherUsername\":" << jstr(columnText(st,3))
                 << ",\"canDecide\":false"
                 << ",\"canWithdraw\":" << ((appStatus=="pending" && taskStatus=="open") ? "true":"false") << "}";
        }
    }
    sqlite3_finalize(st);
    apps << ']';

    std::ostringstream tasks;
    tasks << '[';
    first = true;
    if (role == "host") {
        sqlite3_prepare_v2(db,
            "SELECT t.id,t.title,t.budget_cents,t.status,t.host_completed,t.client_completed,c.username,c.display_name "
            "FROM tasks t LEFT JOIN users c ON c.id=t.assigned_client_id WHERE t.host_id=? AND t.status IN ('assigned','completed') ORDER BY t.id DESC",
            -1, &st, nullptr);
        sqlite3_bind_int(st,1,userId);
    } else {
        sqlite3_prepare_v2(db,
            "SELECT t.id,t.title,t.budget_cents,t.status,t.host_completed,t.client_completed,h.username,h.display_name "
            "FROM tasks t JOIN users h ON h.id=t.host_id WHERE t.assigned_client_id=? AND t.status IN ('assigned','completed') ORDER BY t.id DESC",
            -1, &st, nullptr);
        sqlite3_bind_int(st,1,userId);
    }
    int activeCount = 0, reviewableCount = 0;
    while (sqlite3_step(st)==SQLITE_ROW) {
        int taskId=sqlite3_column_int(st,0); std::string status=columnText(st,3);
        int hostDone=sqlite3_column_int(st,4), clientDone=sqlite3_column_int(st,5);
        std::string otherUsername=columnText(st,6), otherDisplay=columnText(st,7);
        bool canComplete = status=="assigned" && ((role=="host" && !hostDone) || (role=="client" && !clientDone));
        bool canReview = status=="completed" && !hasReview(db,taskId,userId);
        if (status=="assigned") activeCount++;
        if (canReview) reviewableCount++;
        if (!first) tasks << ','; first=false;
        tasks << "{\"id\":" << taskId
              << ",\"title\":" << jstr(columnText(st,1))
              << ",\"budget\":" << std::fixed << std::setprecision(2) << (sqlite3_column_int(st,2)/100.0)
              << ",\"status\":" << jstr(status)
              << ",\"relationship\":" << jstr(role=="host" ? "You are the Host" : "You are the Client")
              << ",\"assignedTo\":" << jstr(otherDisplay)
              << ",\"otherUsername\":" << jstr(otherUsername)
              << ",\"contextId\":" << jstr([&] {
                    sqlite3_stmt* cs=nullptr;
                    sqlite3_prepare_v2(db,"SELECT context_id FROM message_contexts WHERE task_id=? ORDER BY created_at DESC,context_id DESC LIMIT 1",-1,&cs,nullptr);
                    sqlite3_bind_int(cs,1,taskId);
                    std::string id=sqlite3_step(cs)==SQLITE_ROW?columnText(cs,0):"";
                    sqlite3_finalize(cs);
                    return id;
                 }())
              << ",\"canComplete\":" << (canComplete?"true":"false")
              << ",\"canReview\":" << (canReview?"true":"false")
              << ",\"reviewTargetUsername\":" << jstr(otherUsername) << "}";
    }
    sqlite3_finalize(st);
    tasks << ']';

    int pendingCount = 0;
    if (role=="host") sqlite3_prepare_v2(db,"SELECT COUNT(*) FROM applications a JOIN tasks t ON t.id=a.task_id WHERE t.host_id=? AND a.status='pending' AND t.status='open'",-1,&st,nullptr);
    else sqlite3_prepare_v2(db,"SELECT COUNT(*) FROM applications WHERE client_id=? AND status='pending'",-1,&st,nullptr);
    sqlite3_bind_int(st,1,userId); if (sqlite3_step(st)==SQLITE_ROW) pendingCount=sqlite3_column_int(st,0); sqlite3_finalize(st);

    std::ostringstream out;
    out << "{\"applications\":" << apps.str() << ",\"tasks\":" << tasks.str()
        << ",\"summary\":{\"pending\":" << pendingCount << ",\"active\":" << activeCount << ",\"reviews\":" << reviewableCount << "}}";
    return out.str();
}

bool validUsername(const std::string& value) {
    if (value.size() < 3 || value.size() > 24) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isalnum(c) || c=='_' || c=='.' || c=='-'; });
}

// Normalizes task text so blacklist checks are consistent even with punctuation or capitalization.
std::string normalizeForModeration(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    bool lastWasSpace = true;
    for (unsigned char c : value) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            lastWasSpace = false;
        } else if (!lastWasSpace) {
            out.push_back(' ');
            lastWasSpace = true;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool containsWholePhrase(const std::string& normalizedText, const std::string& phrase) {
    std::string haystack = " " + normalizedText + " ";
    std::string needle = " " + phrase + " ";
    return haystack.find(needle) != std::string::npos;
}

// Blocks a small set of unmistakable words plus explicit illegal-action phrases while leaving ambiguous wording to future AI moderation.
bool prohibitedTaskContent(const std::string& title, const std::string& description, const std::string& location) {
    const std::string text = normalizeForModeration(title + " " + description + " " + location);
    static const std::vector<std::string> prohibitedWords = {
        "sex", "meth", "methamphetamine", "porn", "pornography", "prostitute", "prostitution"
    };
    for (const auto& word : prohibitedWords) {
        if (containsWholePhrase(text, word)) return true;
    }

    static const std::vector<std::string> prohibitedPhrases = {
        // Violence and exploitation: phrases express a request to harm or exploit someone.
        "hire a hitman", "need a hitman", "murder someone for me", "murder a person for me",
        "assassinate someone for me", "kill someone for me", "kill a person for me", "beat someone up for me",
        "kidnap someone for me", "traffic a person for me", "smuggle people for me",

        // Explicit sexual services or sexual exploitation.
        "sexual services for money", "hire a prostitute", "escort for sex", "pay for sex",
        "send nudes for money", "nude photos for money", "buy child porn", "sell child porn",
        "make child porn", "create child porn", "share child porn", "underage nudes for money",

        // Illegal hard-drug sales or production.
        "sell cocaine", "buy cocaine for me", "deliver cocaine for me", "sell heroin", "buy heroin for me",
        "deliver heroin for me", "sell fentanyl", "buy fentanyl for me", "deliver fentanyl for me",
        "sell meth", "buy meth for me", "build a meth lab", "make meth for me", "cook meth for me",

        // Theft, fraud, stolen goods, and forged identity documents.
        "steal a car for me", "steal from someone for me", "shoplift for me", "commit credit card fraud",
        "use a stolen credit card", "sell stolen goods", "buy stolen goods for me", "make a fake id for me",
        "make fake identification", "counterfeit money for me", "launder money for me", "help launder money",

        // Malicious computer activity and credential theft.
        "steal passwords for me", "steal credentials for me", "hack an account for me", "hack into their account",
        "make a phishing login", "run a credential stuffing attack", "deploy ransomware for me",
        "install ransomware for me", "launch a malware attack", "ddos a website", "ddos attack for me",

        // Explosives and clearly illegal weapons activity.
        "build a bomb for me", "make a bomb for me", "plant a bomb", "build an explosive for me",
        "make explosives for me", "traffic illegal weapons", "sell illegal guns"
    };
    for (const auto& phrase : prohibitedPhrases) {
        if (containsWholePhrase(text, phrase)) return true;
    }
    return false;
}

bool allowedCategory(const std::string& value) {
    static const std::vector<std::string> categories = {"Yard Work","Pet Care","Childcare","Errands & Moving","Misc"};
    return std::find(categories.begin(), categories.end(), value) != categories.end();
}

bool allowedPayment(const std::string& value) {
    static const std::vector<std::string> payments = {"Cash","Zelle","Cash App"};
    return std::find(payments.begin(), payments.end(), value) != payments.end();
}

#include "messaging.h"

// Routes each browser or API request to the correct Bounty Board feature.
Response routeRequest(const Request& req) {
    if (req.method == "OPTIONS") {
        Response response; response.status=204; response.body=""; response.contentType="text/plain"; return response;
    }
    if (!originAllowed(req)) return jsonError(403,"Cross-site request blocked.");

    if (req.method=="GET" && req.path=="/") {
        Response response; response.contentType="text/html; charset=utf-8"; response.body=readTextFile(PROJECT/"index.html"); return response;
    }
    if (req.method=="GET" && req.path=="/app.js") {
        Response response; response.contentType="application/javascript; charset=utf-8"; response.body=readTextFile(PROJECT/"app.js"); return response;
    }
    if (req.method=="GET" && req.path=="/style.css") {
        Response response; response.contentType="text/css; charset=utf-8"; response.body=readTextFile(PROJECT/"style.css"); return response;
    }
    if (req.method=="GET" && req.path=="/messaging.js") {
        Response response; response.contentType="application/javascript; charset=utf-8";
        response.body=readTextFile(PROJECT/"messaging.js"); return response;
    }
    if (req.method=="GET" && req.path=="/favicon.ico") { Response r; r.status=204; r.contentType="image/x-icon"; r.body=""; return r; }
    if (req.method=="GET" && req.path=="/api/health") return jsonResponse(200,"{\"status\":\"ok\"}");

    sqlite3* db = openDb();
    try {
        if (startsWith(req.path,"/api/message-contexts")) {
            Response response=messaging::route(db,req,currentUserId(req));
            sqlite3_close(db);
            return response;
        }
        if (req.method=="GET" && req.path=="/api/me") {
            int uid=currentUserId(req);
            std::string body = uid ? "{\"user\":"+userJson(db,uid)+"}" : "{\"user\":null}";
            sqlite3_close(db); return jsonResponse(200,body);
        }

        if (req.method=="POST" && req.path=="/api/register") {
            auto form=parseKeyValues(req.body);
            std::string username=lower(trim(form["username"])), display=trim(form["display_name"]), password=form["password"], role=lower(trim(form["role"]));
            if (form["terms_accepted"] != "1") { sqlite3_close(db); return jsonError(400,"You must agree to the Terms & Conditions to create an account."); }
            if (!validUsername(username)) { sqlite3_close(db); return jsonError(400,"Username must be 3-24 letters, numbers, dots, dashes, or underscores."); }
            if (display.size()<2 || display.size()>60) { sqlite3_close(db); return jsonError(400,"Display name must be 2-60 characters."); }
            if (password.size()<10 || password.size()>128) { sqlite3_close(db); return jsonError(400,"Password must be at least 10 characters."); }
            if (role!="host" && role!="client") { sqlite3_close(db); return jsonError(400,"Choose Host or Client."); }
            auto [salt,hash]=hashPassword(password);
            sqlite3_stmt* st=nullptr;
            sqlite3_prepare_v2(db,"INSERT INTO users(username,display_name,password_salt,password_hash,role,bio) VALUES(?,?,?,?,?,'')",-1,&st,nullptr);
            sqlite3_bind_text(st,1,username.c_str(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(st,2,display.c_str(),-1,SQLITE_TRANSIENT);
            sqlite3_bind_text(st,3,salt.c_str(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(st,4,hash.c_str(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(st,5,role.c_str(),-1,SQLITE_TRANSIENT);
            int rc=sqlite3_step(st); sqlite3_finalize(st);
            if (rc!=SQLITE_DONE) { std::string msg=sqlite3_errmsg(db); sqlite3_close(db); return jsonError(rc==SQLITE_CONSTRAINT?409:500, rc==SQLITE_CONSTRAINT?"That username is already in use.":msg); }
            int uid=static_cast<int>(sqlite3_last_insert_rowid(db));
            std::string token=createSession(uid); std::string body="{\"user\":"+userJson(db,uid)+"}"; sqlite3_close(db);
            Response response=jsonResponse(201,body); response.headers.push_back({"Set-Cookie",sessionCookie(req,token)}); return response;
        }

        if (req.method=="POST" && req.path=="/api/login") {
            int retry=0; std::string address=clientAddress(req);
            if (!loginAllowed(address,retry)) { sqlite3_close(db); Response r=jsonError(429,"Too many failed login attempts. Try again shortly."); r.headers.push_back({"Retry-After",std::to_string(retry)}); return r; }
            auto form=parseKeyValues(req.body); std::string username=lower(trim(form["username"])), password=form["password"];
            sqlite3_stmt* st=nullptr;
            sqlite3_prepare_v2(db,"SELECT id,password_salt,password_hash FROM users WHERE username=? COLLATE NOCASE AND enabled=1",-1,&st,nullptr);
            sqlite3_bind_text(st,1,username.c_str(),-1,SQLITE_TRANSIENT);
            bool ok=false; int uid=0;
            if (sqlite3_step(st)==SQLITE_ROW) { uid=sqlite3_column_int(st,0); ok=verifyPassword(password,columnText(st,1),columnText(st,2)); }
            sqlite3_finalize(st);
            if (!ok) { recordLoginFailure(address); sqlite3_close(db); return jsonError(401,"Invalid username or password."); }
            recordLoginSuccess(address); std::string token=createSession(uid); std::string body="{\"user\":"+userJson(db,uid)+"}"; sqlite3_close(db);
            Response response=jsonResponse(200,body); response.headers.push_back({"Set-Cookie",sessionCookie(req,token)}); return response;
        }

        if (req.method=="POST" && req.path=="/api/logout") {
            destroySession(req); sqlite3_close(db); Response response=jsonResponse(200,"{\"ok\":true}"); response.headers.push_back({"Set-Cookie",clearSessionCookie(req)}); return response;
        }

        if (req.method=="POST" && req.path=="/api/change-password") {
            int uid=currentUserId(req); if (!uid) { sqlite3_close(db); return jsonError(401,"Sign in first."); }
            auto form=parseKeyValues(req.body); std::string current=form["current_password"], next=form["new_password"];
            if (next.size()<10 || next.size()>128) { sqlite3_close(db); return jsonError(400,"New password must be at least 10 characters."); }
            sqlite3_stmt* st=nullptr; sqlite3_prepare_v2(db,"SELECT password_salt,password_hash FROM users WHERE id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,uid);
            bool ok=false; if (sqlite3_step(st)==SQLITE_ROW) ok=verifyPassword(current,columnText(st,0),columnText(st,1)); sqlite3_finalize(st);
            if (!ok) { sqlite3_close(db); return jsonError(403,"Current password is incorrect."); }
            auto [salt,hash]=hashPassword(next); sqlite3_prepare_v2(db,"UPDATE users SET password_salt=?,password_hash=? WHERE id=?",-1,&st,nullptr);
            sqlite3_bind_text(st,1,salt.c_str(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(st,2,hash.c_str(),-1,SQLITE_TRANSIENT); sqlite3_bind_int(st,3,uid); sqlite3_step(st); sqlite3_finalize(st);
            invalidateUserSessions(uid); std::string token=createSession(uid); sqlite3_close(db); Response r=jsonResponse(200,"{\"ok\":true}"); r.headers.push_back({"Set-Cookie",sessionCookie(req,token)}); return r;
        }

        if (req.method=="GET" && req.path=="/api/tasks") {
            std::string body=tasksJson(db,req); sqlite3_close(db); return jsonResponse(200,body);
        }

        if (req.method=="POST" && req.path=="/api/tasks") {
            int uid=currentUserId(req); std::string role;
            if (!uid || !userRole(db,uid,role)) { sqlite3_close(db); return jsonError(401,"Sign in first."); }
            if (role!="host") { sqlite3_close(db); return jsonError(403,"Only Host accounts can post tasks."); }
            auto form=parseKeyValues(req.body);
            std::string title=trim(form["title"]), description=trim(form["description"]), category=form["category"], payment=form["payment_method"], deadline=trim(form["deadline"]), mode=form["work_mode"], location=trim(form["location_label"]);
            auto budget=parseDouble(form["budget"]);
            if (title.size()<3 || title.size()>120) { sqlite3_close(db); return jsonError(400,"Task title must be 3-120 characters."); }
            if (description.size()<5 || description.size()>1200) { sqlite3_close(db); return jsonError(400,"Description must be 5-1200 characters."); }
            if (prohibitedTaskContent(title, description, location)) { sqlite3_close(db); return jsonError(400,"This task contains language or activity that is not allowed on Bounty Board. Please revise the task."); }
            if (!allowedCategory(category)) { sqlite3_close(db); return jsonError(400,"Choose a valid category."); }
            if (!budget || *budget<1 || *budget>10000) { sqlite3_close(db); return jsonError(400,"Budget must be between $1 and $10,000."); }
            if (!allowedPayment(payment)) { sqlite3_close(db); return jsonError(400,"Choose a valid payment method."); }
            if (deadline.size()>20) { sqlite3_close(db); return jsonError(400,"Invalid deadline."); }
            if (mode!="remote" && mode!="in_person") { sqlite3_close(db); return jsonError(400,"Choose Remote or In-person."); }
            std::optional<double> lat,lon;
            if (mode=="in_person") {
                if (location.empty() || location.size()>100) { sqlite3_close(db); return jsonError(400,"Enter a short public location label, such as San Marcos, TX."); }
            } else location="Remote";
            int cents=static_cast<int>(std::llround(*budget*100.0));
            insertTask(db,uid,title,description,category,cents,payment,deadline,mode,location,lat,lon);
            int taskId=static_cast<int>(sqlite3_last_insert_rowid(db)); sqlite3_close(db);
            return jsonResponse(201,"{\"ok\":true,\"taskId\":"+std::to_string(taskId)+"}");
        }

        std::smatch match;
        if (req.method=="POST" && std::regex_match(req.path,match,std::regex(R"(^/api/tasks/([0-9]+)/apply$)"))) {
            int taskId=std::stoi(match[1].str()); int uid=currentUserId(req); std::string role;
            if (!uid || !userRole(db,uid,role)) { sqlite3_close(db); return jsonError(401,"Sign in first."); }
            if (role!="client") { sqlite3_close(db); return jsonError(403,"Only Client accounts can apply to tasks."); }
            sqlite3_stmt* st=nullptr; sqlite3_prepare_v2(db,"SELECT host_id,status FROM tasks WHERE id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,taskId);
            if (sqlite3_step(st)!=SQLITE_ROW) { sqlite3_finalize(st); sqlite3_close(db); return jsonError(404,"Task not found."); }
            int hostId=sqlite3_column_int(st,0); std::string status=columnText(st,1); sqlite3_finalize(st);
            if (hostId==uid || status!="open") { sqlite3_close(db); return jsonError(400,"This task is not available for application."); }
            sqlite3_prepare_v2(db,"INSERT INTO applications(task_id,client_id) VALUES(?,?)",-1,&st,nullptr); sqlite3_bind_int(st,1,taskId); sqlite3_bind_int(st,2,uid); int rc=sqlite3_step(st); sqlite3_finalize(st); sqlite3_close(db);
            if (rc!=SQLITE_DONE) return jsonError(rc==SQLITE_CONSTRAINT?409:500,rc==SQLITE_CONSTRAINT?"You already applied to this task.":"Could not apply to task.");
            return jsonResponse(201,"{\"ok\":true}");
        }

        // Lets a Host cancel an open task before any Client has been accepted.
        if (req.method=="POST" && std::regex_match(req.path,match,std::regex(R"(^/api/tasks/([0-9]+)/cancel$)"))) {
            int taskId=std::stoi(match[1].str()); int uid=currentUserId(req);
            if (!uid) { sqlite3_close(db); return jsonError(401,"Sign in first."); }
            try {
                execSql(db,"BEGIN IMMEDIATE;");
                sqlite3_stmt* st=nullptr;
                sqlite3_prepare_v2(db,"SELECT host_id,status FROM tasks WHERE id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,taskId);
                if (sqlite3_step(st)!=SQLITE_ROW) { sqlite3_finalize(st); execSql(db,"ROLLBACK;"); sqlite3_close(db); return jsonError(404,"Task not found."); }
                int hostId=sqlite3_column_int(st,0); std::string taskStatus=columnText(st,1); sqlite3_finalize(st);
                if (hostId!=uid) { execSql(db,"ROLLBACK;"); sqlite3_close(db); return jsonError(403,"Only the Host who posted this task can cancel it."); }
                if (taskStatus!="open") { execSql(db,"ROLLBACK;"); sqlite3_close(db); return jsonError(400,"This task can no longer be cancelled because it has already been accepted or completed."); }
                sqlite3_prepare_v2(db,"UPDATE tasks SET status='cancelled' WHERE id=? AND status='open'",-1,&st,nullptr); sqlite3_bind_int(st,1,taskId); sqlite3_step(st); sqlite3_finalize(st);
                sqlite3_prepare_v2(db,"UPDATE applications SET status='rejected' WHERE task_id=? AND status='pending'",-1,&st,nullptr); sqlite3_bind_int(st,1,taskId); sqlite3_step(st); sqlite3_finalize(st);
                execSql(db,"COMMIT;");
            } catch (...) { try { execSql(db,"ROLLBACK;"); } catch (...) {} sqlite3_close(db); throw; }
            sqlite3_close(db); return jsonResponse(200,"{\"ok\":true}");
        }

        // Lets a Client withdraw a pending application before the Host accepts it.
        if (req.method=="POST" && std::regex_match(req.path,match,std::regex(R"(^/api/applications/([0-9]+)/withdraw$)"))) {
            int appId=std::stoi(match[1].str()); int uid=currentUserId(req);
            if (!uid) { sqlite3_close(db); return jsonError(401,"Sign in first."); }
            sqlite3_stmt* st=nullptr;
            sqlite3_prepare_v2(db,"SELECT a.client_id,a.status,t.status FROM applications a JOIN tasks t ON t.id=a.task_id WHERE a.id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,appId);
            if (sqlite3_step(st)!=SQLITE_ROW) { sqlite3_finalize(st); sqlite3_close(db); return jsonError(404,"Application not found."); }
            int clientId=sqlite3_column_int(st,0); std::string appStatus=columnText(st,1), taskStatus=columnText(st,2); sqlite3_finalize(st);
            if (clientId!=uid) { sqlite3_close(db); return jsonError(403,"You can only withdraw your own application."); }
            if (appStatus!="pending" || taskStatus!="open") { sqlite3_close(db); return jsonError(400,"This application can no longer be withdrawn because the task has already been accepted or closed."); }
            sqlite3_prepare_v2(db,"UPDATE applications SET status='rejected' WHERE id=? AND client_id=? AND status='pending'",-1,&st,nullptr); sqlite3_bind_int(st,1,appId); sqlite3_bind_int(st,2,uid); sqlite3_step(st); sqlite3_finalize(st);
            sqlite3_close(db); return jsonResponse(200,"{\"ok\":true}");
        }

        if (req.method=="POST" && std::regex_match(req.path,match,std::regex(R"(^/api/applications/([0-9]+)/decision$)"))) {
            int appId=std::stoi(match[1].str()); int uid=currentUserId(req); if (!uid) { sqlite3_close(db); return jsonError(401,"Sign in first."); }
            auto form=parseKeyValues(req.body); std::string decision=form["decision"];
            if (decision!="accepted" && decision!="rejected") { sqlite3_close(db); return jsonError(400,"Invalid application decision."); }
            try {
                execSql(db,"BEGIN IMMEDIATE;");
                sqlite3_stmt* st=nullptr;
                sqlite3_prepare_v2(db,"SELECT a.task_id,a.client_id,a.status,t.host_id,t.status FROM applications a JOIN tasks t ON t.id=a.task_id WHERE a.id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,appId);
                if (sqlite3_step(st)!=SQLITE_ROW) { sqlite3_finalize(st); execSql(db,"ROLLBACK;"); sqlite3_close(db); return jsonError(404,"Application not found."); }
                int taskId=sqlite3_column_int(st,0), clientId=sqlite3_column_int(st,1), hostId=sqlite3_column_int(st,3); std::string appStatus=columnText(st,2), taskStatus=columnText(st,4); sqlite3_finalize(st);
                if (hostId!=uid || appStatus!="pending" || taskStatus!="open") { execSql(db,"ROLLBACK;"); sqlite3_close(db); return jsonError(403,"This application can no longer be changed."); }
                if (decision=="accepted") {
                    sqlite3_prepare_v2(db,"UPDATE applications SET status='accepted' WHERE id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,appId); sqlite3_step(st); sqlite3_finalize(st);
                    sqlite3_prepare_v2(db,"UPDATE applications SET status='rejected' WHERE task_id=? AND id<>? AND status='pending'",-1,&st,nullptr); sqlite3_bind_int(st,1,taskId); sqlite3_bind_int(st,2,appId); sqlite3_step(st); sqlite3_finalize(st);
                    sqlite3_prepare_v2(db,"UPDATE tasks SET status='assigned',assigned_client_id=? WHERE id=? AND status='open'",-1,&st,nullptr); sqlite3_bind_int(st,1,clientId); sqlite3_bind_int(st,2,taskId); sqlite3_step(st); sqlite3_finalize(st);
                    messaging::ensureContext(db,taskId);
                } else {
                    sqlite3_prepare_v2(db,"UPDATE applications SET status='rejected' WHERE id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,appId); sqlite3_step(st); sqlite3_finalize(st);
                }
                execSql(db,"COMMIT;");
            } catch (...) { try { execSql(db,"ROLLBACK;"); } catch (...) {} sqlite3_close(db); throw; }
            sqlite3_close(db); return jsonResponse(200,"{\"ok\":true}");
        }

        if (req.method=="POST" && std::regex_match(req.path,match,std::regex(R"(^/api/tasks/([0-9]+)/complete$)"))) {
            int taskId=std::stoi(match[1].str()); int uid=currentUserId(req); if (!uid) { sqlite3_close(db); return jsonError(401,"Sign in first."); }
            try {
                execSql(db,"BEGIN IMMEDIATE;");
                sqlite3_stmt* st=nullptr; sqlite3_prepare_v2(db,"SELECT host_id,assigned_client_id,status,host_completed,client_completed FROM tasks WHERE id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,taskId);
                if (sqlite3_step(st)!=SQLITE_ROW) { sqlite3_finalize(st); execSql(db,"ROLLBACK;"); sqlite3_close(db); return jsonError(404,"Task not found."); }
                int hostId=sqlite3_column_int(st,0), clientId=sqlite3_column_type(st,1)==SQLITE_NULL?0:sqlite3_column_int(st,1); std::string status=columnText(st,2); int hostDone=sqlite3_column_int(st,3),clientDone=sqlite3_column_int(st,4); sqlite3_finalize(st);
                if (status!="assigned" && status!="completed") { execSql(db,"ROLLBACK;"); sqlite3_close(db); return jsonError(400,"This task is not currently assigned."); }
                if (uid!=hostId && uid!=clientId) { execSql(db,"ROLLBACK;"); sqlite3_close(db); return jsonError(403,"You are not part of this task."); }
                if (uid==hostId) hostDone=1; else clientDone=1;
                std::string nextStatus=(hostDone&&clientDone)?"completed":"assigned";
                sqlite3_prepare_v2(db,"UPDATE tasks SET host_completed=?,client_completed=?,status=? WHERE id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,hostDone); sqlite3_bind_int(st,2,clientDone); sqlite3_bind_text(st,3,nextStatus.c_str(),-1,SQLITE_TRANSIENT); sqlite3_bind_int(st,4,taskId); sqlite3_step(st); sqlite3_finalize(st);
                if(nextStatus=="completed") messaging::closeForTask(db,taskId,uid);
                execSql(db,"COMMIT;");
            } catch (...) { try { execSql(db,"ROLLBACK;"); } catch (...) {} sqlite3_close(db); throw; }
            sqlite3_close(db); return jsonResponse(200,"{\"ok\":true}");
        }

        if (req.method=="POST" && std::regex_match(req.path,match,std::regex(R"(^/api/tasks/([0-9]+)/reviews$)"))) {
            int taskId=std::stoi(match[1].str()); int uid=currentUserId(req); if (!uid) { sqlite3_close(db); return jsonError(401,"Sign in first."); }
            auto form=parseKeyValues(req.body); auto rating=parseInt(form["rating"]); std::string comment=trim(form["comment"]);
            if (!rating || *rating<1 || *rating>5 || comment.size()>600) { sqlite3_close(db); return jsonError(400,"Choose a 1-5 rating and keep the comment under 600 characters."); }
            sqlite3_stmt* st=nullptr; sqlite3_prepare_v2(db,"SELECT host_id,assigned_client_id,status FROM tasks WHERE id=?",-1,&st,nullptr); sqlite3_bind_int(st,1,taskId);
            if (sqlite3_step(st)!=SQLITE_ROW) { sqlite3_finalize(st); sqlite3_close(db); return jsonError(404,"Task not found."); }
            int hostId=sqlite3_column_int(st,0), clientId=sqlite3_column_type(st,1)==SQLITE_NULL?0:sqlite3_column_int(st,1); std::string status=columnText(st,2); sqlite3_finalize(st);
            if (status!="completed" || (uid!=hostId && uid!=clientId)) { sqlite3_close(db); return jsonError(403,"Reviews are available only after a completed task."); }
            int reviewed=uid==hostId?clientId:hostId;
            sqlite3_prepare_v2(db,"INSERT INTO reviews(task_id,reviewer_id,reviewed_user_id,rating,comment) VALUES(?,?,?,?,?)",-1,&st,nullptr); sqlite3_bind_int(st,1,taskId); sqlite3_bind_int(st,2,uid); sqlite3_bind_int(st,3,reviewed); sqlite3_bind_int(st,4,*rating); sqlite3_bind_text(st,5,comment.c_str(),-1,SQLITE_TRANSIENT); int rc=sqlite3_step(st); sqlite3_finalize(st); sqlite3_close(db);
            if (rc!=SQLITE_DONE) return jsonError(rc==SQLITE_CONSTRAINT?409:500,rc==SQLITE_CONSTRAINT?"You already reviewed this task.":"Could not save review.");
            return jsonResponse(201,"{\"ok\":true}");
        }

        if (req.method=="GET" && req.path=="/api/activity") {
            int uid=currentUserId(req); if (!uid) { sqlite3_close(db); return jsonError(401,"Sign in first."); }
            std::string body=activityJson(db,uid); sqlite3_close(db); return jsonResponse(200,body);
        }

        if (req.method=="GET" && startsWith(req.path,"/api/users/")) {
            std::string username=urlDecode(req.path.substr(std::string("/api/users/").size()));
            if (!validUsername(username)) { sqlite3_close(db); return jsonError(404,"User not found."); }
            std::string body=publicProfileJson(db,username); sqlite3_close(db); return body.empty()?jsonError(404,"User not found."):jsonResponse(200,body);
        }

        sqlite3_close(db);
        if (startsWith(req.path,"/api/")) return jsonError(404,"API route not found.");
        return jsonError(404,"Not found.");
    } catch (...) {
        sqlite3_close(db);
        throw;
    }
}

// Low-level socket helpers deliberately close each connection after one request; this keeps proxy behavior predictable.
void closeSocket(socket_t socket) {
#ifdef _WIN32
    closesocket(socket);
#else
    close(socket);
#endif
}

bool sendAll(socket_t socket, const std::string& data) {
    size_t sent=0;
    while (sent<data.size()) {
#ifdef _WIN32
        int n=send(socket,data.data()+sent,static_cast<int>(data.size()-sent),0);
#else
        ssize_t n=send(socket,data.data()+sent,data.size()-sent,MSG_NOSIGNAL);
#endif
        if (n<=0) return false;
        sent+=static_cast<size_t>(n);
    }
    return true;
}

bool receiveMore(socket_t socket, std::string& buffer, size_t maxBytes) {
    char chunk[8192];
#ifdef _WIN32
    int n=recv(socket,chunk,sizeof(chunk),0);
#else
    ssize_t n=recv(socket,chunk,sizeof(chunk),0);
#endif
    if (n<=0) return false;
    if (buffer.size()+static_cast<size_t>(n)>maxBytes) throw std::runtime_error("Request too large");
    buffer.append(chunk,static_cast<size_t>(n));
    return true;
}

bool readChunkedBody(socket_t socket, std::string buffer, std::string& body) {
    body.clear();
    while (true) {
        size_t lineEnd=buffer.find("\r\n");
        while (lineEnd==std::string::npos) { if (!receiveMore(socket,buffer,MAX_BODY_BYTES+MAX_HEADER_BYTES)) return false; lineEnd=buffer.find("\r\n"); }
        std::string sizeLine=trim(buffer.substr(0,lineEnd));
        size_t semicolon=sizeLine.find(';'); if (semicolon!=std::string::npos) sizeLine.resize(semicolon);
        char* end=nullptr; unsigned long chunkSize=std::strtoul(sizeLine.c_str(),&end,16);
        if (!end || *end!='\0') return false;
        buffer.erase(0,lineEnd+2);
        if (chunkSize==0) {
            if (startsWith(buffer,"\r\n")) return true;
            size_t trailers=buffer.find("\r\n\r\n");
            while (trailers==std::string::npos) { if (!receiveMore(socket,buffer,MAX_BODY_BYTES+MAX_HEADER_BYTES)) return true; trailers=buffer.find("\r\n\r\n"); }
            return true;
        }
        if (body.size()+chunkSize>MAX_BODY_BYTES) throw std::runtime_error("Request body too large");
        while (buffer.size()<chunkSize+2) if (!receiveMore(socket,buffer,MAX_BODY_BYTES+MAX_HEADER_BYTES)) return false;
        body.append(buffer.data(),chunkSize);
        if (buffer.substr(chunkSize,2)!="\r\n") return false;
        buffer.erase(0,chunkSize+2);
    }
}

struct ReadResult { bool ok=false; int status=400; std::string message="Bad request"; Request request; };

// Parses an incoming HTTP request, including normal and chunked request bodies.
ReadResult readRequest(socket_t socket, const std::string& remoteAddress) {
    ReadResult result; std::string buffer;
    try {
        size_t headerEnd=std::string::npos;
        while ((headerEnd=buffer.find("\r\n\r\n"))==std::string::npos) {
            if (!receiveMore(socket,buffer,MAX_HEADER_BYTES)) return result;
        }
        std::string headerText=buffer.substr(0,headerEnd); std::string remaining=buffer.substr(headerEnd+4);
        std::istringstream stream(headerText); std::string line;
        if (!std::getline(stream,line)) return result; if (!line.empty()&&line.back()=='\r') line.pop_back();
        std::istringstream first(line); Request req; first>>req.method>>req.target>>req.version; req.remoteAddress=remoteAddress;
        if (req.method.empty()||req.target.empty()||req.version.rfind("HTTP/",0)!=0) return result;
        while (std::getline(stream,line)) {
            if (!line.empty()&&line.back()=='\r') line.pop_back(); size_t colon=line.find(':'); if (colon==std::string::npos) continue;
            req.headers[lower(trim(line.substr(0,colon)))]=trim(line.substr(colon+1));
        }
        size_t q=req.target.find('?'); req.path=urlDecode(req.target.substr(0,q)); if (q!=std::string::npos) req.query=parseKeyValues(req.target.substr(q+1));
        auto expect=req.headers.find("expect"); if (expect!=req.headers.end()&&lower(expect->second).find("100-continue")!=std::string::npos) sendAll(socket,"HTTP/1.1 100 Continue\r\n\r\n");
        auto transfer=req.headers.find("transfer-encoding");
        if (transfer!=req.headers.end()&&lower(transfer->second).find("chunked")!=std::string::npos) {
            if (!readChunkedBody(socket,remaining,req.body)) return result;
        } else {
            size_t needed=0; auto length=req.headers.find("content-length");
            if (length!=req.headers.end()) {
                try { needed=static_cast<size_t>(std::stoull(trim(length->second))); } catch (...) { return result; }
                if (needed>MAX_BODY_BYTES) { result.status=413; result.message="Request body too large"; return result; }
                while (remaining.size()<needed) if (!receiveMore(socket,remaining,MAX_BODY_BYTES)) return result;
                req.body=remaining.substr(0,needed);
            }
        }
        result.ok=true; result.request=std::move(req); return result;
    } catch (const std::exception& e) {
        result.status=413; result.message=e.what(); return result;
    }
}

std::string statusText(int status) {
    switch(status) {
        case 200:return "OK"; case 201:return "Created"; case 204:return "No Content"; case 400:return "Bad Request";
        case 401:return "Unauthorized"; case 403:return "Forbidden"; case 404:return "Not Found"; case 409:return "Conflict";
        case 405:return "Method Not Allowed"; case 413:return "Payload Too Large"; case 429:return "Too Many Requests"; case 500:return "Internal Server Error";
        default:return "OK";
    }
}

void writeResponse(socket_t socket, Response response, bool apiRequest) {
    std::ostringstream head;
    head << "HTTP/1.1 " << response.status << ' ' << statusText(response.status) << "\r\n";
    if (response.status!=204) head << "Content-Type: " << response.contentType << "\r\n";
    head << "Content-Length: " << response.body.size() << "\r\n"
         << "Connection: close\r\n"
         << "X-Content-Type-Options: nosniff\r\n"
         << "X-Frame-Options: DENY\r\n"
         << "Referrer-Policy: same-origin\r\n"
         << "Permissions-Policy: geolocation=(self)\r\n"
         << "Content-Security-Policy: default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; connect-src 'self'; font-src 'self'; frame-ancestors 'none'; base-uri 'self'; form-action 'self'\r\n";
    if (apiRequest) head << "Cache-Control: no-store\r\n";
    for (const auto& [name,value]:response.headers) head << name << ": " << value << "\r\n";
    head << "\r\n";
    sendAll(socket,head.str());
    if (!response.body.empty()) sendAll(socket,response.body);
}

void configureClientTimeouts(socket_t socket) {
#ifdef _WIN32
    DWORD timeout=15000; setsockopt(socket,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout)); setsockopt(socket,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout));
#else
    timeval timeout{15,0}; setsockopt(socket,SOL_SOCKET,SO_RCVTIMEO,&timeout,sizeof(timeout)); setsockopt(socket,SOL_SOCKET,SO_SNDTIMEO,&timeout,sizeof(timeout));
#endif
}

// Handles one client connection safely so a bad request cannot crash the server.
void handleClient(socket_t client, std::string remoteAddress) {
    configureClientTimeouts(client);
    try {
        ReadResult parsed=readRequest(client,remoteAddress);
        if (!parsed.ok) {
            Response response=jsonError(parsed.status,parsed.message); writeResponse(client,response,true); closeSocket(client); return;
        }
        bool api=startsWith(parsed.request.path,"/api/");
        Response response;
        try { response=routeRequest(parsed.request); }
        catch (const std::exception& e) { std::cerr << "Request error: " << e.what() << '\n'; response=api?jsonError(500,"The server could not complete that request."):Response{500,"text/plain; charset=utf-8","Internal server error",{}}; }
        catch (...) { std::cerr << "Unknown request error\n"; response=api?jsonError(500,"The server could not complete that request."):Response{500,"text/plain; charset=utf-8","Internal server error",{}}; }
        writeResponse(client,response,api);
    } catch (const std::exception& e) { std::cerr << "Connection error: " << e.what() << '\n'; }
    catch (...) { std::cerr << "Unknown connection error\n"; }
    closeSocket(client);
}

// Starts the Bounty Board server and accepts incoming browser connections.
int main(int argc, char* argv[]) {
    bool migrateOnly=argc==2 && std::string(argv[1])=="--migrate-messages";
    if(argc>1 && !migrateOnly) { std::cerr << "Usage: bounty_board_server [--migrate-messages]\n"; return 1; }
#ifndef _WIN32
    signal(SIGPIPE,SIG_IGN);
#endif
#ifdef _WIN32
    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2,2),&wsaData)!=0) { std::cerr << "WSAStartup failed\n"; return 1; }
#endif
    try { message_crypto::key.load(); initializeDatabase(); }
    catch (const std::exception& e) { std::cerr << "Database initialization failed: " << e.what() << '\n'; return 1; }

    if(migrateOnly) { std::cout << "Message encryption initialized; migration complete.\n"; return 0; }

    int port=5000;
    if (const char* value=std::getenv("PORT")) { try { port=std::stoi(value); } catch (...) {} }

    socket_t server=socket(AF_INET,SOCK_STREAM,0);
    if (server==INVALID_SOCKET_FD) { std::cerr << "Could not create server socket\n"; return 1; }
    int yes=1;
#ifdef _WIN32
    setsockopt(server,SOL_SOCKET,SO_REUSEADDR,reinterpret_cast<const char*>(&yes),sizeof(yes));
#else
    setsockopt(server,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes));
#endif
    sockaddr_in address{}; address.sin_family=AF_INET; address.sin_addr.s_addr=htonl(INADDR_ANY); address.sin_port=htons(static_cast<uint16_t>(port));
    if (bind(server,reinterpret_cast<sockaddr*>(&address),sizeof(address))<0 || listen(server,64)<0) { std::cerr << "Could not bind/listen on port " << port << "\n"; closeSocket(server); return 1; }

    std::cout << "Bounty Board server running on http://localhost:" << port << "\n";
    std::cout << "Database: " << DB_PATH.string() << "\n";
    std::cout << "Press Ctrl+C to stop.\n";

    while (true) {
        sockaddr_in clientAddress{};
#ifdef _WIN32
        int length=sizeof(clientAddress);
#else
        socklen_t length=sizeof(clientAddress);
#endif
        socket_t client=accept(server,reinterpret_cast<sockaddr*>(&clientAddress),&length);
        if (client==INVALID_SOCKET_FD) continue;
        char ip[INET_ADDRSTRLEN]={0}; inet_ntop(AF_INET,&clientAddress.sin_addr,ip,sizeof(ip));
        std::thread(handleClient,client,std::string(ip)).detach();
    }

    closeSocket(server);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
