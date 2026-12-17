#pragma once
// ============================================================================
// Общие данные проверок курьерского модуля: контрольный запрос из задания
// и ожидаемый ответ, рассчитанный вручную.
// ============================================================================

#include <string>

namespace CourierFixtures {

    // Контрольный запрос (вымышленные адреса, заданная матрица).
    inline const std::string CONTROL_JSON = R"JSON({
  "depot": {
    "location_id": "DEPOT",
    "address": "Склад, Логистическая улица, 1"
  },
  "vehicles": [
    { "id": "V1", "capacity_kg": 10, "shift_start": "09:00", "shift_end": "10:00" },
    { "id": "V2", "capacity_kg": 5,  "shift_start": "09:00", "shift_end": "10:00" }
  ],
  "orders": [
    { "id": "A", "location_id": "LOC_A", "address": "Учебная улица, 10", "weight_kg": 6,
      "window_from": "09:00", "window_to": "09:18", "service_minutes": 5 },
    { "id": "B", "location_id": "LOC_B", "address": "Учебная улица, 20", "weight_kg": 5,
      "window_from": "09:00", "window_to": "09:20", "service_minutes": 5 },
    { "id": "C", "location_id": "LOC_C", "address": "Учебная улица, 30", "weight_kg": 4,
      "window_from": "09:30", "window_to": "10:00", "service_minutes": 5 }
  ],
  "location_ids": ["DEPOT", "LOC_A", "LOC_B", "LOC_C"],
  "travel_minutes": [
    [0, 10, 6, 8],
    [10, 0, 8, 5],
    [6, 8, 0, 4],
    [8, 5, 4, 0]
  ]
})JSON";

    // Ручной расчёт:
    //   V1: склад 09:00 → A 09:10 (до 09:15) → C 09:20, ждёт до 09:30 (до 09:35)
    //       → склад 09:43; в пути 10 + 5 + 8 = 23 мин; загрузка 6 + 4 = 10 кг.
    //   V2: склад 09:00 → B 09:06 (до 09:11) → склад 09:17; в пути 6 + 6 = 12 мин.
    //   Итого 35 минут в пути, 3 заказа из 3, 2 машины.
    inline const std::string CONTROL_RESPONSE =
        "{\"status\":\"complete\",\"routes\":["
        "{\"vehicle_id\":\"V1\",\"capacity_kg\":10,\"load_kg\":10,\"departure_time\":\"09:00\","
        "\"return_time\":\"09:43\",\"travel_minutes\":23,\"stops\":["
        "{\"order_id\":\"A\",\"location_id\":\"LOC_A\",\"address\":\"Учебная улица, 10\",\"weight_kg\":6,"
        "\"arrival_time\":\"09:10\",\"service_start\":\"09:10\",\"service_end\":\"09:15\",\"wait_minutes\":0},"
        "{\"order_id\":\"C\",\"location_id\":\"LOC_C\",\"address\":\"Учебная улица, 30\",\"weight_kg\":4,"
        "\"arrival_time\":\"09:20\",\"service_start\":\"09:30\",\"service_end\":\"09:35\",\"wait_minutes\":10}]},"
        "{\"vehicle_id\":\"V2\",\"capacity_kg\":5,\"load_kg\":5,\"departure_time\":\"09:00\","
        "\"return_time\":\"09:17\",\"travel_minutes\":12,\"stops\":["
        "{\"order_id\":\"B\",\"location_id\":\"LOC_B\",\"address\":\"Учебная улица, 20\",\"weight_kg\":5,"
        "\"arrival_time\":\"09:06\",\"service_start\":\"09:06\",\"service_end\":\"09:11\",\"wait_minutes\":0}]}],"
        "\"unassigned_orders\":[],"
        "\"summary\":{\"total_orders\":3,\"assigned_orders\":3,\"unassigned_orders\":0,"
        "\"used_vehicles\":2,\"total_travel_minutes\":35}}";

    // Заменяет первое вхождение from на to.
    inline std::string replace_once(std::string s, const std::string& from, const std::string& to) {
        auto p = s.find(from);
        if (p != std::string::npos) s.replace(p, from.size(), to);
        return s;
    }

} // namespace CourierFixtures
