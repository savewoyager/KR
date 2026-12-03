// confgen - транслятор учебного конфигурационного языка в YAML (вариант №14).
//
// Вход  : текст на учебном конфигурационном языке (стандартный ввод).
// Выход : YAML (стандартный вывод).
// Ошибки: сообщение со строкой и столбцом в stderr, код возврата 1.
//
// Грамматика:
//   программа   := { объявление | значение }
//   объявление  := "var" ИМЯ ":=" значение
//   значение    := ЧИСЛО | СТРОКА | МАССИВ | ВЫРАЖЕНИЕ
//   ЧИСЛО       := [1-9][0-9]*
//   ИМЯ         := [_A-Z][_a-zA-Z0-9]*
//   СТРОКА      := "[[" любые символы до первого "]]" "]]"
//   МАССИВ      := "#(" { значение } ")"
//   ВЫРАЖЕНИЕ   := "@{" { значение | ИМЯ | "+" | "-" | "*" | "ord" } "}"   (постфиксная запись)
//
// Сборка: g++ -std=c++17 -O2 -o confgen.exe src/main.cpp

#include <climits>
#include <cstddef>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// ---------------------------------------------------------------------------
// Модель данных
// ---------------------------------------------------------------------------

struct Value {
    enum class Type { Number, String, Array };

    Type type = Type::Number;
    long long number = 0;
    std::string text;
    std::vector<Value> items;

    static Value makeNumber(long long n) {
        Value v;
        v.type = Type::Number;
        v.number = n;
        return v;
    }
    static Value makeString(std::string s) {
        Value v;
        v.type = Type::String;
        v.text = std::move(s);
        return v;
    }
    static Value makeArray(std::vector<Value> items) {
        Value v;
        v.type = Type::Array;
        v.items = std::move(items);
        return v;
    }
};

class SyntaxError : public std::runtime_error {
public:
    SyntaxError(const std::string& message, int line, int column)
        : std::runtime_error(message), line(line), column(column) {}
    int line;
    int column;
};

// ---------------------------------------------------------------------------
// Вспомогательные функции для арифметики с проверкой переполнения
// ---------------------------------------------------------------------------

static bool checkedAdd(long long a, long long b, long long& r) {
    if ((b > 0 && a > LLONG_MAX - b) || (b < 0 && a < LLONG_MIN - b)) return false;
    r = a + b;
    return true;
}

static bool checkedSub(long long a, long long b, long long& r) {
    if ((b < 0 && a > LLONG_MAX + b) || (b > 0 && a < LLONG_MIN + b)) return false;
    r = a - b;
    return true;
}

static bool checkedMul(long long a, long long b, long long& r) {
    if (a == 0 || b == 0) {
        r = 0;
        return true;
    }
    if (a > 0) {
        if (b > 0 ? a > LLONG_MAX / b : b < LLONG_MIN / a) return false;
    } else {
        if (b > 0 ? a < LLONG_MIN / b : b < LLONG_MAX / a) return false;
    }
    r = a * b;
    return true;
}

// Декодирует строку, состоящую ровно из одного символа UTF-8, в кодовую точку.
static bool decodeSingleCodePoint(const std::string& s, long long& cp) {
    if (s.empty()) return false;
    unsigned char c = static_cast<unsigned char>(s[0]);
    std::size_t n;
    if (c < 0x80) {
        n = 1;
        cp = c;
    } else if ((c >> 5) == 0x06) {
        n = 2;
        cp = c & 0x1F;
    } else if ((c >> 4) == 0x0E) {
        n = 3;
        cp = c & 0x0F;
    } else if ((c >> 3) == 0x1E) {
        n = 4;
        cp = c & 0x07;
    } else {
        return false;
    }
    if (s.size() != n) return false;
    for (std::size_t i = 1; i < n; ++i) {
        unsigned char cc = static_cast<unsigned char>(s[i]);
        if ((cc & 0xC0) != 0x80) return false;
        cp = (cp << 6) | (cc & 0x3F);
    }
    return true;
}

// ---------------------------------------------------------------------------
// Парсер (рекурсивный спуск, без отдельного лексера)
// ---------------------------------------------------------------------------

class Parser {
public:
    explicit Parser(const std::string& src) : src_(src) {}

    // Возвращает значения верхнего уровня (объявления var вывода не дают).
    std::vector<Value> parseProgram() {
        std::vector<Value> result;
        skipSpaces();
        while (!eof()) {
            if (peekWord() == "var") {
                parseDeclaration();
            } else {
                result.push_back(parseValue());
            }
            skipSpaces();
        }
        return result;
    }

private:
    static constexpr int kMaxDepth = 500;

    const std::string& src_;
    std::size_t pos_ = 0;
    int line_ = 1;
    int col_ = 1;
    int depth_ = 0;
    std::map<std::string, Value> consts_;

    // ----- работа с позицией -----

    bool eof() const { return pos_ >= src_.size(); }
    char cur() const { return eof() ? '\0' : src_[pos_]; }
    char at(std::size_t off) const { return pos_ + off < src_.size() ? src_[pos_ + off] : '\0'; }

    void advance() {
        if (eof()) return;
        unsigned char c = static_cast<unsigned char>(src_[pos_]);
        if (c == '\n') {
            ++line_;
            col_ = 1;
        } else if ((c & 0xC0) != 0x80) {  // продолжающие байты UTF-8 столбец не увеличивают
            ++col_;
        }
        ++pos_;
    }
    void advance(int n) {
        while (n-- > 0) advance();
    }

    static bool isSpace(char c) {
        return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
    }
    static bool isDigit(char c) { return c >= '0' && c <= '9'; }
    static bool isWordChar(char c) {
        return isDigit(c) || c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }
    static bool isValidName(const std::string& s) {
        if (s.empty()) return false;
        char c = s[0];
        if (!(c == '_' || (c >= 'A' && c <= 'Z'))) return false;
        for (char ch : s) {
            if (!isWordChar(ch)) return false;
        }
        return true;
    }

    void skipSpaces() {
        while (!eof() && isSpace(cur())) advance();
    }

    std::string peekWord() const {
        std::size_t p = pos_;
        while (p < src_.size() && isWordChar(src_[p])) ++p;
        return src_.substr(pos_, p - pos_);
    }

    std::string readWord() {
        std::string w = peekWord();
        advance(static_cast<int>(w.size()));
        return w;
    }

    // Текстовое описание текущего символа для сообщений об ошибках.
    std::string describeCurrent() const {
        if (eof()) return "конец ввода";
        unsigned char c = static_cast<unsigned char>(src_[pos_]);
        std::size_t len = 1;
        if (c >= 0xF0) len = 4;
        else if (c >= 0xE0) len = 3;
        else if (c >= 0xC0) len = 2;
        return "'" + src_.substr(pos_, len) + "'";
    }

    // ----- ошибки -----

    [[noreturn]] void fail(const std::string& msg) const { throw SyntaxError(msg, line_, col_); }
    [[noreturn]] static void failAt(int line, int col, const std::string& msg) {
        throw SyntaxError(msg, line, col);
    }

    // ----- грамматика -----

    void parseDeclaration() {
        advance(3);  // "var"
        skipSpaces();
        int l = line_, c = col_;
        std::string name = readWord();
        if (name.empty()) {
            fail("после 'var' ожидалось имя константы, найдено " + describeCurrent());
        }
        if (!isValidName(name)) {
            failAt(l, c, "недопустимое имя '" + name + "': имя должно соответствовать [_A-Z][_a-zA-Z0-9]*");
        }
        if (consts_.count(name)) {
            failAt(l, c, "константа '" + name + "' уже объявлена");
        }
        skipSpaces();
        if (cur() != ':' || at(1) != '=') {
            fail("ожидалось ':=' после имени константы, найдено " + describeCurrent());
        }
        advance(2);
        Value v = parseValue();
        consts_[name] = std::move(v);  // имя становится видно только после конца объявления
    }

    Value parseValue() {
        skipSpaces();
        if (eof()) fail("ожидалось значение, найден конец ввода");
        if (++depth_ > kMaxDepth) fail("слишком глубокая вложенность");

        Value result;
        char c = cur();
        if (isDigit(c)) {
            result = parseNumber();
        } else if (c == '[') {
            result = parseString();
        } else if (c == '#') {
            result = parseArray();
        } else if (c == '@') {
            result = parseExpression();
        } else if (isWordChar(c)) {
            std::string w = peekWord();
            fail("неожиданное слово '" + w +
                 "': значением могут быть число, строка, массив или @{...} (имена используются внутри @{...})");
        } else {
            fail("неожиданный символ " + describeCurrent() + ", ожидалось значение");
        }
        --depth_;
        return result;
    }

    Value parseNumber() {
        int l = line_, c = col_;
        std::string digits;
        while (isDigit(cur())) {
            digits += cur();
            advance();
        }
        if (isWordChar(cur())) {
            std::string rest = readWord();
            failAt(l, c, "недопустимый токен '" + digits + rest + "'");
        }
        if (digits[0] == '0') {
            failAt(l, c, "число '" + digits + "' недопустимо: числа задаются как [1-9][0-9]*");
        }
        long long v = 0;
        for (char d : digits) {
            int dg = d - '0';
            if (v > (LLONG_MAX - dg) / 10) failAt(l, c, "число '" + digits + "' слишком велико");
            v = v * 10 + dg;
        }
        return Value::makeNumber(v);
    }

    Value parseString() {
        int l = line_, c = col_;
        if (at(1) != '[') fail("ожидалось '[[' для начала строки");
        advance(2);
        std::string s;
        while (true) {
            if (eof()) failAt(l, c, "не закрыта строка: ожидалось ']]'");
            if (cur() == ']' && at(1) == ']') {
                advance(2);
                break;
            }
            s += cur();
            advance();
        }
        return Value::makeString(std::move(s));
    }

    Value parseArray() {
        int l = line_, c = col_;
        if (at(1) != '(') fail("ожидалось '#(' для начала массива");
        advance(2);
        std::vector<Value> items;
        while (true) {
            skipSpaces();
            if (eof()) failAt(l, c, "не закрыт массив: ожидалось ')'");
            if (cur() == ')') {
                advance();
                break;
            }
            items.push_back(parseValue());
        }
        return Value::makeArray(std::move(items));
    }

    Value parseExpression() {
        int l = line_, c = col_;
        if (at(1) != '{') fail("ожидалось '@{' для начала константного выражения");
        advance(2);
        std::vector<Value> stack;
        while (true) {
            skipSpaces();
            if (eof()) failAt(l, c, "не закрыто константное выражение: ожидалось '}'");
            char ch = cur();
            int tl = line_, tc = col_;
            if (ch == '}') {
                advance();
                break;
            }
            if (isDigit(ch) || ch == '[' || ch == '#' || ch == '@') {
                stack.push_back(parseValue());
            } else if (ch == '+' || ch == '-' || ch == '*') {
                advance();
                applyBinary(stack, ch, tl, tc);
            } else if (isWordChar(ch)) {
                std::string w = readWord();
                if (w == "ord") {
                    applyOrd(stack, tl, tc);
                } else if (!isValidName(w)) {
                    failAt(tl, tc, "неизвестное слово '" + w +
                                       "' в выражении (операции: + - * ord; имена: [_A-Z][_a-zA-Z0-9]*)");
                } else {
                    auto it = consts_.find(w);
                    if (it == consts_.end()) failAt(tl, tc, "константа '" + w + "' не объявлена");
                    stack.push_back(it->second);
                }
            } else {
                fail("неожиданный символ " + describeCurrent() + " в константном выражении");
            }
        }
        if (stack.empty()) failAt(l, c, "константное выражение пусто: нет результата");
        if (stack.size() > 1) {
            failAt(l, c, "в константном выражении осталось " + std::to_string(stack.size()) +
                             " значений в стеке, ожидалось ровно одно");
        }
        return stack.back();
    }

    void applyBinary(std::vector<Value>& st, char op, int l, int c) {
        if (st.size() < 2) {
            failAt(l, c, std::string("недостаточно операндов для '") + op + "': нужно два числа");
        }
        Value b = std::move(st.back());
        st.pop_back();
        Value a = std::move(st.back());
        st.pop_back();
        if (a.type != Value::Type::Number || b.type != Value::Type::Number) {
            failAt(l, c, std::string("операция '") + op + "' применима только к числам");
        }
        long long r = 0;
        bool ok = true;
        switch (op) {
            case '+': ok = checkedAdd(a.number, b.number, r); break;
            case '-': ok = checkedSub(a.number, b.number, r); break;
            default: ok = checkedMul(a.number, b.number, r); break;
        }
        if (!ok) failAt(l, c, std::string("переполнение при выполнении '") + op + "'");
        st.push_back(Value::makeNumber(r));
    }

    void applyOrd(std::vector<Value>& st, int l, int c) {
        if (st.empty()) failAt(l, c, "недостаточно операндов для 'ord': нужна строка из одного символа");
        Value a = std::move(st.back());
        st.pop_back();
        if (a.type != Value::Type::String) failAt(l, c, "'ord' применима только к строке");
        long long cp = 0;
        if (!decodeSingleCodePoint(a.text, cp)) {
            failAt(l, c, "'ord' применима только к строке ровно из одного символа");
        }
        st.push_back(Value::makeNumber(cp));
    }
};

// ---------------------------------------------------------------------------
// Вывод YAML
// ---------------------------------------------------------------------------

// Строки всегда выводятся в двойных кавычках - так любой текст остаётся корректным YAML.
static std::string yamlString(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string out = "\"";
    for (char ch : s) {
        unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    out += "\\x";
                    out += hex[c >> 4];
                    out += hex[c & 0x0F];
                } else {
                    out += ch;  // в том числе байты UTF-8
                }
        }
    }
    out += '"';
    return out;
}

static std::string yamlScalar(const Value& v) {
    if (v.type == Value::Type::Number) return std::to_string(v.number);
    return yamlString(v.text);
}

// Построчное представление непустого массива с отступом indent.
static std::vector<std::string> renderArray(const Value& arr, std::size_t indent) {
    std::vector<std::string> lines;
    const std::string pad(indent, ' ');
    for (const Value& item : arr.items) {
        if (item.type != Value::Type::Array) {
            lines.push_back(pad + "- " + yamlScalar(item));
        } else if (item.items.empty()) {
            lines.push_back(pad + "- []");
        } else {
            std::vector<std::string> sub = renderArray(item, indent + 2);
            // Первая строка вложенного массива пристыковывается к дефису: "- - 1"
            sub[0] = pad + "- " + sub[0].substr(indent + 2);
            lines.insert(lines.end(), sub.begin(), sub.end());
        }
    }
    return lines;
}

static std::string renderDocument(const Value& v) {
    if (v.type != Value::Type::Array) return yamlScalar(v) + "\n";
    if (v.items.empty()) return "[]\n";
    std::string out;
    for (const std::string& line : renderArray(v, 0)) out += line + "\n";
    return out;
}

// ---------------------------------------------------------------------------
// main
// ---------------------------------------------------------------------------

int main() {
    std::ostringstream buffer;
    buffer << std::cin.rdbuf();
    std::string input = buffer.str();
    if (input.compare(0, 3, "\xEF\xBB\xBF") == 0) input.erase(0, 3);  // BOM от Блокнота
    // Переводы строк CRLF -> LF, чтобы результат не зависел от платформы и редактора
    for (std::size_t i = input.find("\r\n"); i != std::string::npos; i = input.find("\r\n", i)) {
        input.erase(i, 1);
    }

    try {
        Parser parser(input);
        std::vector<Value> values = parser.parseProgram();

        std::string out;
        for (const Value& v : values) {
            if (values.size() > 1) out += "---\n";  // несколько значений - несколько YAML-документов
            out += renderDocument(v);
        }
        std::cout << out;
    } catch (const SyntaxError& e) {
        std::cerr << "Синтаксическая ошибка (строка " << e.line << ", столбец " << e.column
                  << "): " << e.what() << "\n";
        return 1;
    }
    return 0;
}
