#pragma once
// ============================================================================
// ВАРИАНТ: планирование курьерских маршрутов с учётом адресов, сроков
// доставки и вместимости транспорта.
//
// Вход:  склад, машины (вместимость, смена), заказы (точка, адрес, вес,
//        окно доставки, разгрузка), список точек и матрица времени проезда.
// Выход: рейс каждой задействованной машины с расписанием остановок,
//        загрузкой и временем возвращения + неназначенные заказы с причиной.
//
// Рамки первой версии: один склад, одна рабочая дата, один рейс на машину.
// Все заказы грузятся на складе перед выездом.
//
// Алгоритм — детерминированная жадная вставка (см. calculate()). Она не
// гарантирует глобальный оптимум: цель — разместить как можно больше заказов,
// при каждой вставке выбирая наименьший прирост времени в пути.
//
// Модуль не зависит от HTTP и SQLite: только стандартная библиотека C++17
// и сборщики JSON-ответа JObj/JArr из json.hpp.
//
// ВАЖНО: имя namespace должно остаться TaskVariant — так работает task.hpp.
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include "../../json.hpp"

namespace TaskVariant {

    // ------------------------------------------------------------------------
    // Ограничения контракта.
    // ------------------------------------------------------------------------
    inline constexpr std::size_t  MAX_VEHICLES    = 10;
    inline constexpr std::size_t  MAX_ORDERS      = 50;
    inline constexpr std::size_t  MAX_LOCATIONS   = 51;
    inline constexpr std::int64_t MAX_WEIGHT_KG   = 1000000;  // capacity_kg и weight_kg
    inline constexpr std::int64_t MAX_MINUTES     = 1440;     // service_minutes и матрица

    // Коды причин неназначения заказа.
    inline constexpr const char* REASON_TOO_HEAVY    = "order_exceeds_all_vehicle_capacities";
    inline constexpr const char* REASON_NO_INSERTION = "no_feasible_insertion";

    // ------------------------------------------------------------------------
    // Структура входных данных. Соответствует полям JSON-запроса.
    // Времена хранятся строками HH:MM: формат проверяет validate().
    // ------------------------------------------------------------------------
    struct Depot {
        std::string location_id;
        std::string address;
    };

    struct Vehicle {
        std::string  id;
        std::int64_t capacity_kg = 0;
        std::string  shift_start;
        std::string  shift_end;
    };

    struct Order {
        std::string  id;
        std::string  location_id;
        std::string  address;
        std::int64_t weight_kg = 0;
        std::string  window_from;
        std::string  window_to;
        std::int64_t service_minutes = 0;
    };

    struct Input {
        Depot                                  depot;
        std::vector<Vehicle>                   vehicles;
        std::vector<Order>                     orders;
        std::vector<std::string>               location_ids;
        std::vector<std::vector<std::int64_t>> travel_minutes;

        // Ошибка разбора: синтаксис JSON, повтор ключа, пропуск поля,
        // неверный тип. Пустая строка — разбор прошёл. validate() возвращает
        // её первой, поэтому синтаксическая ошибка тоже получает 400.
        std::string parse_error;
    };

    // ------------------------------------------------------------------------
    // Структура выходных данных. Соответствует полям JSON-ответа.
    // Времена — минуты от полуночи; в HH:MM переводит to_json().
    // ------------------------------------------------------------------------
    struct StopResult {
        std::string  order_id;
        std::string  location_id;
        std::string  address;
        std::int64_t weight_kg = 0;
        std::int64_t arrival = 0;
        std::int64_t service_start = 0;
        std::int64_t service_end = 0;
        std::int64_t wait_minutes = 0;
    };

    struct RouteResult {
        std::string  vehicle_id;
        std::int64_t capacity_kg = 0;
        std::int64_t load_kg = 0;
        std::int64_t departure = 0;
        std::int64_t return_time = 0;
        std::int64_t travel_minutes = 0;
        std::vector<StopResult> stops;
    };

    struct UnassignedOrder {
        std::string order_id;
        std::string address;
        std::string reason;
    };

    struct Output {
        std::string                  status;   // complete | partial | unassigned
        std::vector<RouteResult>     routes;
        std::vector<UnassignedOrder> unassigned_orders;
        std::int64_t total_orders = 0;
        std::int64_t assigned_orders = 0;
        std::int64_t unassigned_count = 0;
        std::int64_t used_vehicles = 0;
        std::int64_t total_travel_minutes = 0;
    };

    namespace detail {

        // ====================================================================
        // 1. Строгий разбор JSON (RFC 8259) средствами стандартной библиотеки.
        //
        // Учитывает: пробелы, вложенность (с ограничением глубины), порядок
        // полей, экранирование строк, \uXXXX и суррогатные пары, проверку
        // UTF-8, повтор ключа в одном объекте, лишние символы после корня.
        // ====================================================================
        struct JsonValue {
            enum class Type { Null, Bool, Number, String, Array, Object };

            Type         type = Type::Null;
            bool         boolean = false;
            bool         is_integer = false;  // число без дробной части и экспоненты
            std::int64_t integer = 0;         // значение целого (с насыщением, см. ниже)
            std::string  text;                // строка (UTF-8) или запись числа
            std::vector<JsonValue>   items;   // элементы массива / значения объекта
            std::vector<std::string> keys;    // ключи объекта (параллельно items)

            const JsonValue* get(const std::string& key) const {
                for (std::size_t i = 0; i < keys.size(); ++i)
                    if (keys[i] == key) return &items[i];
                return nullptr;
            }
        };

        // Насыщение целых: всё, что больше по модулю, заведомо вне допустимого
        // диапазона любого поля, поэтому точное значение не нужно.
        inline constexpr std::int64_t INT_SATURATION = 1000000000000000LL;  // 1e15

        inline const char* type_name(const JsonValue& v) {
            switch (v.type) {
                case JsonValue::Type::Null:   return "null";
                case JsonValue::Type::Bool:   return "boolean";
                case JsonValue::Type::Number: return v.is_integer ? "integer" : "non-integer number";
                case JsonValue::Type::String: return "string";
                case JsonValue::Type::Array:  return "array";
                case JsonValue::Type::Object: return "object";
            }
            return "unknown";
        }

        // Ключ для сообщения об ошибке: простые ключи — как есть, прочие —
        // в кавычках, без управляющих символов, не длиннее 40 символов.
        inline std::string display_key(const std::string& key) {
            bool simple = !key.empty();
            for (unsigned char c : key)
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_')) { simple = false; break; }
            if (simple && key.size() <= 40) return key;

            std::string out = "[\"";
            std::size_t chars = 0;
            for (std::size_t i = 0; i < key.size(); ++i) {
                unsigned char c = (unsigned char)key[i];
                if ((c & 0xC0) != 0x80) {             // начало символа UTF-8
                    if (++chars > 40) { out += "..."; break; }
                }
                if (c < 0x20)              out += '?';
                else if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
                else                        out += (char)c;
            }
            return out + "\"]";
        }

        inline std::string child_path(const std::string& parent, const std::string& key) {
            std::string k = display_key(key);
            if (k[0] == '[') return parent + k;
            return parent.empty() ? k : parent + "." + k;
        }

        inline std::string index_path(const std::string& parent, std::size_t i) {
            return parent + "[" + std::to_string(i) + "]";
        }

        class JsonParser {
        public:
            explicit JsonParser(const std::string& text) : s_(text) {}

            // Разбирает весь документ. При ошибке возвращает false и текст.
            bool parse(JsonValue& out, std::string& error) {
                skip_ws();
                if (pos_ >= s_.size()) {
                    error = "request body is empty (expected a JSON object)";
                    return false;
                }
                bool ok = parse_value(out, "", 0);
                if (ok) {
                    skip_ws();
                    if (pos_ != s_.size()) ok = fail("unexpected data after the root JSON value");
                }
                if (!ok) error = error_;
                return ok;
            }

        private:
            static constexpr int MAX_DEPTH = 32;

            const std::string& s_;
            std::size_t pos_ = 0;
            std::string error_;

            // Синтаксическая ошибка с позицией (строка и столбец в символах).
            bool fail(const std::string& reason) {
                if (!error_.empty()) return false;
                std::size_t line = 1, col = 1;
                for (std::size_t i = 0; i < pos_ && i < s_.size(); ++i) {
                    unsigned char c = (unsigned char)s_[i];
                    if (c == '\n')              { ++line; col = 1; }
                    else if ((c & 0xC0) != 0x80) ++col;
                }
                error_ = "invalid JSON at line " + std::to_string(line) +
                         ", column " + std::to_string(col) + ": " +
                         (pos_ >= s_.size() ? "unexpected end of input" : reason);
                return false;
            }

            // Ошибка, привязанная к полю (повтор ключа).
            bool fail_at(const std::string& path, const std::string& reason) {
                if (error_.empty()) error_ = path + ": " + reason;
                return false;
            }

            void skip_ws() {
                while (pos_ < s_.size()) {
                    char c = s_[pos_];
                    if (c == ' ' || c == '\t' || c == '\n' || c == '\r') ++pos_;
                    else break;
                }
            }

            static bool is_digit(char c) { return c >= '0' && c <= '9'; }

            bool parse_value(JsonValue& v, const std::string& path, int depth) {
                if (pos_ >= s_.size()) return fail("value expected");
                char c = s_[pos_];
                if (c == '{') return parse_object(v, path, depth + 1);
                if (c == '[') return parse_array(v, path, depth + 1);
                if (c == '"') { v.type = JsonValue::Type::String; return parse_string(v.text); }
                if (c == '-' || is_digit(c)) return parse_number(v);
                if (c == 't') return parse_literal("true",  v, JsonValue::Type::Bool, true);
                if (c == 'f') return parse_literal("false", v, JsonValue::Type::Bool, false);
                if (c == 'n') return parse_literal("null",  v, JsonValue::Type::Null, false);
                if ((unsigned char)c == 0xEF && s_.compare(pos_, 3, "\xEF\xBB\xBF") == 0)
                    return fail("UTF-8 byte order mark is not allowed");
                return fail("unexpected character, value expected");
            }

            bool parse_literal(const char* word, JsonValue& v, JsonValue::Type t, bool b) {
                std::string w(word);
                if (s_.compare(pos_, w.size(), w) != 0) return fail("invalid literal");
                pos_ += w.size();
                v.type = t;
                v.boolean = b;
                return true;
            }

            bool parse_object(JsonValue& v, const std::string& path, int depth) {
                if (depth > MAX_DEPTH) return fail("nesting is too deep");
                v.type = JsonValue::Type::Object;
                ++pos_;                                  // '{'
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }

                std::set<std::string> seen;
                while (true) {
                    skip_ws();
                    if (pos_ >= s_.size() || s_[pos_] != '"')
                        return fail("object key in double quotes expected");
                    std::string key;
                    if (!parse_string(key)) return false;
                    std::string kpath = child_path(path, key);
                    if (!seen.insert(key).second)
                        return fail_at(kpath, "duplicate key in JSON object");

                    skip_ws();
                    if (pos_ >= s_.size() || s_[pos_] != ':')
                        return fail("':' expected after object key");
                    ++pos_;
                    skip_ws();

                    v.keys.push_back(key);
                    v.items.emplace_back();
                    if (!parse_value(v.items.back(), kpath, depth)) return false;

                    skip_ws();
                    if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                    if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
                    return fail("',' or '}' expected in object");
                }
            }

            bool parse_array(JsonValue& v, const std::string& path, int depth) {
                if (depth > MAX_DEPTH) return fail("nesting is too deep");
                v.type = JsonValue::Type::Array;
                ++pos_;                                  // '['
                skip_ws();
                if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }

                while (true) {
                    skip_ws();
                    v.items.emplace_back();
                    if (!parse_value(v.items.back(), index_path(path, v.items.size() - 1), depth))
                        return false;
                    skip_ws();
                    if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
                    if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
                    return fail("',' or ']' expected in array");
                }
            }

            // Число по грамматике JSON: -?(0|[1-9]\d*)(\.\d+)?([eE][+-]?\d+)?
            bool parse_number(JsonValue& v) {
                std::size_t start = pos_;
                bool neg = false;
                if (s_[pos_] == '-') { neg = true; ++pos_; }
                if (pos_ >= s_.size() || !is_digit(s_[pos_])) return fail("digit expected in number");
                std::size_t int_begin = pos_;
                if (s_[pos_] == '0') {
                    ++pos_;
                    if (pos_ < s_.size() && is_digit(s_[pos_]))
                        return fail("leading zeros are not allowed in numbers");
                } else {
                    while (pos_ < s_.size() && is_digit(s_[pos_])) ++pos_;
                }
                std::size_t int_end = pos_;

                bool integer = true;
                if (pos_ < s_.size() && s_[pos_] == '.') {
                    integer = false;
                    ++pos_;
                    if (pos_ >= s_.size() || !is_digit(s_[pos_]))
                        return fail("digit expected after decimal point");
                    while (pos_ < s_.size() && is_digit(s_[pos_])) ++pos_;
                }
                if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
                    integer = false;
                    ++pos_;
                    if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
                    if (pos_ >= s_.size() || !is_digit(s_[pos_]))
                        return fail("digit expected in exponent");
                    while (pos_ < s_.size() && is_digit(s_[pos_])) ++pos_;
                }

                v.type = JsonValue::Type::Number;
                v.is_integer = integer;
                v.text = s_.substr(start, std::min<std::size_t>(pos_ - start, 32));
                if (integer) {
                    std::int64_t acc = 0;   // без переполнения: насыщаем до 1e15
                    for (std::size_t i = int_begin; i < int_end; ++i) {
                        acc = acc * 10 + (s_[i] - '0');
                        if (acc > INT_SATURATION) { acc = INT_SATURATION; break; }
                    }
                    v.integer = neg ? -acc : acc;
                }
                return true;
            }

            bool read_hex4(unsigned& cp) {
                if (pos_ + 4 > s_.size()) { pos_ = s_.size(); return fail("truncated \\u escape"); }
                cp = 0;
                for (int i = 0; i < 4; ++i) {
                    char c = s_[pos_];
                    unsigned d;
                    if (c >= '0' && c <= '9')      d = (unsigned)(c - '0');
                    else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
                    else return fail("invalid hex digit in \\u escape");
                    cp = cp * 16 + d;
                    ++pos_;
                }
                return true;
            }

            static void append_utf8(std::string& out, unsigned cp) {
                if (cp < 0x80) {
                    out += (char)cp;
                } else if (cp < 0x800) {
                    out += (char)(0xC0 | (cp >> 6));
                    out += (char)(0x80 | (cp & 0x3F));
                } else if (cp < 0x10000) {
                    out += (char)(0xE0 | (cp >> 12));
                    out += (char)(0x80 | ((cp >> 6) & 0x3F));
                    out += (char)(0x80 | (cp & 0x3F));
                } else {
                    out += (char)(0xF0 | (cp >> 18));
                    out += (char)(0x80 | ((cp >> 12) & 0x3F));
                    out += (char)(0x80 | ((cp >> 6) & 0x3F));
                    out += (char)(0x80 | (cp & 0x3F));
                }
            }

            // Строка: экранирование, \uXXXX с суррогатными парами, проверка UTF-8.
            bool parse_string(std::string& out) {
                ++pos_;                                  // открывающая кавычка
                while (true) {
                    if (pos_ >= s_.size()) return fail("unterminated string");
                    unsigned char c = (unsigned char)s_[pos_];

                    if (c == '"') { ++pos_; return true; }

                    if (c == '\\') {
                        ++pos_;
                        if (pos_ >= s_.size()) return fail("unterminated string");
                        char e = s_[pos_];
                        switch (e) {
                            case '"':  out += '"';  ++pos_; break;
                            case '\\': out += '\\'; ++pos_; break;
                            case '/':  out += '/';  ++pos_; break;
                            case 'b':  out += '\b'; ++pos_; break;
                            case 'f':  out += '\f'; ++pos_; break;
                            case 'n':  out += '\n'; ++pos_; break;
                            case 'r':  out += '\r'; ++pos_; break;
                            case 't':  out += '\t'; ++pos_; break;
                            case 'u': {
                                ++pos_;
                                unsigned cp = 0;
                                if (!read_hex4(cp)) return false;
                                if (cp >= 0xD800 && cp <= 0xDBFF) {
                                    if (pos_ + 1 < s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                                        pos_ += 2;
                                        unsigned lo = 0;
                                        if (!read_hex4(lo)) return false;
                                        if (lo < 0xDC00 || lo > 0xDFFF)
                                            return fail("invalid low surrogate in \\u escape");
                                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                    } else {
                                        return fail("unpaired high surrogate in \\u escape");
                                    }
                                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                                    return fail("unpaired low surrogate in \\u escape");
                                }
                                append_utf8(out, cp);
                                break;
                            }
                            default:
                                return fail("invalid escape sequence in string");
                        }
                        continue;
                    }

                    if (c < 0x20) return fail("unescaped control character in string");
                    if (c < 0x80) { out += (char)c; ++pos_; continue; }

                    // Многобайтовый символ UTF-8: проверяем корректность.
                    std::size_t len;
                    unsigned cp;
                    if (c >= 0xC2 && c <= 0xDF)      { len = 2; cp = c & 0x1F; }
                    else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
                    else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
                    else return fail("invalid UTF-8 byte in string");
                    if (pos_ + len > s_.size()) return fail("truncated UTF-8 sequence in string");
                    for (std::size_t i = 1; i < len; ++i) {
                        unsigned char cc = (unsigned char)s_[pos_ + i];
                        if ((cc & 0xC0) != 0x80) return fail("invalid UTF-8 sequence in string");
                        cp = (cp << 6) | (cc & 0x3F);
                    }
                    if ((len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) ||
                        cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                        return fail("invalid UTF-8 sequence in string");
                    out.append(s_, pos_, len);
                    pos_ += len;
                }
            }
        };

        inline bool parse_json(const std::string& text, JsonValue& out, std::string& error) {
            JsonParser p(text);
            return p.parse(out, error);
        }

        // ====================================================================
        // 2. Чтение полей запроса с различением «нет поля» и «неверный тип».
        // ====================================================================
        struct FieldReader {
            std::string error;

            bool ok() const { return error.empty(); }
            void fail(const std::string& msg) { if (error.empty()) error = msg; }

            const JsonValue* require(const JsonValue& obj, const std::string& base, const char* key) {
                const JsonValue* v = obj.get(key);
                if (!v) fail(child_path(base, key) + " is required");
                return v;
            }

            const JsonValue* object(const JsonValue& obj, const std::string& base, const char* key) {
                const JsonValue* v = require(obj, base, key);
                if (v && v->type != JsonValue::Type::Object) {
                    fail(child_path(base, key) + " must be an object (got " + type_name(*v) + ")");
                    return nullptr;
                }
                return ok() ? v : nullptr;
            }

            const JsonValue* array(const JsonValue& obj, const std::string& base, const char* key) {
                const JsonValue* v = require(obj, base, key);
                if (v && v->type != JsonValue::Type::Array) {
                    fail(child_path(base, key) + " must be an array (got " + type_name(*v) + ")");
                    return nullptr;
                }
                return ok() ? v : nullptr;
            }

            void string_value(const JsonValue& v, const std::string& path, std::string& out) {
                if (v.type != JsonValue::Type::String)
                    fail(path + " must be a string (got " + type_name(v) + ")");
                else
                    out = v.text;
            }

            void string(const JsonValue& obj, const std::string& base, const char* key, std::string& out) {
                if (const JsonValue* v = require(obj, base, key))
                    string_value(*v, child_path(base, key), out);
            }

            // what — ожидаемое значение, например "a positive integer".
            void integer_value(const JsonValue& v, const std::string& path,
                               const char* what, std::int64_t& out) {
                if (v.type != JsonValue::Type::Number || !v.is_integer)
                    fail(path + " must be " + what + " (got " + type_name(v) + ")");
                else
                    out = v.integer;
            }

            void integer(const JsonValue& obj, const std::string& base, const char* key,
                         const char* what, std::int64_t& out) {
                if (const JsonValue* v = require(obj, base, key))
                    integer_value(*v, child_path(base, key), what, out);
            }
        };

        // ====================================================================
        // 3. Вспомогательные проверки строк и времени.
        // ====================================================================

        // Декодирует следующий символ корректной строки UTF-8.
        inline unsigned next_code_point(const std::string& s, std::size_t& i) {
            unsigned char c = (unsigned char)s[i];
            std::size_t len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
            unsigned cp = len == 1 ? c : len == 2 ? (c & 0x1Fu) : len == 3 ? (c & 0x0Fu) : (c & 0x07u);
            for (std::size_t k = 1; k < len && i + k < s.size(); ++k)
                cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3Fu);
            i += len;
            return cp;
        }

        // Строка из одних пробелов (включая Unicode-пробелы) считается пустой.
        inline bool is_blank(const std::string& s) {
            std::size_t i = 0;
            while (i < s.size()) {
                unsigned cp = next_code_point(s, i);
                bool space = (cp >= 0x09 && cp <= 0x0D) || cp == 0x20 || cp == 0x85 ||
                             cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200B) ||
                             cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F ||
                             cp == 0x3000 || cp == 0xFEFF;
                if (!space) return false;
            }
            return true;
        }

        inline bool has_control_chars(const std::string& s) {
            for (unsigned char c : s)
                if (c < 0x20) return true;
            return false;
        }

        // Подпись (идентификатор или адрес): непустая, без управляющих символов.
        inline std::string check_label(const std::string& value, const std::string& path) {
            if (is_blank(value))          return path + " must be a non-empty string";
            if (has_control_chars(value)) return path + " must not contain control characters";
            return "";
        }

        // Строго HH:MM, 00:00..23:59 → минуты от полуночи.
        inline bool parse_hhmm(const std::string& s, std::int64_t& minutes) {
            if (s.size() != 5 || s[2] != ':') return false;
            for (int i : {0, 1, 3, 4})
                if (s[i] < '0' || s[i] > '9') return false;
            int h = (s[0] - '0') * 10 + (s[1] - '0');
            int m = (s[3] - '0') * 10 + (s[4] - '0');
            if (h > 23 || m > 59) return false;
            minutes = h * 60 + m;
            return true;
        }

        // Только для времён из принятого расписания (0..1439).
        inline std::string to_hhmm(std::int64_t minutes) {
            if (minutes < 0 || minutes >= 24 * 60)
                throw std::logic_error("time outside of the working day: " + std::to_string(minutes));
            std::string out = "00:00";
            out[0] = (char)('0' + minutes / 60 / 10);
            out[1] = (char)('0' + minutes / 60 % 10);
            out[3] = (char)('0' + minutes % 60 / 10);
            out[4] = (char)('0' + minutes % 60 % 10);
            return out;
        }

        // ====================================================================
        // 4. Модель для расчёта: всё в целых минутах и индексах матрицы.
        // ====================================================================
        struct Model {
            std::vector<std::vector<std::int64_t>> travel;   // travel[i][j], i → j
            std::size_t depot = 0;                            // индекс склада в матрице
            std::vector<std::size_t>  order_loc;              // индекс точки заказа
            std::vector<std::int64_t> order_from, order_to, order_service, order_weight;
            std::vector<std::int64_t> veh_start, veh_end, veh_capacity;
        };

        inline Model build_model(const Input& in) {
            Model m;
            std::map<std::string, std::size_t> index;         // location_id → индекс
            for (std::size_t i = 0; i < in.location_ids.size(); ++i)
                index[in.location_ids[i]] = i;

            auto loc = [&](const std::string& id) {
                auto it = index.find(id);
                if (it == index.end()) throw std::invalid_argument("unknown location_id: " + id);
                return it->second;
            };
            auto minutes = [](const std::string& hhmm) {
                std::int64_t v = 0;
                if (!parse_hhmm(hhmm, v)) throw std::invalid_argument("bad time: " + hhmm);
                return v;
            };

            m.travel = in.travel_minutes;
            m.depot  = loc(in.depot.location_id);
            for (const auto& o : in.orders) {
                m.order_loc.push_back(loc(o.location_id));
                m.order_from.push_back(minutes(o.window_from));
                m.order_to.push_back(minutes(o.window_to));
                m.order_service.push_back(o.service_minutes);
                m.order_weight.push_back(o.weight_kg);
            }
            for (const auto& v : in.vehicles) {
                m.veh_start.push_back(minutes(v.shift_start));
                m.veh_end.push_back(minutes(v.shift_end));
                m.veh_capacity.push_back(v.capacity_kg);
            }
            return m;
        }

        // Расписание одного рейса. Ожидание и разгрузка не входят в travel.
        struct StopTimes {
            std::int64_t arrival = 0, service_start = 0, service_end = 0, wait = 0;
        };

        struct TripSchedule {
            bool feasible = false;
            std::int64_t travel = 0;        // время в пути: выезд, переезды, возврат
            std::int64_t return_time = 0;
            std::vector<StopTimes> stops;
        };

        // Пересчитывает рейс машины v с начала смены для последовательности
        // заказов seq. Рейс допустим, если каждая доставка завершается не позже
        // конца окна, а машина возвращается на склад не позже конца смены.
        inline TripSchedule simulate_trip(const Model& m, std::size_t v,
                                          const std::vector<std::size_t>& seq) {
            TripSchedule t;
            std::int64_t time = m.veh_start[v];
            std::size_t  prev = m.depot;
            for (std::size_t o : seq) {
                std::size_t cur = m.order_loc[o];
                StopTimes st;
                st.arrival       = time + m.travel[prev][cur];
                st.service_start = std::max(st.arrival, m.order_from[o]);
                st.wait          = st.service_start - st.arrival;
                st.service_end   = st.service_start + m.order_service[o];
                t.travel += m.travel[prev][cur];
                if (st.service_end > m.order_to[o]) return t;      // окно нарушено
                t.stops.push_back(st);
                time = st.service_end;
                prev = cur;
            }
            t.travel     += m.travel[prev][m.depot];
            t.return_time = time + m.travel[prev][m.depot];
            t.feasible    = t.return_time <= m.veh_end[v];
            return t;
        }

    } // namespace detail

    // ------------------------------------------------------------------------
    // Разбор JSON-тела запроса в Input.
    // Ошибки синтаксиса, повтор ключа, отсутствие поля и неверный тип
    // записываются в in.parse_error и возвращаются из validate().
    // ------------------------------------------------------------------------
    inline Input parse(const std::string& body) {
        using detail::JsonValue;
        Input in;
        JsonValue root;
        std::string err;
        if (!detail::parse_json(body, root, err)) { in.parse_error = err; return in; }
        if (root.type != JsonValue::Type::Object) {
            in.parse_error = std::string("request body must be a JSON object (got ") +
                             detail::type_name(root) + ")";
            return in;
        }

        detail::FieldReader r;
        const char* POSITIVE     = "a positive integer";
        const char* NON_NEGATIVE = "a non-negative integer";

        if (const JsonValue* d = r.object(root, "", "depot")) {
            r.string(*d, "depot", "location_id", in.depot.location_id);
            r.string(*d, "depot", "address",     in.depot.address);
        }

        if (const JsonValue* a = r.array(root, "", "vehicles")) {
            for (std::size_t i = 0; i < a->items.size() && r.ok(); ++i) {
                const JsonValue& item = a->items[i];
                std::string p = detail::index_path("vehicles", i);
                if (item.type != JsonValue::Type::Object) {
                    r.fail(p + " must be an object (got " + detail::type_name(item) + ")");
                    break;
                }
                Vehicle v;
                r.string (item, p, "id",          v.id);
                r.integer(item, p, "capacity_kg", POSITIVE, v.capacity_kg);
                r.string (item, p, "shift_start", v.shift_start);
                r.string (item, p, "shift_end",   v.shift_end);
                in.vehicles.push_back(v);
            }
        }

        if (const JsonValue* a = r.array(root, "", "orders")) {
            for (std::size_t i = 0; i < a->items.size() && r.ok(); ++i) {
                const JsonValue& item = a->items[i];
                std::string p = detail::index_path("orders", i);
                if (item.type != JsonValue::Type::Object) {
                    r.fail(p + " must be an object (got " + detail::type_name(item) + ")");
                    break;
                }
                Order o;
                r.string (item, p, "id",              o.id);
                r.string (item, p, "location_id",     o.location_id);
                r.string (item, p, "address",         o.address);
                r.integer(item, p, "weight_kg",       POSITIVE, o.weight_kg);
                r.string (item, p, "window_from",     o.window_from);
                r.string (item, p, "window_to",       o.window_to);
                r.integer(item, p, "service_minutes", NON_NEGATIVE, o.service_minutes);
                in.orders.push_back(o);
            }
        }

        if (const JsonValue* a = r.array(root, "", "location_ids")) {
            for (std::size_t i = 0; i < a->items.size() && r.ok(); ++i) {
                std::string id;
                r.string_value(a->items[i], detail::index_path("location_ids", i), id);
                in.location_ids.push_back(id);
            }
        }

        if (const JsonValue* a = r.array(root, "", "travel_minutes")) {
            for (std::size_t i = 0; i < a->items.size() && r.ok(); ++i) {
                const JsonValue& row = a->items[i];
                std::string p = detail::index_path("travel_minutes", i);
                if (row.type != JsonValue::Type::Array) {
                    r.fail(p + " must be an array (got " + detail::type_name(row) + ")");
                    break;
                }
                std::vector<std::int64_t> values;
                for (std::size_t j = 0; j < row.items.size() && r.ok(); ++j) {
                    std::int64_t x = 0;
                    r.integer_value(row.items[j], detail::index_path(p, j), NON_NEGATIVE, x);
                    values.push_back(x);
                }
                in.travel_minutes.push_back(values);
            }
        }

        in.parse_error = r.error;
        return in;
    }

    // ------------------------------------------------------------------------
    // Проверка входных данных.
    // Возвращает "" если всё ок, иначе — путь к полю и причину.
    // Заказ тяжелее всех машин, узкое окно или невозможность вернуться до
    // конца смены — корректные данные: такие заказы попадут в unassigned_orders.
    // ------------------------------------------------------------------------
    inline std::string validate(const Input& in) {
        using detail::check_label;
        if (!in.parse_error.empty()) return in.parse_error;

        std::string e;
        const std::string MAX_W = std::to_string(MAX_WEIGHT_KG);
        const std::string MAX_M = std::to_string(MAX_MINUTES);
        const char* HHMM = " must be a time in HH:MM format (00:00-23:59)";

        // ---- Склад ----
        if (!(e = check_label(in.depot.location_id, "depot.location_id")).empty()) return e;
        if (!(e = check_label(in.depot.address,     "depot.address")).empty())     return e;

        // ---- Машины ----
        if (in.vehicles.empty() || in.vehicles.size() > MAX_VEHICLES)
            return "vehicles must contain from 1 to " + std::to_string(MAX_VEHICLES) + " items";
        std::map<std::string, std::size_t> vehicle_ids;
        for (std::size_t i = 0; i < in.vehicles.size(); ++i) {
            const Vehicle& v = in.vehicles[i];
            std::string p = detail::index_path("vehicles", i);
            if (!(e = check_label(v.id, p + ".id")).empty()) return e;
            auto dup = vehicle_ids.emplace(v.id, i);
            if (!dup.second)
                return p + ".id must be unique (same as vehicles[" +
                       std::to_string(dup.first->second) + "].id)";
            if (v.capacity_kg <= 0)           return p + ".capacity_kg must be a positive integer";
            if (v.capacity_kg > MAX_WEIGHT_KG) return p + ".capacity_kg must not exceed " + MAX_W;
            std::int64_t start = 0, end = 0;
            if (!detail::parse_hhmm(v.shift_start, start)) return p + ".shift_start" + HHMM;
            if (!detail::parse_hhmm(v.shift_end, end))     return p + ".shift_end" + HHMM;
            if (start >= end) return p + ".shift_end must be later than shift_start";
        }

        // ---- Заказы ----
        if (in.orders.empty() || in.orders.size() > MAX_ORDERS)
            return "orders must contain from 1 to " + std::to_string(MAX_ORDERS) + " items";
        std::map<std::string, std::size_t> order_ids;
        for (std::size_t i = 0; i < in.orders.size(); ++i) {
            const Order& o = in.orders[i];
            std::string p = detail::index_path("orders", i);
            if (!(e = check_label(o.id, p + ".id")).empty()) return e;
            auto dup = order_ids.emplace(o.id, i);
            if (!dup.second)
                return p + ".id must be unique (same as orders[" +
                       std::to_string(dup.first->second) + "].id)";
            if (!(e = check_label(o.location_id, p + ".location_id")).empty()) return e;
            if (!(e = check_label(o.address,     p + ".address")).empty())     return e;
            if (o.weight_kg <= 0)            return p + ".weight_kg must be a positive integer";
            if (o.weight_kg > MAX_WEIGHT_KG) return p + ".weight_kg must not exceed " + MAX_W;
            std::int64_t from = 0, to = 0;
            if (!detail::parse_hhmm(o.window_from, from)) return p + ".window_from" + HHMM;
            if (!detail::parse_hhmm(o.window_to, to))     return p + ".window_to" + HHMM;
            if (from > to)
                return p + ".window_to must not be earlier than window_from "
                           "(windows across midnight are not supported)";
            if (o.service_minutes < 0)
                return p + ".service_minutes must be a non-negative integer";
            if (o.service_minutes > MAX_MINUTES)
                return p + ".service_minutes must not exceed " + MAX_M;
        }

        // ---- Точки матрицы ----
        if (in.location_ids.empty() || in.location_ids.size() > MAX_LOCATIONS)
            return "location_ids must contain from 1 to " + std::to_string(MAX_LOCATIONS) + " items";
        std::map<std::string, std::size_t> locations;
        for (std::size_t i = 0; i < in.location_ids.size(); ++i) {
            std::string p = detail::index_path("location_ids", i);
            if (!(e = check_label(in.location_ids[i], p)).empty()) return e;
            auto dup = locations.emplace(in.location_ids[i], i);
            if (!dup.second)
                return p + " must be unique (same as location_ids[" +
                       std::to_string(dup.first->second) + "])";
        }
        if (!locations.count(in.depot.location_id))
            return "depot.location_id must be listed in location_ids";
        for (std::size_t i = 0; i < in.orders.size(); ++i)
            if (!locations.count(in.orders[i].location_id))
                return detail::index_path("orders", i) + ".location_id must be listed in location_ids";

        // ---- Матрица времени проезда ----
        const std::size_t n = in.location_ids.size();
        if (in.travel_minutes.size() != n)
            return "travel_minutes must have " + std::to_string(n) +
                   " rows (one per location_ids item)";
        for (std::size_t i = 0; i < n; ++i) {
            std::string p = detail::index_path("travel_minutes", i);
            if (in.travel_minutes[i].size() != n)
                return p + " must have " + std::to_string(n) + " elements";
            for (std::size_t j = 0; j < n; ++j) {
                std::int64_t x = in.travel_minutes[i][j];
                std::string pj = detail::index_path(p, j);
                if (x < 0)           return pj + " must be a non-negative integer";
                if (x > MAX_MINUTES) return pj + " must not exceed " + MAX_M;
                if (i == j && x != 0) return pj + " must be 0 (diagonal element)";
            }
        }
        return "";
    }

    // ------------------------------------------------------------------------
    // Расчёт: детерминированная жадная вставка.
    //
    //  1. Время → минуты от полуночи, location_id → индекс матрицы.
    //  2. Каждой машине — пустой рейс «склад → склад» (время в пути 0).
    //  3. Заказы сортируются по концу окна, при равенстве — по id.
    //  4. Для заказа перебираются машины (по vehicle.id) и все позиции
    //     вставки (от начала к концу); тот же порядок разрешает равенство.
    //  5. Вариант с перегрузом машины пропускается.
    //  6–7. Расписание кандидата пересчитывается с начала смены; кандидат
    //     допустим, если все окна и конец смены соблюдены.
    //  8. Выбирается минимальный прирост времени в пути (может быть < 0,
    //     если матрица не удовлетворяет неравенству треугольника).
    //  9. Неудача фиксируется с причиной.
    // 10. Каждый заказ ровно один раз: в маршруте или в unassigned_orders.
    // Предполагается, что Input прошёл validate().
    // ------------------------------------------------------------------------
    inline Output calculate(const Input& in) {
        const detail::Model m = detail::build_model(in);
        const std::size_t V = in.vehicles.size();
        const std::size_t N = in.orders.size();

        // Машины по vehicle.id.
        std::vector<std::size_t> vehicles(V);
        for (std::size_t i = 0; i < V; ++i) vehicles[i] = i;
        std::sort(vehicles.begin(), vehicles.end(), [&](std::size_t a, std::size_t b) {
            return in.vehicles[a].id < in.vehicles[b].id;
        });

        // Заказы по (window_to, id).
        std::vector<std::size_t> orders(N);
        for (std::size_t i = 0; i < N; ++i) orders[i] = i;
        std::sort(orders.begin(), orders.end(), [&](std::size_t a, std::size_t b) {
            if (m.order_to[a] != m.order_to[b]) return m.order_to[a] < m.order_to[b];
            return in.orders[a].id < in.orders[b].id;
        });

        // Текущие рейсы: последовательность заказов, загрузка и последнее
        // проверенное расписание.
        std::vector<std::vector<std::size_t>> seq(V);
        std::vector<std::int64_t>             load(V, 0);
        std::vector<detail::TripSchedule>     sched(V);
        for (std::size_t v = 0; v < V; ++v) sched[v] = detail::simulate_trip(m, v, seq[v]);

        std::int64_t max_capacity = 0;
        for (std::int64_t c : m.veh_capacity) max_capacity = std::max(max_capacity, c);

        Output out;
        for (std::size_t o : orders) {
            if (m.order_weight[o] > max_capacity) {
                out.unassigned_orders.push_back({in.orders[o].id, in.orders[o].address,
                                                 REASON_TOO_HEAVY});
                continue;
            }

            bool found = false;
            std::size_t best_v = 0, best_pos = 0;
            std::int64_t best_delta = 0;
            detail::TripSchedule best_sched;

            for (std::size_t v : vehicles) {
                if (load[v] + m.order_weight[o] > m.veh_capacity[v]) continue;
                for (std::size_t pos = 0; pos <= seq[v].size(); ++pos) {
                    std::vector<std::size_t> candidate = seq[v];
                    candidate.insert(candidate.begin() + (std::ptrdiff_t)pos, o);
                    detail::TripSchedule t = detail::simulate_trip(m, v, candidate);
                    if (!t.feasible) continue;
                    std::int64_t delta = t.travel - sched[v].travel;
                    if (!found || delta < best_delta) {
                        found = true;
                        best_v = v; best_pos = pos; best_delta = delta;
                        best_sched = t;
                    }
                }
            }

            if (!found) {
                out.unassigned_orders.push_back({in.orders[o].id, in.orders[o].address,
                                                 REASON_NO_INSERTION});
                continue;
            }
            seq[best_v].insert(seq[best_v].begin() + (std::ptrdiff_t)best_pos, o);
            load[best_v] += m.order_weight[o];
            sched[best_v] = best_sched;
        }

        // Каждый заказ — ровно один раз.
        std::vector<int> seen(N, 0);
        for (std::size_t v = 0; v < V; ++v)
            for (std::size_t o : seq[v]) ++seen[o];
        std::map<std::string, std::size_t> by_id;
        for (std::size_t i = 0; i < N; ++i) by_id[in.orders[i].id] = i;
        for (const auto& u : out.unassigned_orders) ++seen[by_id.at(u.order_id)];
        for (int c : seen)
            if (c != 1) throw std::logic_error("order accounting mismatch in route planner");

        // Ответ: непустые рейсы по vehicle_id.
        for (std::size_t v : vehicles) {
            if (seq[v].empty()) continue;
            const detail::TripSchedule& t = sched[v];
            RouteResult r;
            r.vehicle_id     = in.vehicles[v].id;
            r.capacity_kg    = in.vehicles[v].capacity_kg;
            r.load_kg        = load[v];
            r.departure      = m.veh_start[v];
            r.return_time    = t.return_time;
            r.travel_minutes = t.travel;
            for (std::size_t k = 0; k < seq[v].size(); ++k) {
                const Order& o = in.orders[seq[v][k]];
                StopResult s;
                s.order_id      = o.id;
                s.location_id   = o.location_id;
                s.address       = o.address;
                s.weight_kg     = o.weight_kg;
                s.arrival       = t.stops[k].arrival;
                s.service_start = t.stops[k].service_start;
                s.service_end   = t.stops[k].service_end;
                s.wait_minutes  = t.stops[k].wait;
                r.stops.push_back(s);
            }
            out.assigned_orders      += (std::int64_t)r.stops.size();
            out.total_travel_minutes += r.travel_minutes;
            out.routes.push_back(r);
        }

        out.total_orders     = (std::int64_t)N;
        out.unassigned_count = (std::int64_t)out.unassigned_orders.size();
        out.used_vehicles    = (std::int64_t)out.routes.size();
        out.status = out.assigned_orders == out.total_orders ? "complete"
                   : out.assigned_orders == 0                ? "unassigned"
                                                             : "partial";
        return out;
    }

    // ------------------------------------------------------------------------
    // Формирование JSON-ответа из Output.
    // ------------------------------------------------------------------------
    inline std::string to_json(const Output& out) {
        using detail::to_hhmm;

        JArr routes;
        for (const RouteResult& r : out.routes) {
            JArr stops;
            for (const StopResult& s : r.stops) {
                JObj so;
                so.str ("order_id",      s.order_id);
                so.str ("location_id",   s.location_id);
                so.str ("address",       s.address);
                so.int_("weight_kg",     s.weight_kg);
                so.str ("arrival_time",  to_hhmm(s.arrival));
                so.str ("service_start", to_hhmm(s.service_start));
                so.str ("service_end",   to_hhmm(s.service_end));
                so.int_("wait_minutes",  s.wait_minutes);
                stops.add(so.str());
            }
            JObj ro;
            ro.str ("vehicle_id",     r.vehicle_id);
            ro.int_("capacity_kg",    r.capacity_kg);
            ro.int_("load_kg",        r.load_kg);
            ro.str ("departure_time", to_hhmm(r.departure));
            ro.str ("return_time",    to_hhmm(r.return_time));
            ro.int_("travel_minutes", r.travel_minutes);
            ro.raw ("stops",          stops.str());
            routes.add(ro.str());
        }

        JArr unassigned;
        for (const UnassignedOrder& u : out.unassigned_orders) {
            JObj uo;
            uo.str("order_id", u.order_id);
            uo.str("address",  u.address);
            uo.str("reason",   u.reason);
            unassigned.add(uo.str());
        }

        JObj summary;
        summary.int_("total_orders",         out.total_orders);
        summary.int_("assigned_orders",      out.assigned_orders);
        summary.int_("unassigned_orders",    out.unassigned_count);
        summary.int_("used_vehicles",        out.used_vehicles);
        summary.int_("total_travel_minutes", out.total_travel_minutes);

        JObj o;
        o.str("status",            out.status);
        o.raw("routes",            routes.str());
        o.raw("unassigned_orders", unassigned.str());
        o.raw("summary",           summary.str());
        return o.str();
    }

} // namespace TaskVariant
