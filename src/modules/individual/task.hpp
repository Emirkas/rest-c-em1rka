#pragma once
// ============================================================================
// МОДУЛЬ INDIVIDUAL: каркас роута.
// Не содержит математики — только вызовы функций варианта.
// ============================================================================

#include <string>
#include "../../lib/httplib.h"
#include "../../database.hpp"
#include "../../json.hpp"
#include "../../routes/auth.hpp"

// ────────────────────────────────────────────────────────────────────────────
// ПОДКЛЮЧИТЕ СВОЙ ВАРИАНТ ЗДЕСЬ (замените одну строку).
// ────────────────────────────────────────────────────────────────────────────
// #include "variant_roi.hpp"     // учебный пример: ROMI/ROAS
#include "variant_mine.hpp"         // курьерские маршруты

// Тип записей подключённого варианта в works.work_type: по нему
// history-individual отбирает свои записи, а общие истории их скрывают.
inline constexpr const char* INDIVIDUAL_WORK_TYPE = WORK_TYPE_COURIER;

namespace Individual {
    using namespace std;
    using namespace httplib;

    inline void init_routes(Server& svr) {

        // ─── POST /works/calc-individual ────────────────────────────────────
        svr.Post("/api/v1.1/works/calc-individual", [](const Request& req, Response& res) {
            string role, name;
            int uid = Auth::auth(req, role, name);
            if (!uid) { res.status = 401; return; }

            auto in = TaskVariant::parse(req.body);

            string err = TaskVariant::validate(in);
            if (!err.empty()) {
                JObj o; o.str("error", err);
                res.status = 400;
                res.set_content(o.str(), "application/json");
                return;
            }

            auto out = TaskVariant::calculate(in);
            string result = TaskVariant::to_json(out);

            // Ответ отдаём только после успешной записи в историю.
            if (!db_run("INSERT INTO works (user_id,datetime,input_json,result_json,work_type) "
                        "VALUES (?,?,?,?,?);",
                        {to_string(uid), now_iso(), req.body, result, INDIVIDUAL_WORK_TYPE})) {
                JObj o; o.str("error", "DB error");
                res.status = 500;
                res.set_content(o.str(), "application/json");
                return;
            }
            res.set_content(result, "application/json");
        });

        // ─── GET /works/history-individual ──────────────────────────────────
        // Только курьерские расчёты текущего пользователя, от новых к старым.
        svr.Get("/api/v1.1/works/history-individual", [](const Request& req, Response& res) {
            string role, name;
            int uid = Auth::auth(req, role, name);
            if (!uid) { res.status = 401; return; }

            int limit = history_limit(req.has_param("limit"), req.get_param_value("limit"));

            JArr arr;
            for (auto& r : db_all(
                "SELECT id,datetime,input_json,result_json FROM works "
                "WHERE user_id=? AND work_type=? ORDER BY id DESC LIMIT ?;",
                {to_string(uid), INDIVIDUAL_WORK_TYPE, to_string(limit)})) {
                JObj o;
                o.int_("id", stoll(r[0]));
                o.str("datetime", r[1]);
                o.raw("input", r[2]);
                o.raw("result", r[3]);
                arr.add(o.str());
            }
            res.set_content(arr.str(), "application/json");
        });
    }
}