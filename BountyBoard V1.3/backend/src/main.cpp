#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int PORT = 5000;
constexpr int PBKDF2_ITERATIONS = 120000;
const std::string DB_PATH = std::string(DATA_DIR) + "/bountyboard.db";
const std::string SCHEMA_PATH = std::string(FRONTEND_DIR) + "/database/schema.sql";
const std::string SEED_ACCOUNTS_PATH = std::string(FRONTEND_DIR) + "/database/seed/accounts.json";
const std::string SEED_TASKS_PATH = std::string(FRONTEND_DIR) + "/database/seed/tasks.json";
const std::string SEED_REVIEWS_PATH = std::string(FRONTEND_DIR) + "/database/seed/reviews.json";

struct HttpRequest {
    std::string method;
    std::string path;
    std::string query;
    std::unordered_map<std::string, std::string> headers;
    std::string body;
};

struct HttpResponse {
    int status = 200;
    std::string contentType = "application/json; charset=utf-8";
    std::string body = "{}";
    std::vector<std::pair<std::string, std::string>> headers;
};

struct AuthUser {
    int id = 0;
    std::string username;
    std::string displayName;
    std::string role;
};

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::string trim(const std::string& value) {
    const auto start = value.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    const auto end = value.find_last_not_of(" \t\r\n");
    return value.substr(start, end - start + 1);
}

std::string jsonEscape(const std::string& input) {
    std::ostringstream out;
    for (unsigned char c : input) {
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
                    out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(c)
                        << std::dec << std::setfill(' ');
                } else {
                    out << static_cast<char>(c);
                }
        }
    }
    return out.str();
}

std::string jsonString(const std::string& value) {
    return "\"" + jsonEscape(value) + "\"";
}


struct JsonValue {
    enum class Type { Null, String, Number, Boolean, Object, Array };
    Type type = Type::Null;
    std::string stringValue;
    double numberValue = 0.0;
    bool boolValue = false;
    std::map<std::string, JsonValue> objectValue;
    std::vector<JsonValue> arrayValue;
    bool isObject() const { return type == Type::Object; }
    bool isArray() const { return type == Type::Array; }
    bool isString() const { return type == Type::String; }
    bool isNumber() const { return type == Type::Number; }
    bool isBoolean() const { return type == Type::Boolean; }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& input) : input_(input) {}
    JsonValue parse() {
        skipWhitespace();
        JsonValue value = parseValue();
        skipWhitespace();
        if (pos_ != input_.size()) fail("Unexpected characters after JSON value");
        return value;
    }
private:
    const std::string& input_;
    size_t pos_ = 0;
    [[noreturn]] void fail(const std::string& message) const {
        throw std::runtime_error(message + " at character " + std::to_string(pos_));
    }
    void skipWhitespace() {
        while (pos_ < input_.size() && std::isspace(static_cast<unsigned char>(input_[pos_]))) ++pos_;
    }
    char peek() const { return pos_ < input_.size() ? input_[pos_] : '\0'; }
    bool consume(char expected) {
        skipWhitespace();
        if (peek() == expected) { ++pos_; return true; }
        return false;
    }
    JsonValue parseValue() {
        skipWhitespace();
        const char c = peek();
        if (c == '"') return parseStringValue();
        if (c == '{') return parseObject();
        if (c == '[') return parseArray();
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) return parseNumber();
        if (input_.compare(pos_, 4, "true") == 0) { pos_ += 4; JsonValue v; v.type=JsonValue::Type::Boolean; v.boolValue=true; return v; }
        if (input_.compare(pos_, 5, "false") == 0) { pos_ += 5; JsonValue v; v.type=JsonValue::Type::Boolean; v.boolValue=false; return v; }
        if (input_.compare(pos_, 4, "null") == 0) { pos_ += 4; return JsonValue{}; }
        fail("Invalid JSON value");
    }
    std::string parseString() {
        skipWhitespace();
        if (peek() != '"') fail("Expected string");
        ++pos_;
        std::string out;
        while (pos_ < input_.size()) {
            const char c = input_[pos_++];
            if (c == '"') return out;
            if (c != '\\') { out.push_back(c); continue; }
            if (pos_ >= input_.size()) fail("Invalid escape sequence");
            const char e = input_[pos_++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > input_.size()) fail("Invalid unicode escape");
                    const std::string hex = input_.substr(pos_, 4); pos_ += 4;
                    char* end = nullptr; const long code = std::strtol(hex.c_str(), &end, 16);
                    if (!end || *end != '\0') fail("Invalid unicode escape");
                    out.push_back(code >= 0 && code <= 0x7f ? static_cast<char>(code) : '?');
                    break;
                }
                default: fail("Unsupported escape sequence");
            }
        }
        fail("Unterminated string");
    }
    JsonValue parseStringValue() { JsonValue v; v.type=JsonValue::Type::String; v.stringValue=parseString(); return v; }
    JsonValue parseNumber() {
        skipWhitespace(); const size_t start=pos_;
        if (peek()=='-') ++pos_;
        while (std::isdigit(static_cast<unsigned char>(peek()))) ++pos_;
        if (peek()=='.') { ++pos_; while (std::isdigit(static_cast<unsigned char>(peek()))) ++pos_; }
        if (peek()=='e' || peek()=='E') { ++pos_; if (peek()=='+' || peek()=='-') ++pos_; while (std::isdigit(static_cast<unsigned char>(peek()))) ++pos_; }
        try { JsonValue v; v.type=JsonValue::Type::Number; v.numberValue=std::stod(input_.substr(start,pos_-start)); return v; }
        catch (...) { fail("Invalid number"); }
    }
    JsonValue parseObject() {
        if (!consume('{')) fail("Expected object");
        JsonValue v; v.type=JsonValue::Type::Object; skipWhitespace(); if (consume('}')) return v;
        while (true) {
            const std::string key=parseString(); if (!consume(':')) fail("Expected ':' after object key");
            v.objectValue[key]=parseValue(); skipWhitespace(); if (consume('}')) break; if (!consume(',')) fail("Expected ',' between object entries");
        }
        return v;
    }
    JsonValue parseArray() {
        if (!consume('[')) fail("Expected array");
        JsonValue v; v.type=JsonValue::Type::Array; skipWhitespace(); if (consume(']')) return v;
        while (true) { v.arrayValue.push_back(parseValue()); skipWhitespace(); if (consume(']')) break; if (!consume(',')) fail("Expected ',' between array values"); }
        return v;
    }
};

const JsonValue* jsonField(const JsonValue& object, const std::string& key) {
    if (!object.isObject()) return nullptr;
    const auto it=object.objectValue.find(key); return it==object.objectValue.end()?nullptr:&it->second;
}
std::string jsonFieldString(const JsonValue& object,const std::string& key,const std::string& fallback="") {
    const JsonValue* v=jsonField(object,key); return v&&v->isString()?v->stringValue:fallback;
}
int jsonFieldInt(const JsonValue& object,const std::string& key,int fallback=0) {
    const JsonValue* v=jsonField(object,key); return v&&v->isNumber()?static_cast<int>(v->numberValue):fallback;
}
bool jsonFieldBool(const JsonValue& object,const std::string& key,bool fallback=false) {
    const JsonValue* v=jsonField(object,key); return v&&v->isBoolean()?v->boolValue:fallback;
}


std::string statusText(int status) {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 409: return "Conflict";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

HttpResponse errorResponse(int status, const std::string& message) {
    return {status, "application/json; charset=utf-8", "{\"error\":" + jsonString(message) + "}", {}};
}

bool sendAll(int fd, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        const ssize_t n = send(fd, data.data() + sent, data.size() - sent, 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

void sendResponse(int fd, const HttpResponse& response) {
    std::ostringstream out;
    out << "HTTP/1.1 " << response.status << ' ' << statusText(response.status) << "\r\n";
    out << "Content-Type: " << response.contentType << "\r\n";
    out << "Content-Length: " << response.body.size() << "\r\n";
    out << "Connection: close\r\n";
    out << "X-Content-Type-Options: nosniff\r\n";
    for (const auto& [name, value] : response.headers) {
        out << name << ": " << value << "\r\n";
    }
    out << "\r\n" << response.body;
    sendAll(fd, out.str());
}

std::optional<HttpRequest> readRequest(int fd) {
    std::string data;
    char buffer[8192];
    size_t headerEnd = std::string::npos;
    size_t contentLength = 0;

    while (true) {
        const ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
        if (n <= 0) return std::nullopt;
        data.append(buffer, static_cast<size_t>(n));

        if (headerEnd == std::string::npos) {
            headerEnd = data.find("\r\n\r\n");
            if (headerEnd != std::string::npos) {
                const std::string headersOnly = data.substr(0, headerEnd);
                std::istringstream hs(headersOnly);
                std::string line;
                std::getline(hs, line); // request line
                while (std::getline(hs, line)) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    const auto colon = line.find(':');
                    if (colon == std::string::npos) continue;
                    const std::string name = lower(trim(line.substr(0, colon)));
                    const std::string value = trim(line.substr(colon + 1));
                    if (name == "content-length") {
                        try { contentLength = static_cast<size_t>(std::stoul(value)); }
                        catch (...) { contentLength = 0; }
                    }
                }
            }
        }

        if (headerEnd != std::string::npos && data.size() >= headerEnd + 4 + contentLength) break;
        if (data.size() > 2 * 1024 * 1024) return std::nullopt;
    }

    HttpRequest request;
    const std::string head = data.substr(0, headerEnd);
    request.body = data.substr(headerEnd + 4, contentLength);

    std::istringstream stream(head);
    std::string requestLine;
    std::getline(stream, requestLine);
    if (!requestLine.empty() && requestLine.back() == '\r') requestLine.pop_back();

    std::istringstream requestLineStream(requestLine);
    std::string target;
    std::string version;
    requestLineStream >> request.method >> target >> version;
    if (request.method.empty() || target.empty()) return std::nullopt;

    const auto q = target.find('?');
    request.path = q == std::string::npos ? target : target.substr(0, q);
    request.query = q == std::string::npos ? "" : target.substr(q + 1);

    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        request.headers[lower(trim(line.substr(0, colon)))] = trim(line.substr(colon + 1));
    }

    return request;
}

std::string urlDecode(const std::string& input) {
    std::string output;
    output.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '+') {
            output.push_back(' ');
        } else if (input[i] == '%' && i + 2 < input.size()) {
            const std::string hex = input.substr(i + 1, 2);
            char* end = nullptr;
            const long value = std::strtol(hex.c_str(), &end, 16);
            if (end && *end == '\0') {
                output.push_back(static_cast<char>(value));
                i += 2;
            } else {
                output.push_back(input[i]);
            }
        } else {
            output.push_back(input[i]);
        }
    }
    return output;
}

std::unordered_map<std::string, std::string> parseForm(const std::string& body) {
    std::unordered_map<std::string, std::string> values;
    std::stringstream ss(body);
    std::string pair;
    while (std::getline(ss, pair, '&')) {
        const auto equals = pair.find('=');
        const std::string key = urlDecode(pair.substr(0, equals));
        const std::string value = equals == std::string::npos ? "" : urlDecode(pair.substr(equals + 1));
        values[key] = value;
    }
    return values;
}

std::string getCookie(const HttpRequest& request, const std::string& name) {
    const auto it = request.headers.find("cookie");
    if (it == request.headers.end()) return "";
    std::stringstream ss(it->second);
    std::string part;
    while (std::getline(ss, part, ';')) {
        const auto equals = part.find('=');
        if (equals == std::string::npos) continue;
        if (trim(part.substr(0, equals)) == name) return trim(part.substr(equals + 1));
    }
    return "";
}

sqlite3* openDatabase() {
    sqlite3* db = nullptr;
    if (sqlite3_open(DB_PATH.c_str(), &db) != SQLITE_OK) {
        std::cerr << "SQLite open error: " << sqlite3_errmsg(db) << '\n';
        if (db) sqlite3_close(db);
        return nullptr;
    }
    sqlite3_busy_timeout(db, 4000);
    sqlite3_exec(db, "PRAGMA foreign_keys=ON;", nullptr, nullptr, nullptr);
    return db;
}

bool execSql(sqlite3* db, const std::string& sql) {
    char* error = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &error);
    if (rc != SQLITE_OK) {
        std::cerr << "SQLite error: " << (error ? error : "unknown") << '\n';
        sqlite3_free(error);
        return false;
    }
    return true;
}

std::string readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return "";
    std::ostringstream out;
    out << file.rdbuf();
    return out.str();
}

std::string hexEncode(const unsigned char* data, size_t length) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(length * 2);
    for (size_t i = 0; i < length; ++i) {
        out.push_back(digits[(data[i] >> 4) & 0x0F]);
        out.push_back(digits[data[i] & 0x0F]);
    }
    return out;
}

std::vector<unsigned char> hexDecode(const std::string& input) {
    std::vector<unsigned char> out;
    if (input.size() % 2 != 0) return out;
    out.reserve(input.size() / 2);
    for (size_t i = 0; i < input.size(); i += 2) {
        const std::string byte = input.substr(i, 2);
        char* end = nullptr;
        const long value = std::strtol(byte.c_str(), &end, 16);
        if (!end || *end != '\0') return {};
        out.push_back(static_cast<unsigned char>(value));
    }
    return out;
}

std::pair<std::string, std::string> createPasswordHash(const std::string& password) {
    unsigned char salt[16];
    unsigned char hash[32];
    if (RAND_bytes(salt, sizeof(salt)) != 1) throw std::runtime_error("RAND_bytes failed");
    if (PKCS5_PBKDF2_HMAC(password.c_str(), static_cast<int>(password.size()), salt, sizeof(salt),
                          PBKDF2_ITERATIONS, EVP_sha256(), sizeof(hash), hash) != 1) {
        throw std::runtime_error("PBKDF2 failed");
    }
    return {hexEncode(salt, sizeof(salt)), hexEncode(hash, sizeof(hash))};
}

bool verifyPassword(const std::string& password, const std::string& saltHex, const std::string& expectedHash) {
    const auto salt = hexDecode(saltHex);
    if (salt.empty()) return false;
    unsigned char hash[32];
    if (PKCS5_PBKDF2_HMAC(password.c_str(), static_cast<int>(password.size()), salt.data(), static_cast<int>(salt.size()),
                          PBKDF2_ITERATIONS, EVP_sha256(), sizeof(hash), hash) != 1) {
        return false;
    }
    return hexEncode(hash, sizeof(hash)) == expectedHash;
}

std::string randomToken() {
    unsigned char bytes[32];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) throw std::runtime_error("RAND_bytes failed");
    return hexEncode(bytes, sizeof(bytes));
}

long long unixNow() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string sqliteText(sqlite3_stmt* stmt, int col) {
    const unsigned char* text = sqlite3_column_text(stmt, col);
    return text ? reinterpret_cast<const char*>(text) : "";
}

std::optional<AuthUser> authUser(const HttpRequest& request) {
    const std::string token = getCookie(request, "session");
    if (token.empty()) return std::nullopt;

    sqlite3* db = openDatabase();
    if (!db) return std::nullopt;
    sqlite3_stmt* stmt = nullptr;
    const char* sql = "SELECT u.id,u.username,u.display_name,u.role FROM sessions s JOIN users u ON u.id=s.user_id WHERE s.token=? AND s.expires_at>?";
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, token.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, unixNow());

    std::optional<AuthUser> user;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        user = AuthUser{sqlite3_column_int(stmt, 0), sqliteText(stmt, 1), sqliteText(stmt, 2), sqliteText(stmt, 3)};
    }
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return user;
}

std::string authJson(const AuthUser& user) {
    return "{\"id\":" + std::to_string(user.id) +
           ",\"username\":" + jsonString(user.username) +
           ",\"displayName\":" + jsonString(user.displayName) +
           ",\"role\":" + jsonString(user.role) + "}";
}

bool validUsername(const std::string& username) {
    if (username.size() < 3 || username.size() > 30) return false;
    return std::all_of(username.begin(), username.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

std::string createSession(sqlite3* db, int userId) {
    const std::string token = randomToken();
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "INSERT INTO sessions(token,user_id,expires_at) VALUES(?,?,?)", -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, token.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, userId);
    sqlite3_bind_int64(stmt, 3, unixNow() + 7 * 24 * 60 * 60);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return token;
}

std::optional<AuthUser> userById(sqlite3* db, int id) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "SELECT id,username,display_name,role FROM users WHERE id=?", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, id);
    std::optional<AuthUser> user;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        user = AuthUser{sqlite3_column_int(stmt, 0), sqliteText(stmt, 1), sqliteText(stmt, 2), sqliteText(stmt, 3)};
    }
    sqlite3_finalize(stmt);
    return user;
}

bool databaseNeedsSeed(sqlite3* db) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM users", -1, &stmt, nullptr);
    int count = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) count = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return count == 0;
}

JsonValue loadSeedJson(const std::string& path) {
    const std::string source = readFile(path);
    if (source.empty()) throw std::runtime_error("Could not read seed file: " + path);
    JsonValue root = JsonParser(source).parse();
    if (!root.isArray()) throw std::runtime_error("Seed file must contain a JSON array: " + path);
    return root;
}

void seedAccounts(sqlite3* db, std::map<std::string, int>& userIds) {
    const JsonValue root = loadSeedJson(SEED_ACCOUNTS_PATH);
    for (const JsonValue& entry : root.arrayValue) {
        if (!entry.isObject()) throw std::runtime_error("Every account seed entry must be a JSON object.");
        const std::string username = trim(jsonFieldString(entry, "username"));
        const std::string displayName = trim(jsonFieldString(entry, "displayName"));
        const std::string role = lower(trim(jsonFieldString(entry, "role")));
        const std::string password = jsonFieldString(entry, "password");
        if (!validUsername(username)) throw std::runtime_error("Invalid seed username: " + username);
        if (displayName.size() < 2 || displayName.size() > 60) throw std::runtime_error("Invalid displayName for seed account: " + username);
        if (role != "host" && role != "client") throw std::runtime_error("Invalid role for seed account: " + username);
        if (password.size() < 8) throw std::runtime_error("Seed password must be at least 8 characters: " + username);
        const auto [salt, hash] = createPasswordHash(password);
        sqlite3_stmt* stmt = nullptr;
        sqlite3_prepare_v2(db, "INSERT INTO users(username,display_name,role,password_hash,password_salt) VALUES(?,?,?,?,?)", -1, &stmt, nullptr);
        sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, displayName.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, role.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, hash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, salt.c_str(), -1, SQLITE_TRANSIENT);
        const int rc = sqlite3_step(stmt); sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) throw std::runtime_error("Could not insert seed account: " + username);
        userIds[lower(username)] = static_cast<int>(sqlite3_last_insert_rowid(db));
    }
}

void seedTasks(sqlite3* db, const std::map<std::string, int>& userIds, std::map<std::string, int>& taskIds) {
    const JsonValue root = loadSeedJson(SEED_TASKS_PATH);
    size_t index = 0;
    for (const JsonValue& entry : root.arrayValue) {
        ++index;
        if (!entry.isObject()) throw std::runtime_error("Every task seed entry must be a JSON object.");
        const std::string key = trim(jsonFieldString(entry, "seedKey", "task-" + std::to_string(index)));
        const std::string hostUsername = lower(trim(jsonFieldString(entry, "hostUsername")));
        const std::string title = trim(jsonFieldString(entry, "title"));
        const std::string description = trim(jsonFieldString(entry, "description"));
        const std::string category = trim(jsonFieldString(entry, "category"));
        const int budget = jsonFieldInt(entry, "budget");
        const std::string paymentMethod = trim(jsonFieldString(entry, "paymentMethod"));
        const std::string deadline = trim(jsonFieldString(entry, "deadline"));
        const std::string status = lower(trim(jsonFieldString(entry, "status", "open")));
        const std::string assignedUsername = lower(trim(jsonFieldString(entry, "assignedClientUsername")));
        const bool hostCompleted = jsonFieldBool(entry, "hostCompleted", false);
        const bool clientCompleted = jsonFieldBool(entry, "clientCompleted", false);
        const auto hostIt=userIds.find(hostUsername);
        if (hostIt==userIds.end()) throw std::runtime_error("Task '"+key+"' references unknown hostUsername: "+hostUsername);
        if (title.size()<4 || description.size()<10 || category.empty() || budget<=0 || paymentMethod.empty()) throw std::runtime_error("Task '"+key+"' has missing or invalid fields.");
        if (status!="open" && status!="assigned" && status!="completed" && status!="cancelled") throw std::runtime_error("Task '"+key+"' has invalid status: "+status);
        int assignedClientId=0;
        if (!assignedUsername.empty()) {
            const auto clientIt=userIds.find(assignedUsername);
            if (clientIt==userIds.end()) throw std::runtime_error("Task '"+key+"' references unknown assignedClientUsername: "+assignedUsername);
            assignedClientId=clientIt->second;
        }
        if ((status=="assigned" || status=="completed") && assignedClientId==0) throw std::runtime_error("Task '"+key+"' must provide assignedClientUsername for assigned/completed status.");
        sqlite3_stmt* stmt=nullptr;
        sqlite3_prepare_v2(db, "INSERT INTO tasks(host_id,title,description,category,budget,payment_method,deadline,status,assigned_client_id,host_completed,client_completed) VALUES(?,?,?,?,?,?,?,?,?,?,?)", -1, &stmt, nullptr);
        sqlite3_bind_int(stmt,1,hostIt->second); sqlite3_bind_text(stmt,2,title.c_str(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(stmt,3,description.c_str(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,4,category.c_str(),-1,SQLITE_TRANSIENT); sqlite3_bind_int(stmt,5,budget); sqlite3_bind_text(stmt,6,paymentMethod.c_str(),-1,SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt,7,deadline.c_str(),-1,SQLITE_TRANSIENT); sqlite3_bind_text(stmt,8,status.c_str(),-1,SQLITE_TRANSIENT);
        if (assignedClientId) sqlite3_bind_int(stmt,9,assignedClientId); else sqlite3_bind_null(stmt,9);
        sqlite3_bind_int(stmt,10,hostCompleted?1:0); sqlite3_bind_int(stmt,11,clientCompleted?1:0);
        const int rc=sqlite3_step(stmt); sqlite3_finalize(stmt);
        if (rc!=SQLITE_DONE) throw std::runtime_error("Could not insert seed task: "+key);
        const int taskId=static_cast<int>(sqlite3_last_insert_rowid(db)); taskIds[key]=taskId;
        if (assignedClientId) {
            sqlite3_stmt* app=nullptr; sqlite3_prepare_v2(db,"INSERT OR IGNORE INTO applications(task_id,client_id,status) VALUES(?,?,'accepted')",-1,&app,nullptr);
            sqlite3_bind_int(app,1,taskId); sqlite3_bind_int(app,2,assignedClientId); sqlite3_step(app); sqlite3_finalize(app);
        }
    }
}

void seedReviews(sqlite3* db, const std::map<std::string, int>& userIds, const std::map<std::string, int>& taskIds) {
    if (!fs::exists(SEED_REVIEWS_PATH)) return;
    const JsonValue root=loadSeedJson(SEED_REVIEWS_PATH);
    for (const JsonValue& entry:root.arrayValue) {
        if (!entry.isObject()) throw std::runtime_error("Every review seed entry must be a JSON object.");
        const std::string taskKey=trim(jsonFieldString(entry,"taskKey"));
        const std::string reviewerUsername=lower(trim(jsonFieldString(entry,"reviewerUsername")));
        const std::string revieweeUsername=lower(trim(jsonFieldString(entry,"revieweeUsername")));
        const int rating=jsonFieldInt(entry,"rating"); const std::string comment=trim(jsonFieldString(entry,"comment"));
        const auto taskIt=taskIds.find(taskKey); const auto reviewerIt=userIds.find(reviewerUsername); const auto revieweeIt=userIds.find(revieweeUsername);
        if (taskIt==taskIds.end()) throw std::runtime_error("Review references unknown taskKey: "+taskKey);
        if (reviewerIt==userIds.end()) throw std::runtime_error("Review references unknown reviewerUsername: "+reviewerUsername);
        if (revieweeIt==userIds.end()) throw std::runtime_error("Review references unknown revieweeUsername: "+revieweeUsername);
        if (rating<1 || rating>5 || comment.empty()) throw std::runtime_error("Review for task '"+taskKey+"' has invalid fields.");
        sqlite3_stmt* stmt=nullptr; sqlite3_prepare_v2(db,"INSERT INTO reviews(task_id,reviewer_id,reviewee_id,rating,comment) VALUES(?,?,?,?,?)",-1,&stmt,nullptr);
        sqlite3_bind_int(stmt,1,taskIt->second); sqlite3_bind_int(stmt,2,reviewerIt->second); sqlite3_bind_int(stmt,3,revieweeIt->second); sqlite3_bind_int(stmt,4,rating); sqlite3_bind_text(stmt,5,comment.c_str(),-1,SQLITE_TRANSIENT);
        const int rc=sqlite3_step(stmt); sqlite3_finalize(stmt); if (rc!=SQLITE_DONE) throw std::runtime_error("Could not insert review for task: "+taskKey);
    }
}

bool seedFromFiles(sqlite3* db) {
    std::map<std::string,int> userIds; std::map<std::string,int> taskIds;
    if (!execSql(db,"BEGIN TRANSACTION;")) return false;
    try {
        seedAccounts(db,userIds); seedTasks(db,userIds,taskIds); seedReviews(db,userIds,taskIds);
        if (!execSql(db,"COMMIT;")) return false;
        std::cout << "Loaded development seed data from database/seed/.\n";
        return true;
    } catch (const std::exception& e) {
        execSql(db,"ROLLBACK;"); std::cerr << "Seed data error: " << e.what() << '\n'; return false;
    }
}

bool initializeDatabase() {
    fs::create_directories(DATA_DIR);
    sqlite3* db=openDatabase(); if (!db) return false;
    const std::string schema=readFile(SCHEMA_PATH);
    if (schema.empty()) { std::cerr << "Could not read schema: " << SCHEMA_PATH << '\n'; sqlite3_close(db); return false; }
    if (!execSql(db,schema)) { sqlite3_close(db); return false; }
    sqlite3_exec(db,"DELETE FROM sessions WHERE expires_at < strftime('%s','now');",nullptr,nullptr,nullptr);
    if (databaseNeedsSeed(db) && !seedFromFiles(db)) { sqlite3_close(db); return false; }
    sqlite3_close(db); return true;
}

bool hasSuffix(const std::string& value, const std::string& suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string mimeType(const std::string& path) {
    if (hasSuffix(path, ".html")) return "text/html; charset=utf-8";
    if (hasSuffix(path, ".css")) return "text/css; charset=utf-8";
    if (hasSuffix(path, ".js")) return "application/javascript; charset=utf-8";
    if (hasSuffix(path, ".svg")) return "image/svg+xml";
    if (hasSuffix(path, ".png")) return "image/png";
    if (hasSuffix(path, ".md")) return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

HttpResponse serveStatic(const std::string& requestPath) {
    std::string relative = requestPath == "/" ? "index.html" : requestPath.substr(1);
    if (relative.find("..") != std::string::npos) return errorResponse(403, "Forbidden");
    const fs::path fullPath = fs::path(FRONTEND_DIR) / relative;
    if (!fs::exists(fullPath) || !fs::is_regular_file(fullPath)) return errorResponse(404, "Not found");
    const std::string content = readFile(fullPath.string());
    return {200, mimeType(fullPath.string()), content, {}};
}

HttpResponse apiMe(const HttpRequest& request) {
    const auto user = authUser(request);
    if (!user) return {200, "application/json; charset=utf-8", "{\"user\":null}", {}};
    return {200, "application/json; charset=utf-8", "{\"user\":" + authJson(*user) + "}", {}};
}

HttpResponse apiRegister(const HttpRequest& request) {
    const auto form = parseForm(request.body);
    const std::string username = form.count("username") ? trim(form.at("username")) : "";
    const std::string displayName = form.count("displayName") ? trim(form.at("displayName")) : "";
    const std::string password = form.count("password") ? form.at("password") : "";
    const std::string role = form.count("role") ? lower(form.at("role")) : "";

    if (!validUsername(username)) return errorResponse(400, "Username must be 3-30 letters, numbers, underscores, or hyphens.");
    if (displayName.size() < 2 || displayName.size() > 60) return errorResponse(400, "Display name must be 2-60 characters.");
    if (password.size() < 8) return errorResponse(400, "Password must be at least 8 characters.");
    if (role != "host" && role != "client") return errorResponse(400, "Choose Host or Client.");

    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    try {
        const auto [salt, hash] = createPasswordHash(password);
        sqlite3_stmt* stmt = nullptr;
        sqlite3_prepare_v2(db, "INSERT INTO users(username,display_name,role,password_hash,password_salt) VALUES(?,?,?,?,?)", -1, &stmt, nullptr);
        sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, displayName.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, role.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 4, hash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 5, salt.c_str(), -1, SQLITE_TRANSIENT);
        const int rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc == SQLITE_CONSTRAINT) {
            sqlite3_close(db);
            return errorResponse(409, "That username is already in use.");
        }
        if (rc != SQLITE_DONE) {
            sqlite3_close(db);
            return errorResponse(500, "Could not create account.");
        }
        const int id = static_cast<int>(sqlite3_last_insert_rowid(db));
        const std::string token = createSession(db, id);
        const auto user = userById(db, id);
        sqlite3_close(db);
        HttpResponse response{201, "application/json; charset=utf-8", "{\"user\":" + authJson(*user) + "}", {}};
        response.headers.push_back({"Set-Cookie", "session=" + token + "; Path=/; HttpOnly; SameSite=Lax; Max-Age=604800"});
        return response;
    } catch (...) {
        sqlite3_close(db);
        return errorResponse(500, "Could not create account.");
    }
}

HttpResponse apiLogin(const HttpRequest& request) {
    const auto form = parseForm(request.body);
    const std::string username = form.count("username") ? trim(form.at("username")) : "";
    const std::string password = form.count("password") ? form.at("password") : "";
    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");

    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "SELECT id,username,display_name,role,password_hash,password_salt FROM users WHERE username=?", -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, username.c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        sqlite3_close(db);
        return errorResponse(401, "Invalid username or password.");
    }
    const int id = sqlite3_column_int(stmt, 0);
    AuthUser user{id, sqliteText(stmt, 1), sqliteText(stmt, 2), sqliteText(stmt, 3)};
    const std::string hash = sqliteText(stmt, 4);
    const std::string salt = sqliteText(stmt, 5);
    sqlite3_finalize(stmt);

    if (!verifyPassword(password, salt, hash)) {
        sqlite3_close(db);
        return errorResponse(401, "Invalid username or password.");
    }
    const std::string token = createSession(db, id);
    sqlite3_close(db);
    HttpResponse response{200, "application/json; charset=utf-8", "{\"user\":" + authJson(user) + "}", {}};
    response.headers.push_back({"Set-Cookie", "session=" + token + "; Path=/; HttpOnly; SameSite=Lax; Max-Age=604800"});
    return response;
}

HttpResponse apiLogout(const HttpRequest& request) {
    const std::string token = getCookie(request, "session");
    if (!token.empty()) {
        sqlite3* db = openDatabase();
        if (db) {
            sqlite3_stmt* stmt = nullptr;
            sqlite3_prepare_v2(db, "DELETE FROM sessions WHERE token=?", -1, &stmt, nullptr);
            sqlite3_bind_text(stmt, 1, token.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_step(stmt);
            sqlite3_finalize(stmt);
            sqlite3_close(db);
        }
    }
    HttpResponse response{200, "application/json; charset=utf-8", "{\"ok\":true}", {}};
    response.headers.push_back({"Set-Cookie", "session=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0"});
    return response;
}

HttpResponse apiProfileUpdate(const HttpRequest& request) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    const auto form = parseForm(request.body);
    const std::string displayName = form.count("displayName") ? trim(form.at("displayName")) : "";
    if (displayName.size() < 2 || displayName.size() > 60) return errorResponse(400, "Display name must be 2-60 characters.");

    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "UPDATE users SET display_name=? WHERE id=?", -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, displayName.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 2, user->id);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    const auto updated = userById(db, user->id);
    sqlite3_close(db);
    return {200, "application/json; charset=utf-8", "{\"user\":" + authJson(*updated) + "}", {}};
}

HttpResponse apiTasks(const HttpRequest& request) {
    const auto current = authUser(request);
    const int currentId = current ? current->id : 0;
    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");

    const char* sql = R"SQL(
        SELECT t.id,t.title,t.description,t.category,t.budget,t.payment_method,COALESCE(t.deadline,''),t.status,
               u.id,u.display_name,u.username,
               COALESCE(ROUND((SELECT AVG(r.rating) FROM reviews r WHERE r.reviewee_id=u.id),1),0),
               (SELECT COUNT(*) FROM reviews r WHERE r.reviewee_id=u.id),
               COALESCE((SELECT a.status FROM applications a WHERE a.task_id=t.id AND a.client_id=? LIMIT 1),'')
        FROM tasks t JOIN users u ON u.id=t.host_id
        WHERE t.status='open'
        ORDER BY t.created_at DESC, t.id DESC
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, currentId);

    std::ostringstream out;
    out << "{\"tasks\":[";
    bool first = true;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) out << ',';
        first = false;
        const int hostId = sqlite3_column_int(stmt, 8);
        out << '{'
            << "\"id\":" << sqlite3_column_int(stmt, 0) << ','
            << "\"title\":" << jsonString(sqliteText(stmt, 1)) << ','
            << "\"description\":" << jsonString(sqliteText(stmt, 2)) << ','
            << "\"category\":" << jsonString(sqliteText(stmt, 3)) << ','
            << "\"budget\":" << sqlite3_column_int(stmt, 4) << ','
            << "\"paymentMethod\":" << jsonString(sqliteText(stmt, 5)) << ','
            << "\"deadline\":" << jsonString(sqliteText(stmt, 6)) << ','
            << "\"status\":" << jsonString(sqliteText(stmt, 7)) << ','
            << "\"hostId\":" << hostId << ','
            << "\"hostName\":" << jsonString(sqliteText(stmt, 9)) << ','
            << "\"hostUsername\":" << jsonString(sqliteText(stmt, 10)) << ','
            << "\"hostRating\":" << sqlite3_column_double(stmt, 11) << ','
            << "\"hostReviewCount\":" << sqlite3_column_int(stmt, 12) << ','
            << "\"applicationStatus\":" << jsonString(sqliteText(stmt, 13)) << ','
            << "\"isOwner\":" << (currentId != 0 && currentId == hostId ? "true" : "false")
            << '}';
    }
    out << "]}";
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return {200, "application/json; charset=utf-8", out.str(), {}};
}

HttpResponse apiCreateTask(const HttpRequest& request) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    if (user->role != "host") return errorResponse(403, "Only Hosts can create tasks.");
    const auto form = parseForm(request.body);
    const std::string title = form.count("title") ? trim(form.at("title")) : "";
    const std::string description = form.count("description") ? trim(form.at("description")) : "";
    const std::string category = form.count("category") ? trim(form.at("category")) : "";
    const std::string payment = form.count("paymentMethod") ? trim(form.at("paymentMethod")) : "";
    const std::string deadline = form.count("deadline") ? trim(form.at("deadline")) : "";
    int budget = 0;
    try { budget = std::stoi(form.count("budget") ? form.at("budget") : "0"); } catch (...) { budget = 0; }
    if (title.size() < 4 || description.size() < 10 || category.empty() || payment.empty() || budget <= 0) {
        return errorResponse(400, "Please complete all task fields with valid values.");
    }

    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "INSERT INTO tasks(host_id,title,description,category,budget,payment_method,deadline) VALUES(?,?,?,?,?,?,?)", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, user->id);
    sqlite3_bind_text(stmt, 2, title.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, description.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 4, category.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 5, budget);
    sqlite3_bind_text(stmt, 6, payment.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 7, deadline.c_str(), -1, SQLITE_TRANSIENT);
    const int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    const int id = static_cast<int>(sqlite3_last_insert_rowid(db));
    sqlite3_close(db);
    if (rc != SQLITE_DONE) return errorResponse(500, "Could not create task.");
    return {201, "application/json; charset=utf-8", "{\"id\":" + std::to_string(id) + "}", {}};
}

HttpResponse apiApply(const HttpRequest& request, int taskId) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    if (user->role != "client") return errorResponse(403, "Only Clients can apply for tasks.");
    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");

    sqlite3_stmt* check = nullptr;
    sqlite3_prepare_v2(db, "SELECT host_id,status FROM tasks WHERE id=?", -1, &check, nullptr);
    sqlite3_bind_int(check, 1, taskId);
    if (sqlite3_step(check) != SQLITE_ROW) {
        sqlite3_finalize(check); sqlite3_close(db); return errorResponse(404, "Task not found.");
    }
    const int hostId = sqlite3_column_int(check, 0);
    const std::string status = sqliteText(check, 1);
    sqlite3_finalize(check);
    if (hostId == user->id) { sqlite3_close(db); return errorResponse(400, "You cannot apply to your own task."); }
    if (status != "open") { sqlite3_close(db); return errorResponse(409, "This task is no longer open."); }

    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "INSERT INTO applications(task_id,client_id) VALUES(?,?)", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, taskId);
    sqlite3_bind_int(stmt, 2, user->id);
    const int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    if (rc == SQLITE_CONSTRAINT) return errorResponse(409, "You already applied to this task.");
    if (rc != SQLITE_DONE) return errorResponse(500, "Could not submit application.");
    return {201, "application/json; charset=utf-8", "{\"ok\":true,\"status\":\"pending\"}", {}};
}

HttpResponse apiMyTasks(const HttpRequest& request) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    if (user->role != "host") return errorResponse(403, "Host account required.");
    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    const char* sql = R"SQL(
        SELECT t.id,t.title,t.status,t.budget,t.payment_method,COALESCE(t.deadline,''),t.host_completed,t.client_completed,
               COALESCE(c.display_name,''),
               (SELECT COUNT(*) FROM applications a WHERE a.task_id=t.id),
               EXISTS(SELECT 1 FROM reviews r WHERE r.task_id=t.id AND r.reviewer_id=?)
        FROM tasks t LEFT JOIN users c ON c.id=t.assigned_client_id
        WHERE t.host_id=? ORDER BY t.created_at DESC,t.id DESC
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, user->id);
    sqlite3_bind_int(stmt, 2, user->id);
    std::ostringstream out;
    out << "{\"tasks\":[";
    bool first = true;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) out << ',';
        first = false;
        out << '{'
            << "\"id\":" << sqlite3_column_int(stmt, 0) << ','
            << "\"title\":" << jsonString(sqliteText(stmt, 1)) << ','
            << "\"status\":" << jsonString(sqliteText(stmt, 2)) << ','
            << "\"budget\":" << sqlite3_column_int(stmt, 3) << ','
            << "\"paymentMethod\":" << jsonString(sqliteText(stmt, 4)) << ','
            << "\"deadline\":" << jsonString(sqliteText(stmt, 5)) << ','
            << "\"hostCompleted\":" << (sqlite3_column_int(stmt, 6) ? "true" : "false") << ','
            << "\"clientCompleted\":" << (sqlite3_column_int(stmt, 7) ? "true" : "false") << ','
            << "\"assignedClient\":" << jsonString(sqliteText(stmt, 8)) << ','
            << "\"applicationCount\":" << sqlite3_column_int(stmt, 9) << ','
            << "\"reviewed\":" << (sqlite3_column_int(stmt, 10) ? "true" : "false")
            << '}';
    }
    out << "]}";
    sqlite3_finalize(stmt); sqlite3_close(db);
    return {200, "application/json; charset=utf-8", out.str(), {}};
}

HttpResponse apiMyApplications(const HttpRequest& request) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    if (user->role != "client") return errorResponse(403, "Client account required.");
    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    const char* sql = R"SQL(
        SELECT a.id,a.status,t.id,t.title,t.status,t.budget,t.payment_method,COALESCE(t.deadline,''),u.display_name,
               t.host_completed,t.client_completed,
               EXISTS(SELECT 1 FROM reviews r WHERE r.task_id=t.id AND r.reviewer_id=?)
        FROM applications a JOIN tasks t ON t.id=a.task_id JOIN users u ON u.id=t.host_id
        WHERE a.client_id=? ORDER BY a.created_at DESC,a.id DESC
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, user->id);
    sqlite3_bind_int(stmt, 2, user->id);
    std::ostringstream out;
    out << "{\"applications\":[";
    bool first = true;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) out << ',';
        first = false;
        out << '{'
            << "\"applicationId\":" << sqlite3_column_int(stmt, 0) << ','
            << "\"applicationStatus\":" << jsonString(sqliteText(stmt, 1)) << ','
            << "\"taskId\":" << sqlite3_column_int(stmt, 2) << ','
            << "\"title\":" << jsonString(sqliteText(stmt, 3)) << ','
            << "\"taskStatus\":" << jsonString(sqliteText(stmt, 4)) << ','
            << "\"budget\":" << sqlite3_column_int(stmt, 5) << ','
            << "\"paymentMethod\":" << jsonString(sqliteText(stmt, 6)) << ','
            << "\"deadline\":" << jsonString(sqliteText(stmt, 7)) << ','
            << "\"hostName\":" << jsonString(sqliteText(stmt, 8)) << ','
            << "\"hostCompleted\":" << (sqlite3_column_int(stmt, 9) ? "true" : "false") << ','
            << "\"clientCompleted\":" << (sqlite3_column_int(stmt, 10) ? "true" : "false") << ','
            << "\"reviewed\":" << (sqlite3_column_int(stmt, 11) ? "true" : "false")
            << '}';
    }
    out << "]}";
    sqlite3_finalize(stmt); sqlite3_close(db);
    return {200, "application/json; charset=utf-8", out.str(), {}};
}

HttpResponse apiTaskApplications(const HttpRequest& request, int taskId) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    if (user->role != "host") return errorResponse(403, "Host account required.");
    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    sqlite3_stmt* owner = nullptr;
    sqlite3_prepare_v2(db, "SELECT 1 FROM tasks WHERE id=? AND host_id=?", -1, &owner, nullptr);
    sqlite3_bind_int(owner, 1, taskId);
    sqlite3_bind_int(owner, 2, user->id);
    const bool owns = sqlite3_step(owner) == SQLITE_ROW;
    sqlite3_finalize(owner);
    if (!owns) { sqlite3_close(db); return errorResponse(403, "You can only view applicants for your own tasks."); }

    const char* sql = R"SQL(
        SELECT a.id,a.status,u.id,u.display_name,u.username,
               COALESCE(ROUND((SELECT AVG(r.rating) FROM reviews r WHERE r.reviewee_id=u.id),1),0),
               (SELECT COUNT(*) FROM reviews r WHERE r.reviewee_id=u.id)
        FROM applications a JOIN users u ON u.id=a.client_id
        WHERE a.task_id=? ORDER BY a.created_at ASC
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, taskId);
    std::ostringstream out;
    out << "{\"applications\":[";
    bool first = true;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) out << ',';
        first = false;
        out << '{'
            << "\"id\":" << sqlite3_column_int(stmt, 0) << ','
            << "\"status\":" << jsonString(sqliteText(stmt, 1)) << ','
            << "\"clientId\":" << sqlite3_column_int(stmt, 2) << ','
            << "\"clientName\":" << jsonString(sqliteText(stmt, 3)) << ','
            << "\"username\":" << jsonString(sqliteText(stmt, 4)) << ','
            << "\"rating\":" << sqlite3_column_double(stmt, 5) << ','
            << "\"reviewCount\":" << sqlite3_column_int(stmt, 6)
            << '}';
    }
    out << "]}";
    sqlite3_finalize(stmt); sqlite3_close(db);
    return {200, "application/json; charset=utf-8", out.str(), {}};
}

HttpResponse apiApplicationDecision(const HttpRequest& request, int applicationId) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    if (user->role != "host") return errorResponse(403, "Host account required.");
    const auto form = parseForm(request.body);
    const std::string decision = form.count("decision") ? lower(form.at("decision")) : "";
    if (decision != "accepted" && decision != "rejected") return errorResponse(400, "Decision must be accepted or rejected.");

    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db,
        "SELECT a.task_id,a.client_id,a.status,t.host_id,t.status FROM applications a JOIN tasks t ON t.id=a.task_id WHERE a.id=?", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, applicationId);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt); sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); sqlite3_close(db); return errorResponse(404, "Application not found.");
    }
    const int taskId = sqlite3_column_int(stmt, 0);
    const int clientId = sqlite3_column_int(stmt, 1);
    const std::string appStatus = sqliteText(stmt, 2);
    const int hostId = sqlite3_column_int(stmt, 3);
    const std::string taskStatus = sqliteText(stmt, 4);
    sqlite3_finalize(stmt);
    if (hostId != user->id) { sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); sqlite3_close(db); return errorResponse(403, "Not your task."); }
    if (appStatus != "pending" || taskStatus != "open") { sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); sqlite3_close(db); return errorResponse(409, "This application can no longer be changed."); }

    if (decision == "rejected") {
        sqlite3_prepare_v2(db, "UPDATE applications SET status='rejected' WHERE id=?", -1, &stmt, nullptr);
        sqlite3_bind_int(stmt, 1, applicationId);
        sqlite3_step(stmt); sqlite3_finalize(stmt);
    } else {
        sqlite3_prepare_v2(db, "UPDATE applications SET status=CASE WHEN id=? THEN 'accepted' ELSE 'rejected' END WHERE task_id=?", -1, &stmt, nullptr);
        sqlite3_bind_int(stmt, 1, applicationId);
        sqlite3_bind_int(stmt, 2, taskId);
        sqlite3_step(stmt); sqlite3_finalize(stmt);
        sqlite3_prepare_v2(db, "UPDATE tasks SET status='assigned',assigned_client_id=? WHERE id=?", -1, &stmt, nullptr);
        sqlite3_bind_int(stmt, 1, clientId);
        sqlite3_bind_int(stmt, 2, taskId);
        sqlite3_step(stmt); sqlite3_finalize(stmt);
    }
    sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
    sqlite3_close(db);
    return {200, "application/json; charset=utf-8", "{\"ok\":true}", {}};
}

HttpResponse apiCancelTask(const HttpRequest& request, int taskId) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    if (user->role != "host") return errorResponse(403, "Host account required.");
    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "UPDATE tasks SET status='cancelled' WHERE id=? AND host_id=? AND status='open'", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, taskId);
    sqlite3_bind_int(stmt, 2, user->id);
    sqlite3_step(stmt);
    const int changes = sqlite3_changes(db);
    sqlite3_finalize(stmt); sqlite3_close(db);
    if (changes == 0) return errorResponse(409, "Only your open tasks can be cancelled.");
    return {200, "application/json; charset=utf-8", "{\"ok\":true}", {}};
}

HttpResponse apiCompleteTask(const HttpRequest& request, int taskId) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "SELECT host_id,assigned_client_id,status,host_completed,client_completed FROM tasks WHERE id=?", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, taskId);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt); sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); sqlite3_close(db); return errorResponse(404, "Task not found.");
    }
    const int hostId = sqlite3_column_int(stmt, 0);
    const int clientId = sqlite3_column_type(stmt, 1) == SQLITE_NULL ? 0 : sqlite3_column_int(stmt, 1);
    const std::string status = sqliteText(stmt, 2);
    int hostDone = sqlite3_column_int(stmt, 3);
    int clientDone = sqlite3_column_int(stmt, 4);
    sqlite3_finalize(stmt);
    if (status != "assigned") { sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); sqlite3_close(db); return errorResponse(409, "Only assigned tasks can be completed."); }
    if (user->id == hostId) hostDone = 1;
    else if (user->id == clientId) clientDone = 1;
    else { sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr); sqlite3_close(db); return errorResponse(403, "You are not part of this task."); }

    const bool complete = hostDone && clientDone;
    sqlite3_prepare_v2(db, "UPDATE tasks SET host_completed=?,client_completed=?,status=? WHERE id=?", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, hostDone);
    sqlite3_bind_int(stmt, 2, clientDone);
    sqlite3_bind_text(stmt, 3, complete ? "completed" : "assigned", -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 4, taskId);
    sqlite3_step(stmt); sqlite3_finalize(stmt);
    sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
    sqlite3_close(db);
    return {200, "application/json; charset=utf-8", std::string("{\"ok\":true,\"completed\":") + (complete ? "true" : "false") + "}", {}};
}

HttpResponse apiReviewTask(const HttpRequest& request, int taskId) {
    const auto user = authUser(request);
    if (!user) return errorResponse(401, "Please sign in first.");
    const auto form = parseForm(request.body);
    int rating = 0;
    try { rating = std::stoi(form.count("rating") ? form.at("rating") : "0"); } catch (...) { rating = 0; }
    const std::string comment = form.count("comment") ? trim(form.at("comment")) : "";
    if (rating < 1 || rating > 5 || comment.size() < 3) return errorResponse(400, "Choose a 1-5 rating and add a short review.");

    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "SELECT host_id,assigned_client_id,status FROM tasks WHERE id=?", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, taskId);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt); sqlite3_close(db); return errorResponse(404, "Task not found.");
    }
    const int hostId = sqlite3_column_int(stmt, 0);
    const int clientId = sqlite3_column_type(stmt, 1) == SQLITE_NULL ? 0 : sqlite3_column_int(stmt, 1);
    const std::string status = sqliteText(stmt, 2);
    sqlite3_finalize(stmt);
    if (status != "completed") { sqlite3_close(db); return errorResponse(409, "Reviews can only be left after completion."); }
    int reviewee = 0;
    if (user->id == hostId) reviewee = clientId;
    else if (user->id == clientId) reviewee = hostId;
    else { sqlite3_close(db); return errorResponse(403, "You are not part of this task."); }

    sqlite3_prepare_v2(db, "INSERT INTO reviews(task_id,reviewer_id,reviewee_id,rating,comment) VALUES(?,?,?,?,?)", -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, taskId);
    sqlite3_bind_int(stmt, 2, user->id);
    sqlite3_bind_int(stmt, 3, reviewee);
    sqlite3_bind_int(stmt, 4, rating);
    sqlite3_bind_text(stmt, 5, comment.c_str(), -1, SQLITE_TRANSIENT);
    const int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt); sqlite3_close(db);
    if (rc == SQLITE_CONSTRAINT) return errorResponse(409, "You already reviewed this completed task.");
    if (rc != SQLITE_DONE) return errorResponse(500, "Could not save review.");
    return {201, "application/json; charset=utf-8", "{\"ok\":true}", {}};
}

HttpResponse apiUserReviews(int userId) {
    sqlite3* db = openDatabase();
    if (!db) return errorResponse(500, "Database unavailable.");
    const char* sql = R"SQL(
        SELECT r.rating,r.comment,r.created_at,u.display_name,t.title
        FROM reviews r JOIN users u ON u.id=r.reviewer_id JOIN tasks t ON t.id=r.task_id
        WHERE r.reviewee_id=? ORDER BY r.created_at DESC,r.id DESC
    )SQL";
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    sqlite3_bind_int(stmt, 1, userId);
    std::ostringstream out;
    out << "{\"reviews\":[";
    bool first = true;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (!first) out << ',';
        first = false;
        out << '{'
            << "\"rating\":" << sqlite3_column_int(stmt, 0) << ','
            << "\"comment\":" << jsonString(sqliteText(stmt, 1)) << ','
            << "\"createdAt\":" << jsonString(sqliteText(stmt, 2)) << ','
            << "\"reviewerName\":" << jsonString(sqliteText(stmt, 3)) << ','
            << "\"taskTitle\":" << jsonString(sqliteText(stmt, 4))
            << '}';
    }
    out << "]}";
    sqlite3_finalize(stmt); sqlite3_close(db);
    return {200, "application/json; charset=utf-8", out.str(), {}};
}

HttpResponse routeRequest(const HttpRequest& request) {
    if (request.path == "/api/health" && request.method == "GET") {
        return {200, "application/json; charset=utf-8", "{\"ok\":true,\"service\":\"Bounty Board C++ API\"}", {}};
    }
    if (request.path == "/api/me" && request.method == "GET") return apiMe(request);
    if (request.path == "/api/register" && request.method == "POST") return apiRegister(request);
    if (request.path == "/api/login" && request.method == "POST") return apiLogin(request);
    if (request.path == "/api/logout" && request.method == "POST") return apiLogout(request);
    if (request.path == "/api/profile" && request.method == "POST") return apiProfileUpdate(request);
    if (request.path == "/api/tasks" && request.method == "GET") return apiTasks(request);
    if (request.path == "/api/tasks" && request.method == "POST") return apiCreateTask(request);
    if (request.path == "/api/my/tasks" && request.method == "GET") return apiMyTasks(request);
    if (request.path == "/api/my/applications" && request.method == "GET") return apiMyApplications(request);

    std::smatch match;
    if (std::regex_match(request.path, match, std::regex(R"(^/api/tasks/([0-9]+)/apply$)")) && request.method == "POST")
        return apiApply(request, std::stoi(match[1]));
    if (std::regex_match(request.path, match, std::regex(R"(^/api/tasks/([0-9]+)/applications$)")) && request.method == "GET")
        return apiTaskApplications(request, std::stoi(match[1]));
    if (std::regex_match(request.path, match, std::regex(R"(^/api/applications/([0-9]+)/decision$)")) && request.method == "POST")
        return apiApplicationDecision(request, std::stoi(match[1]));
    if (std::regex_match(request.path, match, std::regex(R"(^/api/tasks/([0-9]+)/cancel$)")) && request.method == "POST")
        return apiCancelTask(request, std::stoi(match[1]));
    if (std::regex_match(request.path, match, std::regex(R"(^/api/tasks/([0-9]+)/complete$)")) && request.method == "POST")
        return apiCompleteTask(request, std::stoi(match[1]));
    if (std::regex_match(request.path, match, std::regex(R"(^/api/tasks/([0-9]+)/review$)")) && request.method == "POST")
        return apiReviewTask(request, std::stoi(match[1]));
    if (std::regex_match(request.path, match, std::regex(R"(^/api/users/([0-9]+)/reviews$)")) && request.method == "GET")
        return apiUserReviews(std::stoi(match[1]));

    if (request.path.rfind("/api/", 0) == 0) return errorResponse(404, "API endpoint not found.");
    return serveStatic(request.path);
}

void handleClient(int clientFd) {
    const auto request = readRequest(clientFd);
    if (!request) {
        close(clientFd);
        return;
    }
    try {
        sendResponse(clientFd, routeRequest(*request));
    } catch (const std::exception& e) {
        std::cerr << "Request error: " << e.what() << '\n';
        sendResponse(clientFd, errorResponse(500, "Unexpected server error."));
    }
    close(clientFd);
}

} // namespace

int main() {
    if (!initializeDatabase()) {
        std::cerr << "Database initialization failed.\n";
        return 1;
    }

    const int serverFd = socket(AF_INET, SOCK_STREAM, 0);
    if (serverFd < 0) {
        std::cerr << "Could not create server socket.\n";
        return 1;
    }

    int reuse = 1;
    setsockopt(serverFd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = INADDR_ANY;
    address.sin_port = htons(PORT);

    if (bind(serverFd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
        std::cerr << "Could not bind port " << PORT << ". Is another server already running?\n";
        close(serverFd);
        return 1;
    }
    if (listen(serverFd, 64) < 0) {
        std::cerr << "Could not listen on port " << PORT << ".\n";
        close(serverFd);
        return 1;
    }

    std::cout << "\nBounty Board project-status server is running.\n";
    std::cout << "Open http://localhost:" << PORT << "\n";
    std::cout << "Development accounts/tasks come from database/seed/*.json on a fresh database.\n";
    std::cout << "Default Host:   hostdemo / Password123!\n";
    std::cout << "Default Client: clientdemo / Password123!\n";
    std::cout << "Press Ctrl+C to stop.\n\n";

    while (true) {
        sockaddr_in clientAddress{};
        socklen_t clientLength = sizeof(clientAddress);
        const int clientFd = accept(serverFd, reinterpret_cast<sockaddr*>(&clientAddress), &clientLength);
        if (clientFd < 0) continue;
        std::thread(handleClient, clientFd).detach();
    }

    close(serverFd);
    return 0;
}
