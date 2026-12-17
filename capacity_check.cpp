// Дополнительный эксперимент для контрольного примера rest-c.
// Сборка из корня rest-c: g++ -std=c++17 -I. capacity_check.cpp -o check
#include <iostream>
#include <stdexcept>
#include "src/modules/individual/variant_mine.hpp"
#include "tests/courier_fixtures.hpp"

using namespace TaskVariant;

// Прямая задача для указанной грузоподъёмности второй машины.
Output plan_for(Input data, int kg) {
    data.vehicles.at(1).capacity_kg = kg;
    const auto error = validate(data);
    if (!error.empty()) throw std::invalid_argument(error);
    return calculate(data);
}

// Обратная задача для примера. Верхняя граница равна весу всех заказов.
int minimum_capacity(const Input& data) {
    int upper = 0;
    for (const auto& order : data.orders)
        upper += static_cast<int>(order.weight_kg);
    for (int kg = 1; kg <= upper; ++kg) {
        const auto plan = plan_for(data, kg);
        std::cout << kg << " " << plan.status << " "
                  << plan.assigned_orders << " "
                  << plan.total_travel_minutes << '\n';
        if (plan.status == "complete") return kg;
    }
    return -1;
}

int main() {
    auto data = parse(CourierFixtures::CONTROL_JSON);
    if (!validate(data).empty() || data.vehicles.at(1).id != "V2"
        || data.orders.at(2).id != "C") return 2;
    data.orders.at(2).weight_kg = 11;
    std::cout << "kg status assigned travel_minutes\n";
    const int limit = minimum_capacity(data);
    std::cout << "minimum_kg = " << limit << '\n';
    return limit == 16 ? 0 : 1;
}
