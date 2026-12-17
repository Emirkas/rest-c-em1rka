// ============================================================================
// Интеграционные проверки курьерского модуля: настоящий rest_server,
// HTTP-запросы и SQLite.
//
// Проверки 17–20 из задания + дополнительные (I1–I8).
//
// Тест сам запускает rest_server в новом временном каталоге (своя база
// data/rest.db) на свободном порту 127.0.0.1, проверяет ответы и записи в
// базе и останавливает только свой экземпляр. Рабочая база пользователя и
// порт 8080 не затрагиваются. При успехе временный каталог удаляется.
//
// Перед запуском в каталоге создаётся база со «старой» схемой works (без
// work_type) и двумя записями — так проверяется миграция.
//
// Запуск:  ctest --test-dir <build> -R courier_integration --output-on-failure
//     или  <build>/courier_integration_tests <путь к rest_server>
// ============================================================================

#include "../src/lib/httplib.h"
#include "../src/database.hpp"
#include "../src/modules/individual/variant_mine.hpp"
#include "courier_fixtures.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using TaskVariant::detail::JsonValue;
using CourierFixtures::CONTROL_JSON;
using CourierFixtures::CONTROL_RESPONSE;
using CourierFixtures::replace_once;

// ---------------------------------------------------------------------------
// Мини-фреймворк (как в модульных проверках).
// ---------------------------------------------------------------------------
static std::vector<std::string> g_failures;

#define CHECK(cond) \
    do { if (!(cond)) g_failures.push_back(std::string("line ") + std::to_string(__LINE__) + ": " #cond); } while (0)

#define CHECK_EQ(a, b) \
    do { auto va_ = (a); auto vb_ = (b); \
         if (!(va_ == vb_)) { std::ostringstream os_; \
             os_ << "line " << __LINE__ << ": " #a " == " #b "  [" << va_ << " vs " << vb_ << "]"; \
             g_failures.push_back(os_.str()); } \
    } while (0)

// ---------------------------------------------------------------------------
// Свободный порт на 127.0.0.1 (выдаёт ОС).
// ---------------------------------------------------------------------------
static int find_free_port() {
#ifdef _WIN32
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 0;
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    int port = 0;
    if (bind(s, (sockaddr*)&a, sizeof a) == 0) {
        socklen_t len = sizeof a;
        if (getsockname(s, (sockaddr*)&a, &len) == 0) port = ntohs(a.sin_port);
    }
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
    return port;
}

// ---------------------------------------------------------------------------
// Дочерний процесс rest_server: свой рабочий каталог, порт, лог.
// ---------------------------------------------------------------------------
class ServerProcess {
public:
    bool start(const fs::path& exe, const fs::path& workdir, int port, const fs::path& log) {
        port_ = port;
#ifdef _WIN32
        SetEnvironmentVariableA("REST_HOST", "127.0.0.1");
        SetEnvironmentVariableA("REST_PORT", std::to_string(port).c_str());
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE h = CreateFileW(log.wstring().c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = h;
        si.hStdError = h;
        std::wstring cmd = L"\"" + exe.wstring() + L"\"";
        BOOL ok = CreateProcessW(exe.wstring().c_str(), cmd.data(), nullptr, nullptr, TRUE,
                                 CREATE_NO_WINDOW, nullptr, workdir.wstring().c_str(), &si, &pi_);
        CloseHandle(h);
        started_ = ok != 0;
#else
        pid_ = fork();
        if (pid_ == 0) {
            if (chdir(workdir.c_str()) != 0) _exit(126);
            setenv("REST_HOST", "127.0.0.1", 1);
            setenv("REST_PORT", std::to_string(port).c_str(), 1);
            int fd = open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); }
            execl(exe.c_str(), exe.c_str(), (char*)nullptr);
            _exit(127);
        }
        started_ = pid_ > 0;
#endif
        return started_;
    }

    bool running() {
        if (!started_) return false;
#ifdef _WIN32
        return WaitForSingleObject(pi_.hProcess, 0) == WAIT_TIMEOUT;
#else
        int st = 0;
        return waitpid(pid_, &st, WNOHANG) == 0;
#endif
    }

    void stop() {
        if (!started_) return;
#ifdef _WIN32
        TerminateProcess(pi_.hProcess, 0);
        WaitForSingleObject(pi_.hProcess, 5000);
        CloseHandle(pi_.hThread);
        CloseHandle(pi_.hProcess);
#else
        kill(pid_, SIGTERM);
        int st = 0;
        waitpid(pid_, &st, 0);
#endif
        started_ = false;
    }

    int port() const { return port_; }
    ~ServerProcess() { stop(); }

private:
    bool started_ = false;
    int port_ = 0;
#ifdef _WIN32
    PROCESS_INFORMATION pi_{};
#else
    pid_t pid_ = -1;
#endif
};

// ---------------------------------------------------------------------------
// HTTP-клиент поверх httplib.
// ---------------------------------------------------------------------------
struct Reply {
    bool        ok = false;     // ответ получен
    int         status = 0;
    std::string body;
    std::string content_type;
    std::string error;
};

static Reply http(int port, const std::string& method, const std::string& path,
                  const std::string& body = "", const std::string& auth = "") {
    httplib::Client cli("127.0.0.1", port);
    cli.set_connection_timeout(3, 0);
    cli.set_read_timeout(15, 0);
    httplib::Headers h;
    if (!auth.empty()) h.emplace("Authorization", auth);
    httplib::Result r = method == "GET" ? cli.Get(path, h)
                                        : cli.Post(path, h, body, "application/json");
    Reply out;
    if (!r) { out.error = httplib::to_string(r.error()); return out; }
    out.ok = true;
    out.status = r->status;
    out.body = r->body;
    out.content_type = r->get_header_value("Content-Type");
    return out;
}

static std::string bearer(const std::string& token) { return "Bearer " + token; }

static JsonValue J(const std::string& text) {
    JsonValue v;
    std::string err;
    if (!TaskVariant::detail::parse_json(text, v, err))
        g_failures.push_back("response is not valid JSON: " + err + " | " + text.substr(0, 200));
    return v;
}

static std::string str_of(const JsonValue* v) { return v ? v->text : std::string("<missing>"); }
static long long  int_of(const JsonValue* v) { return v ? (long long)v->integer : -1; }

// id всех элементов JSON-массива истории.
static std::vector<long long> ids_of(const std::string& body) {
    std::vector<long long> ids;
    JsonValue v = J(body);
    for (const auto& item : v.items) ids.push_back(int_of(item.get("id")));
    return ids;
}

static bool contains(const std::vector<long long>& v, long long x) {
    for (long long y : v) if (y == x) return true;
    return false;
}

static long long scalar(const std::string& sql, const std::vector<std::string>& args = {}) {
    auto r = db_row(sql, args);
    return r.empty() || r[0].empty() ? -1 : std::stoll(r[0]);
}

static long long works_count() { return scalar("SELECT COUNT(*) FROM works;"); }

static std::string login(int port, const std::string& user, const std::string& pass) {
    Reply r = http(port, "POST", "/api/v1.1/auth/login",
                   "{\"username\":\"" + user + "\",\"password\":\"" + pass + "\"}");
    if (!r.ok || r.status != 200) return "";
    return str_of(J(r.body).get("token"));
}

// Ждёт ответа /health от своего процесса.
static bool wait_ready(ServerProcess& srv) {
    for (int i = 0; i < 100; ++i) {
        if (!srv.running()) return false;
        Reply r = http(srv.port(), "GET", "/health");
        if (r.ok && r.status == 200) return srv.running();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

static std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// ---------------------------------------------------------------------------
// Старая схема базы (до миграции) с двумя записями неизвестного типа.
// ---------------------------------------------------------------------------
static bool create_legacy_db(const fs::path& path) {
    sqlite3* old = nullptr;
    if (sqlite3_open(path.string().c_str(), &old) != SQLITE_OK) return false;
    int rc = sqlite3_exec(old,
        "CREATE TABLE users (id INTEGER PRIMARY KEY AUTOINCREMENT, username TEXT UNIQUE,"
        "  password TEXT, role TEXT DEFAULT 'user');"
        "CREATE TABLE sessions (token TEXT PRIMARY KEY, user_id INTEGER, expires_at TEXT);"
        "CREATE TABLE works (id INTEGER PRIMARY KEY AUTOINCREMENT, user_id INTEGER,"
        "  datetime TEXT, input_json TEXT, result_json TEXT);"
        "CREATE TABLE logs (id INTEGER PRIMARY KEY AUTOINCREMENT, datetime TEXT,"
        "  status TEXT, message TEXT);"
        "INSERT INTO users (id,username,password,role) VALUES (100,'legacy_user','x$y','user');"
        "INSERT INTO works (user_id,datetime,input_json,result_json) VALUES"
        "  (100,'2025-01-01 10:00:00','{\"data\":[1,2,3]}','{\"count\":3}'),"
        "  (100,'2025-01-02 10:00:00','{\"marketing_spend\":10000.0}','{\"roas\":2.5}');",
        nullptr, nullptr, nullptr);
    sqlite3_close(old);
    return rc == SQLITE_OK;
}

// ---------------------------------------------------------------------------
// Общее состояние сценария.
// ---------------------------------------------------------------------------
struct Ctx {
    fs::path exe, work, db_path, log;
    ServerProcess server;
    int port = 0;
    std::string tok_user, tok_admin, tok_second;
    std::string user_id;
    long long courier_row = 0;
};

struct Step { std::string id, name; std::function<void(Ctx&)> body; };

static const char* CALC = "/api/v1.1/works/calc-individual";
static const char* HIST = "/api/v1.1/works/history-individual";

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: courier_integration_tests <path to rest_server>\n";
        return 2;
    }
    if (!load_sqlite_dll()) { std::cerr << "SQLite is not available\n"; return 2; }

    Ctx ctx;
    ctx.exe = fs::absolute(argv[1]);
    if (!fs::exists(ctx.exe)) { std::cerr << "server binary not found: " << ctx.exe << "\n"; return 2; }

    // Отдельный рабочий каталог: сервер создаст в нём data/rest.db.
    auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    ctx.work = fs::temp_directory_path() / ("rest-c-courier-it-" + std::to_string(stamp));
    fs::create_directories(ctx.work / "data");
    ctx.db_path = ctx.work / "data" / "rest.db";
    ctx.log = ctx.work / "server.log";
    std::cout << "Work dir: " << ctx.work.string() << "\n";

    if (!create_legacy_db(ctx.db_path)) { std::cerr << "cannot create legacy test DB\n"; return 2; }

    auto start_server = [&ctx]() {
        ctx.port = find_free_port();
        if (ctx.port == 0) return false;
        // Порт должен молчать до старта: так мы точно говорим со своим процессом.
        if (http(ctx.port, "GET", "/health").ok) return false;
        return ctx.server.start(ctx.exe, ctx.work, ctx.port, ctx.log) && wait_ready(ctx.server);
    };

    if (!start_server()) {
        std::cerr << "[FAIL] server did not start. Log:\n" << read_file(ctx.log) << "\n";
        return 1;
    }
    std::cout << "Server: http://127.0.0.1:" << ctx.port << "\n\n";

    // Соединение теста с той же базой (только для проверок).
    if (sqlite3_open(ctx.db_path.string().c_str(), &db) != SQLITE_OK) {
        std::cerr << "cannot open test DB\n";
        return 1;
    }
    sqlite3_exec(db, "PRAGMA busy_timeout=3000;", nullptr, nullptr, nullptr);

    std::vector<Step> steps = {

    {"I1", "Миграция старой базы: work_type добавлен, старые записи сохранены как legacy", [](Ctx& c) {
        bool has = false;
        for (auto& col : db_all("PRAGMA table_info(works);"))
            if (col.size() > 1 && col[1] == "work_type") has = true;
        CHECK(has);
        CHECK_EQ(scalar("SELECT COUNT(*) FROM works WHERE work_type=?;", {WORK_TYPE_LEGACY}), 2LL);
        CHECK_EQ(scalar("SELECT COUNT(*) FROM works WHERE input_json='{\"data\":[1,2,3]}';"), 1LL);
        Reply h = http(c.port, "GET", "/api/v1.1/history?limit=10");
        CHECK_EQ(h.status, 200);
        std::vector<long long> ids = ids_of(h.body);
        CHECK(contains(ids, 1) && contains(ids, 2));     // прежняя выдача для старых записей
    }},

    {"I2", "Штатные маршруты: /health, вход, формат ошибок, run-tests 20/20", [](Ctx& c) {
        Reply h = http(c.port, "GET", "/health");
        CHECK_EQ(h.status, 200);
        CHECK_EQ(h.body, std::string("{\"status\":\"ok\"}"));
        CHECK_EQ(http(c.port, "GET", "/api/v1.1/counters").status, 200);

        c.tok_user  = login(c.port, "user1", "user1");
        c.tok_admin = login(c.port, "admin1", "admin1");
        CHECK(!c.tok_user.empty() && !c.tok_admin.empty());
        Reply reg = http(c.port, "POST", "/api/v1.1/auth/register",
                         "{\"username\":\"it_second\",\"password\":\"secret2\"}");
        CHECK_EQ(reg.status, 200);
        c.tok_second = login(c.port, "it_second", "secret2");
        CHECK(!c.tok_second.empty());
        auto row = db_row("SELECT id FROM users WHERE username='user1';");
        c.user_id = row.empty() ? "" : row[0];

        // Общий обработчик ошибок для прочих маршрутов не изменился.
        Reply bad_login = http(c.port, "POST", "/api/v1.1/auth/login",
                               "{\"username\":\"user1\",\"password\":\"nope\"}");
        CHECK_EQ(bad_login.status, 401);
        CHECK(bad_login.body.find("\"error\":\"Request failed\"") != std::string::npos);
        Reply bad_calc = http(c.port, "POST", "/api/v1.1/works/calc", "{}", bearer(c.tok_user));
        CHECK_EQ(bad_calc.status, 400);
        CHECK(bad_calc.body.find("\"error\":\"Request failed\"") != std::string::npos);
        CHECK_EQ(http(c.port, "GET", "/api/v1.1/no-such-route").status, 404);

        Reply tests = http(c.port, "GET", "/api/v1.1/admin/run-tests", "", bearer(c.tok_admin));
        CHECK_EQ(tests.status, 200);
        JsonValue t = J(tests.body);
        CHECK_EQ(str_of(t.get("status")), std::string("success"));
        CHECK_EQ(int_of(t.get("passed")), 20LL);
        CHECK_EQ(http(c.port, "GET", "/api/v1.1/admin/run-tests", "", bearer(c.tok_user)).status, 403);
    }},

    {"17", "Защищённые маршруты без действующего Bearer-токена → 401", [](Ctx& c) {
        long long before = works_count();
        // Просроченная сессия пользователя user1.
        db_run("INSERT INTO sessions (token,user_id,expires_at) VALUES (?,?,?);",
               {"TKexpired-it", c.user_id, "2000-01-01 00:00:00"});

        std::vector<std::string> bad_auth = {
            "",                                 // нет заголовка
            "Bearer",                           // нет токена
            "Bearer TKunknown-token",           // неизвестный токен
            "Token " + c.tok_user,              // не та схема
            "Bearer TKexpired-it",              // истёк
        };
        for (const auto& a : bad_auth) {
            Reply p = http(c.port, "POST", CALC, CONTROL_JSON, a);
            Reply g = http(c.port, "GET", std::string(HIST) + "?limit=10", "", a);
            if (p.status != 401 || g.status != 401)
                g_failures.push_back("Authorization '" + a + "': POST " + std::to_string(p.status) +
                                     " " + p.error + ", GET " + std::to_string(g.status) + " " + g.error);
        }
        CHECK_EQ(works_count(), before);       // при 401 ничего не записано
    }},

    {"18", "Валидный POST → 200, расчёт контрольного примера в истории автора", [](Ctx& c) {
        long long before = works_count();
        Reply r = http(c.port, "POST", CALC, CONTROL_JSON, bearer(c.tok_user));
        CHECK_EQ(r.status, 200);
        CHECK(r.content_type.find("application/json") != std::string::npos);
        CHECK_EQ(r.body, CONTROL_RESPONSE);

        CHECK_EQ(works_count(), before + 1);
        auto row = db_row("SELECT id,user_id,work_type,input_json,result_json,datetime "
                          "FROM works ORDER BY id DESC LIMIT 1;");
        CHECK_EQ(row.size(), (size_t)6);
        if (row.size() != 6) return;
        c.courier_row = std::stoll(row[0]);
        CHECK_EQ(row[1], c.user_id);
        CHECK_EQ(row[2], std::string(WORK_TYPE_COURIER));
        CHECK_EQ(row[3], CONTROL_JSON);
        CHECK_EQ(row[4], CONTROL_RESPONSE);
        CHECK_EQ(row[5].size(), (size_t)19);    // YYYY-MM-DD HH:MM:SS

        Reply h = http(c.port, "GET", std::string(HIST) + "?limit=10", "", bearer(c.tok_user));
        CHECK_EQ(h.status, 200);
        std::vector<long long> ids = ids_of(h.body);
        CHECK(!ids.empty() && ids[0] == c.courier_row);
        CHECK(h.body.find("\"result\":" + CONTROL_RESPONSE) != std::string::npos);
        JsonValue hv = J(h.body);
        if (!hv.items.empty()) {
            const JsonValue* in = hv.items[0].get("input");
            CHECK(in && in->get("depot"));
            if (in && in->get("depot"))
                CHECK_EQ(str_of(in->get("depot")->get("address")),
                         std::string("Склад, Логистическая улица, 1"));
        }
    }},

    {"19", "Невалидный POST → 400 с путём к полю, запись не появляется", [](Ctx& c) {
        long long before = works_count();
        Reply r = http(c.port, "POST", CALC,
                       replace_once(CONTROL_JSON, "\"weight_kg\": 6", "\"weight_kg\": -6"),
                       bearer(c.tok_user));
        CHECK_EQ(r.status, 400);
        CHECK(r.content_type.find("application/json") != std::string::npos);
        CHECK_EQ(r.body, std::string("{\"error\":\"orders[0].weight_kg must be a positive integer\"}"));

        Reply syntax = http(c.port, "POST", CALC, "{\"depot\": }", bearer(c.tok_user));
        CHECK_EQ(syntax.status, 400);
        CHECK_EQ(syntax.body, std::string("{\"error\":\"invalid JSON at line 1, column 11: "
                                          "unexpected character, value expected\"}"));

        Reply missing = http(c.port, "POST", CALC,
                             replace_once(CONTROL_JSON, "\"travel_minutes\"", "\"travel\""),
                             bearer(c.tok_user));
        CHECK_EQ(missing.status, 400);
        CHECK_EQ(missing.body, std::string("{\"error\":\"travel_minutes is required\"}"));

        Reply dup = http(c.port, "POST", CALC,
                         replace_once(CONTROL_JSON, "\"id\": \"B\"", "\"id\": \"A\""),
                         bearer(c.tok_user));
        CHECK_EQ(dup.status, 400);
        CHECK_EQ(dup.body, std::string("{\"error\":\"orders[1].id must be unique (same as orders[0].id)\"}"));

        Reply empty = http(c.port, "POST", CALC, "", bearer(c.tok_user));
        CHECK_EQ(empty.status, 400);

        CHECK_EQ(works_count(), before);
    }},

    {"20", "Запись видна автору и скрыта от второго пользователя, /history и /works/history", [](Ctx& c) {
        // Второй пользователь не видит чужой расчёт.
        Reply other = http(c.port, "GET", std::string(HIST) + "?limit=10", "", bearer(c.tok_second));
        CHECK_EQ(other.status, 200);
        CHECK_EQ(other.body, std::string("[]"));

        // Публичная история: без курьерских записей, старые на месте.
        Reply pub = http(c.port, "GET", "/api/v1.1/history?limit=20");
        CHECK_EQ(pub.status, 200);
        std::vector<long long> pub_ids = ids_of(pub.body);
        CHECK(!contains(pub_ids, c.courier_row));
        CHECK(contains(pub_ids, 1) && contains(pub_ids, 2));

        // История демонстрационной статистики: без курьерских записей.
        Reply demo = http(c.port, "GET", "/api/v1.1/works/history?limit=20", "", bearer(c.tok_user));
        CHECK_EQ(demo.status, 200);
        CHECK(!contains(ids_of(demo.body), c.courier_row));

        // Новый расчёт статистики по-прежнему виден в обеих историях.
        Reply calc = http(c.port, "POST", "/api/v1.1/works/calc", "{\"data\":[1,2,3]}", bearer(c.tok_user));
        CHECK_EQ(calc.status, 200);
        long long stats_row = scalar("SELECT MAX(id) FROM works;");
        auto type_row = db_row("SELECT work_type FROM works WHERE id=?;", {std::to_string(stats_row)});
        CHECK_EQ(type_row.empty() ? std::string() : type_row[0], std::string(WORK_TYPE_STATS));
        demo = http(c.port, "GET", "/api/v1.1/works/history?limit=20", "", bearer(c.tok_user));
        std::vector<long long> demo_ids = ids_of(demo.body);
        CHECK(contains(demo_ids, stats_row));
        CHECK(!contains(demo_ids, c.courier_row));
        pub = http(c.port, "GET", "/api/v1.1/history?limit=20");
        CHECK(contains(ids_of(pub.body), stats_row));

        // Автор по-прежнему видит свой расчёт.
        Reply own = http(c.port, "GET", std::string(HIST) + "?limit=10", "", bearer(c.tok_user));
        std::vector<long long> own_ids = ids_of(own.body);
        CHECK(contains(own_ids, c.courier_row));
        CHECK(!contains(own_ids, stats_row));
    }},

    {"I3", "Частичный и пустой план → 200, оба сохраняются в истории", [](Ctx& c) {
        long long before = works_count();
        Reply partial = http(c.port, "POST", CALC,
                             replace_once(CONTROL_JSON, "\"weight_kg\": 4", "\"weight_kg\": 11"),
                             bearer(c.tok_user));
        CHECK_EQ(partial.status, 200);
        JsonValue p = J(partial.body);
        CHECK_EQ(str_of(p.get("status")), std::string("partial"));
        const JsonValue* un = p.get("unassigned_orders");
        CHECK(un && un->items.size() == 1);
        if (un && un->items.size() == 1) {
            CHECK_EQ(str_of(un->items[0].get("order_id")), std::string("C"));
            CHECK_EQ(str_of(un->items[0].get("reason")),
                     std::string("order_exceeds_all_vehicle_capacities"));
        }

        std::string none_body = CONTROL_JSON;
        none_body = replace_once(none_body, "\"shift_end\": \"10:00\"", "\"shift_end\": \"09:05\"");
        none_body = replace_once(none_body, "\"shift_end\": \"10:00\"", "\"shift_end\": \"09:05\"");
        Reply none = http(c.port, "POST", CALC, none_body, bearer(c.tok_user));
        CHECK_EQ(none.status, 200);
        JsonValue n = J(none.body);
        CHECK_EQ(str_of(n.get("status")), std::string("unassigned"));
        CHECK(n.get("routes") && n.get("routes")->items.empty());
        CHECK(n.get("unassigned_orders") && n.get("unassigned_orders")->items.size() == 3);

        CHECK_EQ(works_count(), before + 2);
        CHECK_EQ(scalar("SELECT COUNT(*) FROM works WHERE work_type=? AND user_id=?;",
                        {WORK_TYPE_COURIER, c.user_id}), 3LL);
    }},

    {"I4", "limit: от новых к старым, границы и неверные значения", [](Ctx& c) {
        auto hist = [&](const std::string& q) {
            return ids_of(http(c.port, "GET", std::string(HIST) + q, "", bearer(c.tok_user)).body);
        };
        std::vector<long long> all = hist("");
        CHECK_EQ(all.size(), (size_t)3);
        for (size_t i = 1; i < all.size(); ++i) CHECK(all[i - 1] > all[i]);
        CHECK_EQ(hist("?limit=1").size(), (size_t)1);
        if (!all.empty()) CHECK_EQ(hist("?limit=1")[0], all[0]);
        CHECK_EQ(hist("?limit=2").size(), (size_t)2);
        CHECK_EQ(hist("?limit=0").size(), (size_t)1);       // ограничено снизу
        CHECK_EQ(hist("?limit=-5").size(), (size_t)1);
        CHECK_EQ(hist("?limit=1000").size(), (size_t)3);    // ограничено MAX_HISTORY_LIMIT
        CHECK_EQ(hist("?limit=abc").size(), (size_t)3);     // неверное → MAX_HISTORY_LIMIT
        CHECK_EQ(hist("?limit=").size(), (size_t)3);
        CHECK_EQ(hist("?limit=1;DROP%20TABLE%20works").size(), (size_t)3);
        CHECK(works_count() > 0);
    }},

    {"I5", "Кириллица и кавычки в адресе: HTTP-ответ и история", [](Ctx& c) {
        std::string body = replace_once(CONTROL_JSON, "\"address\": \"Учебная улица, 10\"",
                                        "\"address\": \"ул. \\\"Кавычки\\\", д. 1 «ёлка» \\u2116 7\"");
        Reply r = http(c.port, "POST", CALC, body, bearer(c.tok_user));
        CHECK_EQ(r.status, 200);
        const std::string expected = "ул. \"Кавычки\", д. 1 «ёлка» № 7";
        JsonValue v = J(r.body);
        const JsonValue* routes = v.get("routes");
        CHECK(routes && !routes->items.empty());
        if (routes && !routes->items.empty()) {
            const JsonValue* stops = routes->items[0].get("stops");
            CHECK(stops && !stops->items.empty());
            if (stops && !stops->items.empty())
                CHECK_EQ(str_of(stops->items[0].get("address")), expected);
        }
        Reply h = http(c.port, "GET", std::string(HIST) + "?limit=1", "", bearer(c.tok_user));
        JsonValue hv = J(h.body);
        CHECK(!hv.items.empty());
        if (!hv.items.empty()) {
            const JsonValue* in = hv.items[0].get("input");
            const JsonValue* orders = in ? in->get("orders") : nullptr;
            CHECK(orders && !orders->items.empty());
            if (orders && !orders->items.empty())
                CHECK_EQ(str_of(orders->items[0].get("address")), expected);
        }
    }},

    {"I6", "Повторяемость: одинаковый запрос → одинаковый ответ", [](Ctx& c) {
        Reply a = http(c.port, "POST", CALC, CONTROL_JSON, bearer(c.tok_user));
        Reply b = http(c.port, "POST", CALC, CONTROL_JSON, bearer(c.tok_user));
        CHECK_EQ(a.status, 200);
        CHECK_EQ(b.status, 200);
        CHECK_EQ(a.body, b.body);
    }},

    {"I7", "Ошибка записи в БД → 500, запись не появляется", [](Ctx& c) {
        db_run("CREATE TRIGGER it_block_works BEFORE INSERT ON works "
               "BEGIN SELECT RAISE(ABORT, 'blocked by test'); END;");
        long long before = works_count();
        Reply r = http(c.port, "POST", CALC, CONTROL_JSON, bearer(c.tok_user));
        CHECK_EQ(r.status, 500);
        CHECK_EQ(r.body, std::string("{\"error\":\"DB error\"}"));
        CHECK_EQ(works_count(), before);
        db_run("DROP TRIGGER it_block_works;");
        CHECK_EQ(http(c.port, "POST", CALC, CONTROL_JSON, bearer(c.tok_user)).status, 200);
    }},

    {"I8", "Повторный запуск с обновлённой схемой: данные и история на месте", [](Ctx& c) {
        long long courier_before = scalar("SELECT COUNT(*) FROM works WHERE work_type=?;",
                                          {WORK_TYPE_COURIER});
        long long total_before = works_count();
        c.server.stop();
        c.port = find_free_port();
        bool ok = c.port != 0 && !http(c.port, "GET", "/health").ok &&
                  c.server.start(c.exe, c.work, c.port, c.log) && wait_ready(c.server);
        CHECK(ok);
        if (!ok) return;
        int columns = 0;
        for (auto& col : db_all("PRAGMA table_info(works);"))
            if (col.size() > 1 && col[1] == "work_type") ++columns;
        CHECK_EQ(columns, 1);
        CHECK_EQ(works_count(), total_before);
        CHECK_EQ(scalar("SELECT COUNT(*) FROM works WHERE work_type=?;", {WORK_TYPE_LEGACY}), 2LL);
        std::string tok = login(c.port, "user1", "user1");
        CHECK(!tok.empty());
        Reply h = http(c.port, "GET", std::string(HIST) + "?limit=20", "", bearer(tok));
        CHECK_EQ(h.status, 200);
        CHECK_EQ((long long)ids_of(h.body).size(), courier_before);
        CHECK(contains(ids_of(h.body), c.courier_row));
    }},
    };

    int failed = 0;
    for (Step& s : steps) {
        g_failures.clear();
        try {
            s.body(ctx);
        } catch (const std::exception& e) {
            g_failures.push_back(std::string("exception: ") + e.what());
        }
        bool ok = g_failures.empty();
        if (!ok) ++failed;
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << s.id << "  " << s.name << "\n";
        for (const auto& f : g_failures) std::cout << "        " << f << "\n";
    }

    ctx.server.stop();
    sqlite3_close(db);
    db = nullptr;

    std::cout << "\nIntegration checks: " << (steps.size() - failed) << "/" << steps.size() << " passed\n";
    if (failed == 0) {
        std::error_code ec;
        fs::remove_all(ctx.work, ec);
    } else {
        std::cout << "Server log and test DB kept in " << ctx.work.string() << "\n";
    }
    return failed == 0 ? 0 : 1;
}
