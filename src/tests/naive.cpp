#include "naive.h"

#include <cstring>
#include <regex>

namespace naive {

using Row = std::vector<Cell>;
using Texts = std::vector<std::string>;

std::vector<Texts> parse(const std::string& text, char delimiter)
{
    std::vector<Texts> rows;
    size_t i = 0;
    while (i < text.size()) {
        Texts row;
        for (bool more = true; more;) {
            std::string cell;
            if (i < text.size() && text[i] == '"') {
                i++;
                while (i < text.size()) {
                    if (text[i] != '"') {
                        cell += text[i++];
                    } else if (i + 1 < text.size() && text[i + 1] == '"') {
                        cell += '"';
                        i += 2;
                    } else {
                        i++;
                        break;
                    }
                }
            }
            while (i < text.size() && text[i] != delimiter && text[i] != '\r' && text[i] != '\n')
                cell += text[i++];
            row.push_back(cell);
            more = i < text.size() && text[i] == delimiter;
            if (more)
                i++;
        }
        if (i < text.size() && text[i] == '\r')
            i++;
        if (i < text.size() && text[i] == '\n') {
            // LF, or the second half of CRLF.
            i++;
        }
        rows.push_back(row);
    }
    return rows;
}

static std::string strip(std::string s)
{
    const auto starts = [&](const char* t) { return s.rfind(t, 0) == 0; };
    const auto ends = [&](const std::string& t) {
        return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
    };
    const std::vector<std::string> blanks = { " ", "\t", "\r", "\n", "\xC2\xA0" };
    for (bool again = true; again;) {
        again = false;
        for (const std::string& b : blanks) {
            if (starts(b.c_str()) && !s.empty()) {
                s = s.substr(b.size());
                again = true;
            } else if (ends(b)) {
                s = s.substr(0, s.size() - b.size());
                again = true;
            }
        }
    }
    return s;
}

// The number in a single way of writing it, or an empty text if it is not one.
static std::string find_canonical(const std::string& s, char point)
{
    static const std::regex dot("([+-]?)([0-9]{1,3}(?:,[0-9]{3})+|[0-9]*)(?:\\.([0-9]+))?");
    static const std::regex comma("([+-]?)([0-9]{1,3}(?:\\.[0-9]{3})+|[0-9]*)(?:,([0-9]+))?");
    std::smatch m;
    if (!std::regex_match(s, m, point == '.' ? dot : comma))
        return "";
    std::string whole, fraction = m[3].str();
    for (const char c : m[2].str()) {
        if (c >= '0' && c <= '9')
            whole += c;
    }
    if ((whole.empty() && fraction.empty()) || whole.size() > 15 ||
        (whole.size() > 1 && whole[0] == '0'))
        return "";
    while (!fraction.empty() && fraction.back() == '0')
        fraction.pop_back();
    if (whole.empty())
        whole = "0";
    const std::string value = whole + "." + fraction;
    return (m[1].str() == "-" && value != "0." ? "-" : "") + value;
}

static std::string canonical(const std::string& s, char point)
{
    static std::map<std::string, std::string> known; // the expressions are very slow
    if (known.size() > 100000)
        known.clear();
    const auto [at, is_new] = known.insert({ point + s, "" });
    if (is_new)
        at->second = find_canonical(s, point);
    return at->second;
}

static std::set<std::string> readings(const std::string& s, char point)
{
    std::set<std::string> out;
    for (const char p : { '.', ',' }) {
        if (point == p || point == 0 || point == 'm')
            out.insert(canonical(s, p));
    }
    out.erase("");
    return out;
}

std::string plain_number(const std::string& stored)
{
    static const std::regex form("([+-]?)([0-9]*)(?:\\.([0-9]*))?(?:[eE]([+-]?[0-9]+))?");
    std::smatch m;
    if (!std::regex_match(stored, m, form) || (m[2].str() + m[3].str()).empty())
        return "";
    std::string digits = m[2].str() + m[3].str();
    long point = static_cast<long>(m[2].length()) + (m[4].matched ? std::stol(m[4].str()) : 0);
    const size_t zeros = digits.find_first_not_of('0');
    if (zeros == std::string::npos)
        return "0";
    digits = digits.substr(zeros);
    point -= static_cast<long>(zeros);
    if (digits.size() > 15 && point <= 15) {
        const bool up = digits[15] >= '5';
        long long value = std::stoll(digits.substr(0, 15)) + up;
        if (value == 1000000000000000)
            point++;
        digits = std::to_string(value);
    }
    while (digits.back() == '0')
        digits.pop_back();
    std::string out;
    if (point <= 0)
        out = "0." + std::string(static_cast<size_t>(-point), '0') + digits;
    else if (static_cast<size_t>(point) >= digits.size())
        out = digits + std::string(static_cast<size_t>(point) - digits.size(), '0');
    else
        out = digits.substr(0, static_cast<size_t>(point)) + "." + digits.substr(static_cast<size_t>(point));
    return (m[1].str() == "-" ? "-" : "") + out;
}

// 2026-12-24, 2026-12-24 10:30:00 or 10:30:00, or an empty text if it is not a date. `first` is d, m
// or y.
static std::string find_date(std::string s, char first)
{
    s = strip(s);
    static const std::regex whole("([0-9]{1,4})([/.-])([0-9]{1,4})([/.-])([0-9]{1,4})(?:(?:T|,? )(.*))?");
    static const std::regex time("([0-9]+):([0-9]{2})(?::([0-9]{2})(?:[.,]([0-9]+))?)?(.*)");
    std::string date, clock = s;
    std::smatch m;
    if (std::regex_match(s, m, whole)) {
        if (m[2].str() != m[4].str())
            return "";
        std::string y = m[1].str(), mo = m[3].str(), d = m[5].str();
        if (y.size() != 4 && first != 'y') {
            y = m[5].str();
            d = first == 'd' ? m[1].str() : m[3].str();
            mo = first == 'd' ? m[3].str() : m[1].str();
        }
        if ((y.size() != 2 && y.size() != 4) || mo.size() > 2 || d.size() > 2)
            return "";
        int year = std::stoi(y);
        const int month = std::stoi(mo), day = std::stoi(d);
        if (y.size() == 2)
            year += year < 30 ? 2000 : 1900;
        static const int kDays[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        const bool leap = year % 400 == 0 || (year % 4 == 0 && year % 100) || year == 1900;
        if (year < 1900 || month < 1 || month > 12 || day < 1 ||
            day > kDays[month - 1] + (leap && month == 2))
            return "";
        char out[32];
        snprintf(out, sizeof(out), "%04d-%02d-%02d", year, month, day);
        date = out;
        if (!m[6].matched)
            return date;
        clock = strip(m[6].str());
    }
    if (!std::regex_match(clock, m, time) || m[1].length() > (date.empty() ? 6 : 2))
        return "";
    int hour = std::stoi(m[1].str());
    const int minute = std::stoi(m[2].str()), second = m[3].matched ? std::stoi(m[3].str()) : 0;
    const int thousandths = m[4].matched ? std::stoi((m[4].str() + "000").substr(0, 3)) : 0;
    std::string half;
    static const std::regex dots("[ .]|\xC2\xA0|\xE2\x80\xAF");
    for (const char c : std::regex_replace(m[5].str(), dots, ""))
        half += static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    if (half == "am" || half == "pm") {
        if (hour < 1 || hour > 12)
            return "";
        hour = hour % 12 + (half == "pm" ? 12 : 0);
    } else if (!m[5].str().empty() && m[5].str() != "Z") {
        return "";
    }
    if (minute > 59 || second > 59 || (!date.empty() && hour > 23))
        return "";
    if (!date.empty() && !hour && !minute && !second && !thousandths)
        return date;
    char out[32];
    snprintf(out, sizeof(out), thousandths ? "%02d:%02d:%02d.%03d" : "%02d:%02d:%02d", hour, minute, second,
             thousandths);
    return (date.empty() ? "" : date + " ") + out;
}

static std::string as_date(const std::string& s, char first)
{
    static std::map<std::string, std::string> known;
    if (known.size() > 100000)
        known.clear();
    const auto [at, is_new] = known.insert({ first + s, "" });
    if (is_new)
        at->second = find_date(s, first);
    return at->second;
}

struct File {
    std::vector<Row> rows;
    size_t first = 0;
    std::vector<std::string> names;
    std::vector<bool> unnamed;
};

static File load(const Input& input)
{
    File f;
    if (input.is_sheet) {
        f.rows = input.sheet;
        for (Row& row : f.rows) {
            for (Cell& cell : row) {
                if (cell.kind == 'n')
                    cell.text = plain_number(cell.text);
            }
        }
    } else {
        for (const Texts& row : parse(input.text, input.delimiter)) {
            f.rows.push_back({});
            for (const std::string& text : row)
                f.rows.back().push_back({ text });
        }
    }
    size_t widest = 0;
    for (const Row& row : f.rows)
        widest = row.size() > widest ? row.size() : widest;
    f.first = static_cast<size_t>(input.header);
    for (size_t i = 0; i < widest; i++) {
        std::string name;
        if (input.header > 0 && i < f.rows[f.first - 1].size())
            name = strip(f.rows[f.first - 1][i].text);
        f.unnamed.push_back(name.empty());
        f.names.push_back(name.empty() ? "Columna " + std::to_string(i + 1) : name);
    }
    for (Row& row : f.rows)
        row.resize(widest);
    return f;
}

static bool blank(const Row& row)
{
    for (const Cell& cell : row) {
        if (!cell.text.empty())
            return false;
    }
    return true;
}

// '.', ',', 'm' if it has both, 0 if it does not say.
static char column_point(const File& f, size_t column, bool* ambiguous)
{
    char found = 0;
    for (size_t i = f.first; i < f.rows.size(); i++) {
        const std::string& s = f.rows[i][column].text;
        if (f.rows[i][column].kind != 't')
            continue;
        const std::string a = canonical(s, '.'), b = canonical(s, ',');
        if (a == b)
            continue;
        if (!a.empty() && !b.empty()) {
            *ambiguous = true;
            continue;
        }
        const char here = a.empty() ? ',' : '.';
        if (found && found != here)
            return 'm';
        found = here;
    }
    return found;
}

// The orders in which every date of the column can be read. `matters`: some date needs one.
static std::string column_orders(const File& f, size_t column, bool* matters)
{
    std::string left = "dmy";
    for (size_t i = f.first; i < f.rows.size(); i++) {
        if (f.rows[i][column].kind != 't')
            continue;
        std::set<std::string> dates;
        std::string can;
        for (const char order : { 'd', 'm', 'y' }) {
            const std::string date = as_date(f.rows[i][column].text, order);
            dates.insert(date);
            can += date.empty() ? "" : std::string(1, order);
        }
        if (can.empty() || (can == "dmy" && dates.size() == 1))
            continue;
        *matters = true;
        std::string both;
        for (const char order : left)
            both += can.find(order) != std::string::npos ? std::string(1, order) : "";
        left = both;
    }
    return left;
}

// The number or date of a workbook against a text: whether they are the same in every, some or no way
// of reading it. `ways` are the decimal signs, or the orders of the date.
static const char* agree_typed(const Cell& typed, const std::string& text, const std::string& ways)
{
    int yes = 0, no = 0;
    for (const char way : ways) {
        const std::string read = typed.kind == 'd' ? as_date(text, way) : canonical(text, way);
        if (!read.empty())
            ((typed.kind == 'd' ? read : plain_number(read)) == typed.text ? yes : no)++;
    }
    return yes && no ? "some" : yes ? "every" : "no";
}

static bool same_word(const std::string& text, bool value)
{
    std::string s;
    for (const char c : text)
        s += static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    return s == (value ? "TRUE" : "FALSE") || s == (value ? "VERDADERO" : "FALSO");
}

Output compare(const Input& old_file, const Input& new_file, const Options& options)
{
    Output out;
    const File a = load(old_file), b = load(new_file);

    // Columns: same name, and the first one with the first one when it is repeated.
    std::vector<std::pair<size_t, size_t>> pairs;
    std::vector<bool> used(a.names.size());
    for (size_t j = 0; j < b.names.size(); j++) {
        size_t match = a.names.size();
        for (size_t i = 0; i < a.names.size() && match == a.names.size(); i++) {
            if (!used[i] && a.names[i] == b.names[j])
                match = i;
        }
        if (match < a.names.size()) {
            used[match] = true;
            pairs.push_back({ match, j });
            out.common.push_back(b.names[j]);
            continue;
        }
        bool data = !b.unnamed[j];
        for (size_t r = b.first; r < b.rows.size(); r++)
            data = data || !b.rows[r][j].text.empty();
        if (data)
            out.facts.insert("column added " + std::to_string(j + 1));
    }
    for (size_t i = 0; i < a.names.size(); i++) {
        bool data = !a.unnamed[i];
        for (size_t r = a.first; r < a.rows.size(); r++)
            data = data || !a.rows[r][i].text.empty();
        if (!used[i] && data)
            out.facts.insert("column removed " + std::to_string(i + 1));
    }
    if (pairs.empty()) {
        out.no_common = true;
        return out;
    }

    // What is above the header, without empty rows nor empty cells at the end.
    const auto above = [](const File& f) {
        std::vector<Row> rows;
        for (size_t r = 0; r + 1 < f.first; r++) {
            Row row = f.rows[r];
            while (!row.empty() && row.back().text.empty())
                row.pop_back();
            if (!row.empty())
                rows.push_back(row);
        }
        return rows;
    };
    const auto same_above = [&](const std::vector<Row>& x, const std::vector<Row>& y) {
        if (x.size() != y.size())
            return false;
        for (size_t i = 0; i < x.size(); i++) {
            for (size_t j = 0; j < x[i].size() || j < y[i].size(); j++) {
                const Cell u = j < x[i].size() ? x[i][j] : Cell(), v = j < y[i].size() ? y[i][j] : Cell();
                const Cell &typed = u.kind == 't' ? v : u, &other = u.kind == 't' ? u : v;
                bool same = u.text == v.text;
                if (u.kind != v.kind)
                    if (other.kind != 't')
                        same = false;
                    else if (typed.kind == 'b')
                        same = same || same_word(other.text, typed.text == "TRUE");
                    else if (typed.kind == 'd')
                        same = same || std::string(agree_typed(typed, other.text, "dmy")) == "every";
                    else
                        same = (same && readings(other.text, 0).empty()) ||
                               std::string(agree_typed(typed, other.text, ".,")) == "every";
                if (!same)
                    return false;
            }
        }
        return true;
    };
    if (!same_above(above(a), above(b)))
        out.facts.insert("above differs");
    else if (!above(a).empty())
        out.facts.insert("above same");

    // Rows by key.
    std::vector<bool> is_key(pairs.size());
    for (const int k : options.key)
        is_key[static_cast<size_t>(k) % pairs.size()] = true;
    const auto key_of = [&](const Row& row, bool is_old) {
        Texts key;
        for (size_t p = 0; p < pairs.size(); p++) {
            if (!is_key[p])
                continue;
            std::string s = row[is_old ? pairs[p].first : pairs[p].second].text;
            if (options.ignore_spaces)
                s = strip(s);
            while (options.ignore_zeros && s.size() > 1 && s[0] == '0')
                s = s.substr(1);
            key.push_back(s);
        }
        return key;
    };
    std::map<Texts, std::pair<std::vector<size_t>, std::vector<size_t>>> keys;
    for (int is_old = 1; is_old >= 0; is_old--) {
        const File& f = is_old ? a : b;
        for (size_t r = f.first; r < f.rows.size(); r++) {
            const std::string where = (is_old ? " old " : " new ") + std::to_string(r + 1);
            if (blank(f.rows[r])) {
                out.facts.insert("blank" + where);
                continue;
            }
            const Texts key = key_of(f.rows[r], is_old != 0);
            if (key == Texts(key.size())) {
                out.facts.insert("no key" + where);
                continue;
            }
            auto& found = keys[key];
            (is_old ? found.first : found.second).push_back(r);
        }
    }
    std::vector<std::pair<size_t, size_t>> matched;
    for (const auto& [key, rows] : keys) {
        if (rows.first.size() > 1 || rows.second.size() > 1) {
            for (const size_t r : rows.first)
                out.facts.insert("duplicate old " + std::to_string(r + 1));
            for (const size_t r : rows.second)
                out.facts.insert("duplicate new " + std::to_string(r + 1));
            std::string group = "group";
            for (const size_t r : rows.first)
                group += " o" + std::to_string(r + 1);
            for (const size_t r : rows.second)
                group += " n" + std::to_string(r + 1);
            out.facts.insert(group);
        } else if (rows.second.empty()) {
            out.facts.insert("removed " + std::to_string(rows.first[0] + 1));
        } else if (rows.first.empty()) {
            out.facts.insert("added " + std::to_string(rows.second[0] + 1));
        } else {
            matched.push_back({ rows.first[0], rows.second[0] });
        }
    }

    // Cells.
    size_t format_only = 0;
    std::map<std::pair<size_t, size_t>, std::set<size_t>> changes; // by rows
    for (size_t p = 0; p < pairs.size(); p++) {
        if (is_key[p])
            continue;
        bool answer = false, date_answer = false;
        for (const auto& [r, s] : matched) {
            const Cell &u = a.rows[r][pairs[p].first], &v = b.rows[s][pairs[p].second];
            const std::string &x = u.text, &y = v.text;
            if (u.kind != 't' || v.kind != 't') {
                const Cell &typed = u.kind == 't' ? v : u, &other = u.kind == 't' ? u : v;
                if (other.kind != 't' || typed.kind == 'b')
                    continue;
                const bool is_date = typed.kind == 'd';
                if (std::string(agree_typed(typed, other.text, is_date ? "dmy" : ".,")) == "some")
                    (is_date ? date_answer : answer) = true;
                continue;
            }
            const std::set<std::string> i = readings(x, 0), j = readings(y, 0);
            if (x == y || i.empty() || j.empty())
                continue;
            bool same = false, other = false;
            for (const std::string& one : i) {
                for (const std::string& two : j)
                    (one == two ? same : other) = true;
            }
            answer = answer || (same && other);
        }
        bool ambiguous_a = false, ambiguous_b = false;
        char point_a = column_point(a, pairs[p].first, &ambiguous_a);
        char point_b = column_point(b, pairs[p].second, &ambiguous_b);
        if ((!point_a && ambiguous_a) || (!point_b && ambiguous_b)) {
            if (!options.decimal && answer)
                out.ask.insert(b.names[pairs[p].second]);
            point_a = point_a ? point_a : options.decimal;
            point_b = point_b ? point_b : options.decimal;
        }
        std::string orders_a = "dmy", orders_b = "dmy";
        if (date_answer) {
            bool matters_a = false, matters_b = false;
            orders_a = column_orders(a, pairs[p].first, &matters_a);
            orders_b = column_orders(b, pairs[p].second, &matters_b);
            if (!options.date &&
                ((matters_a && orders_a.size() > 1) || (matters_b && orders_b.size() > 1))) {
                out.ask_date.insert(b.names[pairs[p].second]);
                continue;
            }
            if (orders_a.size() > 1)
                orders_a = options.date;
            if (orders_b.size() > 1)
                orders_b = options.date;
        }
        const bool opposite = (point_a == '.' && point_b == ',') || (point_a == ',' && point_b == '.');
        for (const auto& [r, s] : matched) {
            const Cell &cell_a = a.rows[r][pairs[p].first], &cell_b = b.rows[s][pairs[p].second];
            const std::string &x = cell_a.text, &y = cell_b.text;
            if (cell_a.kind != 't' || cell_b.kind != 't') {
                bool same = x == y;
                if (cell_a.kind != cell_b.kind) {
                    const Cell &typed = cell_a.kind == 't' ? cell_b : cell_a;
                    const std::string& text = cell_a.kind == 't' ? x : y;
                    if (x == y && typed.kind != 'n' && (cell_a.kind == 't' || cell_b.kind == 't')) {
                        same = true;
                    } else if (cell_a.kind != 't' && cell_b.kind != 't') {
                        same = false;
                    } else if (typed.kind == 'b') {
                        same = same_word(text, typed.text == "TRUE");
                    } else {
                        const bool is_date = typed.kind == 'd';
                        std::string verdict = agree_typed(typed, text, is_date ? "dmy" : ".,");
                        const char point = cell_a.kind == 't' ? point_a : point_b;
                        if (verdict == "some")
                            verdict = agree_typed(typed, text,
                                                  is_date        ? (cell_a.kind == 't' ? orders_a : orders_b)
                                                  : point == 'm' ? ""
                                                                 : std::string(1, point));
                        same = verdict == "every" ||
                               (!is_date && x == y && readings(text, 0).empty()); // more than 15 digits
                    }
                }
                format_only += same && x != y;
                if (!same)
                    changes[{ r, s }].insert(p);
                continue;
            }
            // Whether they are the same number in every, some or no way of reading them.
            const auto agree = [&](char u, char v) {
                int yes = 0, no = 0;
                for (const std::string& i : readings(x, u)) {
                    for (const std::string& j : readings(y, v))
                        (i == j ? yes : no)++;
                }
                return yes && no ? "some" : yes ? "every" : "no";
            };
            std::string verdict = agree(0, 0);
            if (verdict == "some")
                verdict = point_a == 'm' || point_b == 'm' ? "no" : agree(point_a, point_b);
            bool same = verdict == "every";
            if (x == y)
                same = !opposite || std::string(agree(0, 0)) != "some" || verdict != "no";
            else
                format_only += same;
            if (!same)
                changes[{ r, s }].insert(p);
        }
    }
    for (const auto& [r, s] : matched) {
        const auto found = changes.find({ r, s });
        std::string line = (found == changes.end() ? "equal " : "changed ") + std::to_string(r + 1) +
                           " " + std::to_string(s + 1);
        if (found != changes.end()) {
            for (const size_t p : found->second)
                line += " " + std::to_string(p);
        }
        out.facts.insert(line);
    }
    out.facts.insert("format only " + std::to_string(format_only));
    const auto any = [&](const char* start) {
        const auto at = out.facts.lower_bound(start);
        return at != out.facts.end() && at->compare(0, strlen(start), start) == 0;
    };
    out.outcome = any("added") || any("removed") || any("changed") || any("column ") ? "different"
                  : any("duplicate") || any("no key") || any("above differs") || old_file.incomplete ||
                          new_file.incomplete
                      ? "incomplete"
                      : "equal";
    if (!out.ask.empty() || !out.ask_date.empty())
        out.facts.clear();
    return out;
}

} // namespace naive
