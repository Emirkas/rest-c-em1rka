// ============================================================================
// Проверки расчётной логики курьерского модуля (без HTTP и SQLite).
//
// Проверки 1–16 из задания + дополнительные (D1–D8). Код возврата 0 —
// все проверки прошли.
//
// Запуск:  ctest --test-dir <build> -R courier_unit --output-on-failure
//     или  <build>/courier_unit_tests
// ============================================================================

#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <vector>
#include "../src/modules/individual/variant_mine.hpp"
#include "courier_fixtures.hpp"

using namespace TaskVariant;
using detail::JsonValue;
using CourierFixtures::CONTROL_JSON;
using CourierFixtures::replace_once;

// ---------------------------------------------------------------------------
// Мини-фреймворк: CHECK копит ошибки внутри одной проверки.
// ---------------------------------------------------------------------------
static std::vector<std::string> g_failures;

#define CHECK(cond) \
    do { if (!(cond)) g_failures.push_back(std::string("line ") + std::to_string(__LINE__) + ": " #cond); } while (0)

#define CHECK_EQ(a, b) \
    do { auto va_ = (a); auto vb_ = (b); \
         if (!(va_ == vb_)) g_failures.push_back(std::string("line ") + std::to_string(__LINE__) + ": " #a " == " #b); \
    } while (0)

struct Case { std::string id, name; std::function<void()> body; };

// Строит запрос программно: удобно для граничных случаев.
struct Req {
    std::string depot = "D";
    std::vector<std::string> vehicles;
    std::vector<std::string> orders;
    std::vector<std::string> locs;
    std::vector<std::vector<int>> matrix;

    Req& vehicle(const std::string& id, int cap, const std::string& s, const std::string& e) {
        vehicles.push_back("{\"id\":\"" + id + "\",\"capacity_kg\":" + std::to_string(cap) +
                           ",\"shift_start\":\"" + s + "\",\"shift_end\":\"" + e + "\"}");
        return *this;
    }
    Req& order(const std::string& id, const std::string& loc, int w,
               const std::string& from, const std::string& to, int service) {
        orders.push_back("{\"id\":\"" + id + "\",\"location_id\":\"" + loc +
                         "\",\"address\":\"addr " + id + "\",\"weight_kg\":" + std::to_string(w) +
                         ",\"window_from\":\"" + from + "\",\"window_to\":\"" + to +
                         "\",\"service_minutes\":" + std::to_string(service) + "}");
        return *this;
    }
    std::string json() const {
        auto join = [](const std::vector<std::string>& v) {
            std::string s;
            for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + v[i];
            return s;
        };
        std::vector<std::string> l, rows;
        for (auto& x : locs) l.push_back("\"" + x + "\"");
        for (auto& r : matrix) {
            std::vector<std::string> c;
            for (int x : r) c.push_back(std::to_string(x));
            rows.push_back("[" + join(c) + "]");
        }
        return "{\"depot\":{\"location_id\":\"" + depot + "\",\"address\":\"Depot\"},"
               "\"vehicles\":[" + join(vehicles) + "],\"orders\":[" + join(orders) + "],"
               "\"location_ids\":[" + join(l) + "],\"travel_minutes\":[" + join(rows) + "]}";
    }
};

// Разбор + проверка + расчёт. Возвращает текст ошибки валидации (или "").
static std::string run(const std::string& body, Output& out) {
    Input in = parse(body);
    std::string err = validate(in);
    if (err.empty()) out = calculate(in);
    return err;
}

static std::string error_of(const std::string& body) {
    return validate(parse(body));
}

static bool starts_with(const std::string& s, const std::string& p) {
    return s.compare(0, p.size(), p) == 0;
}

// Ответ to_json() должен быть корректным JSON — проверяем своим же парсером.
static JsonValue reparse(const Output& out) {
    JsonValue v;
    std::string err;
    bool ok = detail::parse_json(to_json(out), v, err);
    if (!ok) g_failures.push_back("to_json produced invalid JSON: " + err);
    return v;
}

int main() {
    std::vector<Case> cases = {

    // ── Расчётная логика ────────────────────────────────────────────────────
    {"01", "Основной пример: маршруты, времена, загрузка, 35 минут", [] {
        Output out;
        CHECK_EQ(run(CONTROL_JSON, out), std::string());
        CHECK_EQ(out.status, std::string("complete"));
        CHECK_EQ(out.routes.size(), (size_t)2);
        if (out.routes.size() != 2) return;
        const RouteResult& v1 = out.routes[0];
        CHECK_EQ(v1.vehicle_id, std::string("V1"));
        CHECK_EQ(v1.load_kg, 10);
        CHECK_EQ(detail::to_hhmm(v1.departure), std::string("09:00"));
        CHECK_EQ(detail::to_hhmm(v1.return_time), std::string("09:43"));
        CHECK_EQ(v1.travel_minutes, 23);
        CHECK_EQ(v1.stops.size(), (size_t)2);
        if (v1.stops.size() == 2) {
            CHECK_EQ(v1.stops[0].order_id, std::string("A"));
            CHECK_EQ(detail::to_hhmm(v1.stops[0].arrival), std::string("09:10"));
            CHECK_EQ(detail::to_hhmm(v1.stops[0].service_end), std::string("09:15"));
            CHECK_EQ(v1.stops[0].wait_minutes, 0);
            CHECK_EQ(v1.stops[1].order_id, std::string("C"));
            CHECK_EQ(detail::to_hhmm(v1.stops[1].arrival), std::string("09:20"));
            CHECK_EQ(v1.stops[1].wait_minutes, 10);
            CHECK_EQ(detail::to_hhmm(v1.stops[1].service_start), std::string("09:30"));
            CHECK_EQ(detail::to_hhmm(v1.stops[1].service_end), std::string("09:35"));
        }
        const RouteResult& v2 = out.routes[1];
        CHECK_EQ(v2.vehicle_id, std::string("V2"));
        CHECK_EQ(v2.load_kg, 5);
        CHECK_EQ(v2.stops.size(), (size_t)1);
        if (v2.stops.size() == 1) {
            CHECK_EQ(v2.stops[0].order_id, std::string("B"));
            CHECK_EQ(detail::to_hhmm(v2.stops[0].arrival), std::string("09:06"));
            CHECK_EQ(detail::to_hhmm(v2.stops[0].service_end), std::string("09:11"));
        }
        CHECK_EQ(detail::to_hhmm(v2.return_time), std::string("09:17"));
        CHECK_EQ(v2.travel_minutes, 12);
        CHECK_EQ(out.total_orders, 3);
        CHECK_EQ(out.assigned_orders, 3);
        CHECK_EQ(out.unassigned_count, 0);
        CHECK_EQ(out.used_vehicles, 2);
        CHECK_EQ(out.total_travel_minutes, 35);

        // Точный JSON-ответ контрольного примера (рассчитан вручную).
        CHECK_EQ(to_json(out), CourierFixtures::CONTROL_RESPONSE);
    }},

    {"02", "Одна машина и один заказ: выезд, прибытие, возврат", [] {
        Req r;
        r.vehicle("T", 100, "08:00", "12:00").order("O1", "P", 30, "08:00", "12:00", 15);
        r.locs = {"D", "P"};
        r.matrix = {{0, 20}, {25, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        CHECK_EQ(out.status, std::string("complete"));
        CHECK_EQ(out.routes.size(), (size_t)1);
        if (out.routes.size() != 1) return;
        const RouteResult& t = out.routes[0];
        CHECK_EQ(detail::to_hhmm(t.departure), std::string("08:00"));
        CHECK_EQ(detail::to_hhmm(t.stops[0].arrival), std::string("08:20"));
        CHECK_EQ(detail::to_hhmm(t.stops[0].service_end), std::string("08:35"));
        CHECK_EQ(detail::to_hhmm(t.return_time), std::string("09:00"));
        CHECK_EQ(t.travel_minutes, 45);
        CHECK_EQ(t.load_kg, 30);
        CHECK_EQ(out.used_vehicles, 1);
    }},

    {"03", "Несколько машин: заказ уходит в машину с меньшим приростом", [] {
        // V1 уже везёт X в точку P1. Заказ Y в соседнюю точку P2:
        // вставка в V1 добавляет 1 минуту, пустая V2 — 20 минут.
        Req r;
        r.vehicle("V1", 50, "08:00", "18:00").vehicle("V2", 50, "08:00", "18:00");
        r.order("X", "P1", 10, "08:00", "09:00", 0).order("Y", "P2", 10, "08:00", "10:00", 0);
        r.locs = {"D", "P1", "P2"};
        r.matrix = {{0, 10, 10}, {10, 0, 1}, {10, 1, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        CHECK_EQ(out.routes.size(), (size_t)1);
        if (out.routes.empty()) return;
        CHECK_EQ(out.routes[0].vehicle_id, std::string("V1"));
        CHECK_EQ(out.routes[0].stops.size(), (size_t)2);
        CHECK_EQ(out.routes[0].travel_minutes, 21);
        CHECK_EQ(out.used_vehicles, 1);

        // При равенстве прироста выигрывает машина с меньшим vehicle.id,
        // даже если во входе она стоит второй.
        Req t;
        t.vehicle("VB", 50, "08:00", "18:00").vehicle("VA", 50, "08:00", "18:00");
        t.order("Z", "P1", 10, "08:00", "12:00", 0);
        t.locs = {"D", "P1"};
        t.matrix = {{0, 7}, {7, 0}};
        Output tie;
        CHECK_EQ(run(t.json(), tie), std::string());
        CHECK(!tie.routes.empty() && tie.routes[0].vehicle_id == "VA");
    }},

    {"04", "Ранний приезд: ожидание до начала окна", [] {
        Req r;
        r.vehicle("V", 10, "08:00", "12:00").order("O", "P", 1, "09:00", "09:30", 10);
        r.locs = {"D", "P"};
        r.matrix = {{0, 15}, {15, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        CHECK(!out.routes.empty());
        if (out.routes.empty()) return;
        const StopResult& s = out.routes[0].stops[0];
        CHECK_EQ(detail::to_hhmm(s.arrival), std::string("08:15"));
        CHECK_EQ(s.wait_minutes, 45);
        CHECK_EQ(detail::to_hhmm(s.service_start), std::string("09:00"));
        CHECK_EQ(detail::to_hhmm(s.service_end), std::string("09:10"));
        CHECK_EQ(out.routes[0].travel_minutes, 30);   // ожидание не входит во время в пути
    }},

    {"05", "Доставка завершается ровно в конце окна — заказ назначен", [] {
        Req r;
        r.vehicle("V", 10, "09:00", "10:00").order("O", "P", 1, "09:00", "09:15", 5);
        r.locs = {"D", "P"};
        r.matrix = {{0, 10}, {10, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        CHECK_EQ(out.status, std::string("complete"));
        if (!out.routes.empty())
            CHECK_EQ(detail::to_hhmm(out.routes[0].stops[0].service_end), std::string("09:15"));

        // Минутой позже конца окна — уже нельзя.
        Req late = r;
        late.orders.clear();
        late.order("O", "P", 1, "09:00", "09:14", 5);
        Output out2;
        CHECK_EQ(run(late.json(), out2), std::string());
        CHECK_EQ(out2.status, std::string("unassigned"));
    }},

    {"06", "Суммарная загрузка ровно равна вместимости", [] {
        Req r;
        r.vehicle("V", 10, "08:00", "18:00");
        r.order("O1", "P", 4, "08:00", "18:00", 0).order("O2", "P", 6, "08:00", "18:00", 0);
        r.locs = {"D", "P"};
        r.matrix = {{0, 5}, {5, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        CHECK_EQ(out.status, std::string("complete"));
        if (!out.routes.empty()) CHECK_EQ(out.routes[0].load_kg, 10);
    }},

    {"07", "Заказ тяжелее всех машин: причина и частичный план", [] {
        std::string body = replace_once(CONTROL_JSON, "\"weight_kg\": 4", "\"weight_kg\": 11");
        Output out;
        CHECK_EQ(run(body, out), std::string());
        CHECK_EQ(out.status, std::string("partial"));
        CHECK_EQ(out.assigned_orders, 2);
        CHECK_EQ(out.unassigned_orders.size(), (size_t)1);
        if (!out.unassigned_orders.empty()) {
            CHECK_EQ(out.unassigned_orders[0].order_id, std::string("C"));
            CHECK_EQ(out.unassigned_orders[0].reason, std::string(REASON_TOO_HEAVY));
            CHECK_EQ(out.unassigned_orders[0].address, std::string("Учебная улица, 30"));
        }
        bool a = false, b = false;
        for (auto& r : out.routes)
            for (auto& s : r.stops) { a |= s.order_id == "A"; b |= s.order_id == "B"; }
        CHECK(a && b);
    }},

    {"08", "Возврат позже конца смены: заказ не назначен, status = unassigned", [] {
        // Окно и вместимость в порядке (доставка 09:20–09:25 в окне до 11:00),
        // но обратная дорога 40 минут → возврат 10:05 при смене до 10:00.
        Req r;
        r.vehicle("V", 10, "09:00", "10:00").order("O", "P", 5, "09:00", "11:00", 5);
        r.locs = {"D", "P"};
        r.matrix = {{0, 20}, {40, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        CHECK_EQ(out.status, std::string("unassigned"));
        CHECK(out.routes.empty());
        CHECK_EQ(out.assigned_orders, 0);
        CHECK_EQ(out.used_vehicles, 0);
        CHECK_EQ(out.total_travel_minutes, 0);
        CHECK_EQ(out.unassigned_orders.size(), (size_t)1);
        if (!out.unassigned_orders.empty())
            CHECK_EQ(out.unassigned_orders[0].reason, std::string(REASON_NO_INSERTION));
        JsonValue v = reparse(out);
        CHECK(v.get("routes") && v.get("routes")->items.empty());

        // Граница: обратная дорога 35 минут → возврат ровно 10:00 — допустимо.
        Req edge = r;
        edge.matrix = {{0, 20}, {35, 0}};
        Output ok;
        CHECK_EQ(run(edge.json(), ok), std::string());
        CHECK_EQ(ok.status, std::string("complete"));
        if (!ok.routes.empty())
            CHECK_EQ(detail::to_hhmm(ok.routes[0].return_time), std::string("10:00"));
    }},

    {"09", "Асимметричная матрица: используются правильные направления", [] {
        // D→P = 5, P→D = 30. Если перепутать направления, прибытие было бы 09:30.
        Req r;
        r.vehicle("V", 10, "09:00", "12:00").order("O", "P", 1, "09:00", "12:00", 0);
        r.locs = {"D", "P"};
        r.matrix = {{0, 5}, {30, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        if (out.routes.empty()) { CHECK(false); return; }
        CHECK_EQ(detail::to_hhmm(out.routes[0].stops[0].arrival), std::string("09:05"));
        CHECK_EQ(detail::to_hhmm(out.routes[0].return_time), std::string("09:35"));
        CHECK_EQ(out.routes[0].travel_minutes, 35);

        // Порядок остановок по направлениям: D→P1→P2→D дешевле, чем D→P2→P1→D.
        Req q;
        q.vehicle("V", 10, "09:00", "12:00");
        q.order("O1", "P1", 1, "09:00", "12:00", 0).order("O2", "P2", 1, "09:00", "12:00", 0);
        q.locs = {"D", "P1", "P2"};
        q.matrix = {{0, 1, 50}, {50, 0, 1}, {1, 50, 0}};
        Output o2;
        CHECK_EQ(run(q.json(), o2), std::string());
        if (o2.routes.empty()) { CHECK(false); return; }
        CHECK_EQ(o2.routes[0].stops[0].order_id, std::string("O1"));
        CHECK_EQ(o2.routes[0].travel_minutes, 3);
    }},

    // ── Разбор и валидация ──────────────────────────────────────────────────
    {"10", "Синтаксически неверный JSON", [] {
        CHECK(starts_with(error_of("{\"depot\": }"), "invalid JSON at line 1, column 11"));
        CHECK(starts_with(error_of(CONTROL_JSON + "x"), "invalid JSON"));             // мусор после корня
        CHECK(starts_with(error_of(CONTROL_JSON + " {}"), "invalid JSON"));           // второй объект
        CHECK(starts_with(error_of("{\"a\":1,}"), "invalid JSON"));                    // висячая запятая
        CHECK(starts_with(error_of("{\"a\":01}"), "invalid JSON"));                    // ведущий ноль
        CHECK(starts_with(error_of("{\"a\":\"\\x\"}"), "invalid JSON"));               // плохой escape
        CHECK(starts_with(error_of("{\"a\":\"\\ud800\"}"), "invalid JSON"));           // одиночный суррогат
        CHECK(starts_with(error_of("{\"a\":\"\xC0\xAF\"}"), "invalid JSON"));          // overlong UTF-8
        CHECK(starts_with(error_of("{\"a\":\"\xFF\"}"), "invalid JSON"));              // не UTF-8
        CHECK(starts_with(error_of("{\"a\":\"line\nbreak\"}"), "invalid JSON"));       // сырой перевод строки
        CHECK(starts_with(error_of("\xEF\xBB\xBF{}"), "invalid JSON"));                // BOM
        CHECK(starts_with(error_of("{'a':1}"), "invalid JSON"));
        CHECK(starts_with(error_of("{\"a\":NaN}"), "invalid JSON"));
        CHECK(starts_with(error_of(std::string(100, '[') + std::string(100, ']')), "invalid JSON"));
        CHECK_EQ(error_of(""), std::string("request body is empty (expected a JSON object)"));
        CHECK_EQ(error_of("[1,2]"), std::string("request body must be a JSON object (got array)"));
        CHECK_EQ(error_of("{\"depot\":{\"location_id\":\"D\",\"location_id\":\"E\"}}"),
                 std::string("depot.location_id: duplicate key in JSON object"));
    }},

    {"11", "Пропущено обязательное поле", [] {
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"service_minutes\": 5 },", "\"x\": 5 },")),
                 std::string("orders[0].service_minutes is required"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"location_ids\"", "\"locations\"")),
                 std::string("location_ids is required"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"address\": \"Склад", "\"addr\": \"Склад")),
                 std::string("depot.address is required"));
        // Ноль в service_minutes — допустимое значение, а не отсутствие поля.
        Output out;
        CHECK_EQ(run(replace_once(CONTROL_JSON, "\"service_minutes\": 5 },", "\"service_minutes\": 0 },"), out),
                 std::string());
        // null — неверный тип, а не отсутствие.
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"capacity_kg\": 10", "\"capacity_kg\": null")),
                 std::string("vehicles[0].capacity_kg must be a positive integer (got null)"));
    }},

    {"12", "Неверный тип числа, массива и строки", [] {
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"weight_kg\": 6", "\"weight_kg\": \"6\"")),
                 std::string("orders[0].weight_kg must be a positive integer (got string)"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"weight_kg\": 6", "\"weight_kg\": 6.5")),
                 std::string("orders[0].weight_kg must be a positive integer (got non-integer number)"));
        std::string as_object = replace_once(
            replace_once(CONTROL_JSON, "\"vehicles\": [", "\"vehicles\": {\"list\": ["),
            "],\n  \"orders\"", "]},\n  \"orders\"");
        CHECK_EQ(error_of(as_object), std::string("vehicles must be an array (got object)"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"id\": \"V1\"", "\"id\": 1")),
                 std::string("vehicles[0].id must be a string (got integer)"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"shift_start\": \"09:00\"", "\"shift_start\": true")),
                 std::string("vehicles[0].shift_start must be a string (got boolean)"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "[8, 5, 4, 0]", "[8, 5, \"4\", 0]")),
                 std::string("travel_minutes[3][2] must be a non-negative integer (got string)"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"capacity_kg\": 10", "\"capacity_kg\": 1000001")),
                 std::string("vehicles[0].capacity_kg must not exceed 1000000"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"capacity_kg\": 10", "\"capacity_kg\": 99999999999999999999999")),
                 std::string("vehicles[0].capacity_kg must not exceed 1000000"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"service_minutes\": 5 },", "\"service_minutes\": 1441 },")),
                 std::string("orders[0].service_minutes must not exceed 1440"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"address\": \"Учебная улица, 10\"", "\"address\": \"   \"")),
                 std::string("orders[0].address must be a non-empty string"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"id\": \"A\"", "\"id\": \"\\u00a0\\u3000\"")),
                 std::string("orders[0].id must be a non-empty string"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"id\": \"A\"", "\"id\": \"A\\u0001\"")),
                 std::string("orders[0].id must not contain control characters"));
    }},

    {"13", "Повтор идентификатора", [] {
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"id\": \"V2\"", "\"id\": \"V1\"")),
                 std::string("vehicles[1].id must be unique (same as vehicles[0].id)"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"id\": \"C\"", "\"id\": \"A\"")),
                 std::string("orders[2].id must be unique (same as orders[0].id)"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"LOC_A\", \"LOC_B\"", "\"LOC_A\", \"LOC_A\"")),
                 std::string("location_ids[2] must be unique (same as location_ids[1])"));
    }},

    {"14", "Отрицательный вес", [] {
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"weight_kg\": 6", "\"weight_kg\": -6")),
                 std::string("orders[0].weight_kg must be a positive integer"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"weight_kg\": 6", "\"weight_kg\": 0")),
                 std::string("orders[0].weight_kg must be a positive integer"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"capacity_kg\": 5", "\"capacity_kg\": -1")),
                 std::string("vehicles[1].capacity_kg must be a positive integer"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"service_minutes\": 5 },", "\"service_minutes\": -1 },")),
                 std::string("orders[0].service_minutes must be a non-negative integer"));
    }},

    {"15", "Некорректное или перевёрнутое окно и смена", [] {
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"window_to\": \"09:18\"", "\"window_to\": \"08:59\"")),
                 std::string("orders[0].window_to must not be earlier than window_from "
                             "(windows across midnight are not supported)"));
        for (const char* bad : {"9:18", "24:00", "09:60", "09-18", "09:18 ", "0918", "", "+9:18"})
            CHECK(starts_with(error_of(replace_once(CONTROL_JSON, "\"window_to\": \"09:18\"",
                                                    std::string("\"window_to\": \"") + bad + "\"")),
                              "orders[0].window_to must be a time in HH:MM format"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"shift_end\": \"10:00\"", "\"shift_end\": \"09:00\"")),
                 std::string("vehicles[0].shift_end must be later than shift_start"));
        // Окно нулевой длины допустимо.
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"window_to\": \"09:18\"", "\"window_to\": \"09:00\"")),
                 std::string());
    }},

    {"16", "Неверный размер матрицы или её строки", [] {
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, ",\n    [8, 5, 4, 0]", "")),
                 std::string("travel_minutes must have 4 rows (one per location_ids item)"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "[6, 8, 0, 4]", "[6, 8, 0]")),
                 std::string("travel_minutes[2] must have 4 elements"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "[10, 0, 8, 5]", "[10, 3, 8, 5]")),
                 std::string("travel_minutes[1][1] must be 0 (diagonal element)"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "[10, 0, 8, 5]", "[10, 0, -8, 5]")),
                 std::string("travel_minutes[1][2] must be a non-negative integer"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "[10, 0, 8, 5]", "[10, 0, 1441, 5]")),
                 std::string("travel_minutes[1][2] must not exceed 1440"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"location_ids\": [\"DEPOT\", ", "\"location_ids\": [\"X\", ")),
                 std::string("depot.location_id must be listed in location_ids"));
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"location_id\": \"LOC_C\"", "\"location_id\": \"LOC_Z\"")),
                 std::string("orders[2].location_id must be listed in location_ids"));
    }},

    // ── Дополнительные проверки ─────────────────────────────────────────────
    {"D1", "Повторяемость: одинаковый вход → одинаковый ответ", [] {
        Output a, b;
        run(CONTROL_JSON, a);
        run(CONTROL_JSON, b);
        CHECK_EQ(to_json(a), to_json(b));
        // Порядок полей во входе не влияет на результат.
        std::string reordered = R"({"travel_minutes":[[0,10,6,8],[10,0,8,5],[6,8,0,4],[8,5,4,0]],
            "location_ids":["DEPOT","LOC_A","LOC_B","LOC_C"],
            "orders":[
              {"service_minutes":5,"window_to":"10:00","window_from":"09:30","weight_kg":4,"address":"Учебная улица, 30","location_id":"LOC_C","id":"C"},
              {"service_minutes":5,"window_to":"09:20","window_from":"09:00","weight_kg":5,"address":"Учебная улица, 20","location_id":"LOC_B","id":"B"},
              {"service_minutes":5,"window_to":"09:18","window_from":"09:00","weight_kg":6,"address":"Учебная улица, 10","location_id":"LOC_A","id":"A"}],
            "vehicles":[{"shift_end":"10:00","shift_start":"09:00","capacity_kg":5,"id":"V2"},
                        {"shift_end":"10:00","shift_start":"09:00","capacity_kg":10,"id":"V1"}],
            "depot":{"address":"Склад, Логистическая улица, 1","location_id":"DEPOT"}})";
        Output c;
        CHECK_EQ(run(reordered, c), std::string());
        CHECK_EQ(to_json(c), to_json(a));
    }},

    {"D2", "Два заказа в одной точке: второй без переезда", [] {
        Req r;
        r.vehicle("V", 20, "09:00", "12:00");
        r.order("O1", "P", 5, "09:00", "12:00", 10).order("O2", "P", 5, "09:00", "12:00", 10);
        r.locs = {"D", "P"};
        r.matrix = {{0, 15}, {15, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        if (out.routes.empty()) { CHECK(false); return; }
        const RouteResult& t = out.routes[0];
        CHECK_EQ(t.stops.size(), (size_t)2);
        CHECK_EQ(t.travel_minutes, 30);
        if (t.stops.size() == 2) {
            CHECK_EQ(t.stops[1].arrival, t.stops[0].service_end);
            CHECK_EQ(detail::to_hhmm(t.return_time), std::string("09:50"));
        }
    }},

    {"D3", "Кириллица, кавычки и \\u-escape в адресе: корректный JSON на выходе", [] {
        std::string body = replace_once(CONTROL_JSON, "\"address\": \"Учебная улица, 10\"",
            "\"address\": \"ул. \\\"Новая\\\", д. 5 \\\\ корп. \\u0411 \\ud83d\\ude9a\"");
        Output out;
        CHECK_EQ(run(body, out), std::string());
        JsonValue v = reparse(out);
        const JsonValue* routes = v.get("routes");
        CHECK(routes && !routes->items.empty());
        if (routes && !routes->items.empty()) {
            const JsonValue* stops = routes->items[0].get("stops");
            CHECK(stops && stops->items[0].get("address"));
            if (stops && stops->items[0].get("address"))
                CHECK_EQ(stops->items[0].get("address")->text,
                         std::string("ул. \"Новая\", д. 5 \\ корп. Б \xF0\x9F\x9A\x9A"));
        }
    }},

    {"D4", "Пробелы и переводы строк вокруг значений, неизвестные поля", [] {
        std::string body = "\r\n\t " + replace_once(CONTROL_JSON, "\"depot\": {", "\"comment\": [1, {\"x\": null}],\n  \"depot\": {") + " \n";
        Output out;
        CHECK_EQ(run(body, out), std::string());
        CHECK_EQ(out.total_travel_minutes, 35);
    }},

    {"D5", "Количество машин, заказов и точек", [] {
        CHECK_EQ(error_of(replace_once(CONTROL_JSON, "\"orders\": [", "\"orders\": [], \"x\": [")),
                 std::string("orders must contain from 1 to 50 items"));
        Req r;
        for (int i = 0; i < 11; ++i) r.vehicle("V" + std::to_string(10 + i), 5, "09:00", "10:00");
        r.order("O", "P", 1, "09:00", "10:00", 0);
        r.locs = {"D", "P"};
        r.matrix = {{0, 1}, {1, 0}};
        CHECK_EQ(error_of(r.json()), std::string("vehicles must contain from 1 to 10 items"));
    }},

    {"D6", "Отрицательный прирост: матрица без неравенства треугольника", [] {
        // D→P1→P2→D = 1+1+1 = 3 короче, чем D→P2→D = 100+100. Вставка P1
        // перед P2 уменьшает время в пути — эвристика должна это учесть.
        Req r;
        r.vehicle("V", 10, "09:00", "18:00");
        r.order("O2", "P2", 1, "09:00", "12:00", 0).order("O1", "P1", 1, "09:00", "13:00", 0);
        r.locs = {"D", "P1", "P2"};
        r.matrix = {{0, 1, 100}, {100, 0, 1}, {1, 100, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        if (out.routes.empty()) { CHECK(false); return; }
        CHECK_EQ(out.routes[0].travel_minutes, 3);
        CHECK_EQ(out.routes[0].stops[0].order_id, std::string("O1"));
    }},

    {"D7", "Вставка может сдвинуть последующие заказы — проверяется весь рейс", [] {
        // Заказ X с узким окном стоит в рейсе; вставка Y перед X сорвала бы
        // окно X, поэтому Y ставится после X.
        Req r;
        r.vehicle("V", 10, "09:00", "12:00");
        r.order("X", "PX", 1, "09:00", "09:12", 2).order("Y", "PY", 1, "09:00", "11:00", 30);
        r.locs = {"D", "PX", "PY"};
        r.matrix = {{0, 10, 5}, {10, 0, 5}, {5, 5, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        if (out.routes.empty()) { CHECK(false); return; }
        CHECK_EQ(out.routes[0].stops.size(), (size_t)2);
        CHECK_EQ(out.routes[0].stops[0].order_id, std::string("X"));
    }},

    {"D8", "Каждый заказ ровно один раз: маршрут или unassigned_orders", [] {
        Req r;
        r.vehicle("V1", 7, "09:00", "11:00").vehicle("V2", 3, "09:00", "11:00");
        const char* ids[] = {"a", "b", "c", "d", "e", "f", "g", "h"};
        for (int i = 0; i < 8; ++i)
            r.order(ids[i], i % 2 ? "P1" : "P2", 1 + i % 4, "09:00", i < 4 ? "09:40" : "10:30", 10);
        r.order("huge", "P1", 8, "09:00", "11:00", 0);
        r.locs = {"D", "P1", "P2"};
        r.matrix = {{0, 10, 20}, {10, 0, 15}, {20, 15, 0}};
        Output out;
        CHECK_EQ(run(r.json(), out), std::string());
        std::map<std::string, int> count;
        for (auto& rt : out.routes) {
            std::int64_t load = 0;
            for (auto& s : rt.stops) { ++count[s.order_id]; load += s.weight_kg; }
            CHECK(load <= rt.capacity_kg);
            CHECK_EQ(load, rt.load_kg);
        }
        for (auto& u : out.unassigned_orders) ++count[u.order_id];
        CHECK_EQ(count.size(), (size_t)9);
        for (auto& kv : count) CHECK_EQ(kv.second, 1);
        CHECK_EQ(out.assigned_orders + out.unassigned_count, out.total_orders);
        CHECK(out.status == "partial" || out.status == "complete");
        reparse(out);
    }},
    };

    int failed = 0;
    for (const Case& c : cases) {
        g_failures.clear();
        try {
            c.body();
        } catch (const std::exception& e) {
            g_failures.push_back(std::string("exception: ") + e.what());
        }
        bool ok = g_failures.empty();
        if (!ok) ++failed;
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << c.id << "  " << c.name << "\n";
        for (const auto& f : g_failures) std::cout << "        " << f << "\n";
    }
    std::cout << "\nUnit checks: " << (cases.size() - failed) << "/" << cases.size() << " passed\n";
    return failed == 0 ? 0 : 1;
}
