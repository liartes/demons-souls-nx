#pragma once
// Written for Demon's Souls. A mod profile in me3's format (docs/143 section 2c, docs/184 stage 8): the TOML file
// that me3, the mod loader of the later PC games of this series, launches with, and that mod managers write. For
// this port, the mods folder's soulbrandt.me3 (or DES_MODS_PROFILE) says which mods are on and in which order, in
// place of load_order.txt:
//
//   profileVersion = "v1"
//   [[supports]]
//   game = "demonssouls"
//   [[packages]]
//   id = "armour"
//   path = 'Armour'      # relative to the profile's folder, or absolute
//   [[packages]]
//   path = 'D:/Mods/Textures'
//   load_after = [{ id = "armour", optional = true }]
//   [[natives]]
//   path = 'natives/plugin.dll'
//
// As in me3 (crates/mod-protocol: profile.rs compile(), dependency.rs sort_dependencies()):
// - a package's path is made absolute from the profile's folder, and a package whose path doesn't exist is dropped
//   before anything else (so a package that must load after it can't be placed: the profile isn't used);
// - an unnamed package's id is its absolute path; a later package with the same id takes the first one's place;
// - the order is me3's sort, ported line by line below, Rust's binary heap included (its leftover runs come out in
//   the heap's own array order);
// - where two packages have the same file, the one that loads later gives it (me3 maps each file to the last
//   package that has it). The port's order is the other way round (the first mod gives a file), so the packages
//   come out reversed: the last to load first.
// `enabled = false` keeps a package off (it is still sorted, as in me3). `[[package]]` and `[[native]]` are read as
// `[[packages]]` and `[[natives]]`, and a package's `source` as its `path`, as me3's aliases do. Natives are the
// port's plugins: each loads once the player allows that exact file (mods.cpp's apply, des_plugins.cpp). Keys me3 has
// for its own games (savefile, start_online, debug_properties, ...) are noted and not used.
//
// Read with a small TOML reader: comments, bare, quoted and dotted keys, basic and literal strings, booleans,
// integers, arrays (over several lines too), inline tables, [table], [a.b] and [[array.of.tables]] headers (me3's
// own TOML writer puts a package's load_after as [[packages.load_after]]). Not: multi-line strings, floats, dates.
// The text must be UTF-8. Nothing here throws: a profile that can't be used says why in `problem`.
// Header-only, so every target that builds mods.cpp has it.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace ui::mods_profile {

inline constexpr const char* kFile = "soulbrandt.me3";

struct Package {
    std::string id;           // its id, or its absolute path when it has none (me3's)
    bool named = false;       // the profile gave the id
    std::filesystem::path path;
    bool enabled = true;
};
struct Native {
    std::filesystem::path path;
    bool enabled = true;
};
struct Profile {
    std::filesystem::path file;
    std::vector<Package> packages;   // the first one gives a file the others also have (me3's last to load)
    std::vector<Package> missing;    // packages whose path isn't there, passed over (as me3 does)
    std::vector<Native> natives;
    std::vector<std::string> notes;  // what the profile has that isn't used here, for the log
    std::string problem;             // why it can't be used ("" when it can)
};

namespace detail {

struct Value {
    enum Kind { None, String, Bool, Int, Array, Table } kind = None;
    std::string s;
    bool b = false;
    long long i = 0;
    std::vector<Value> items;   // an array's
    std::vector<Value> keys;    // a table's, each with its name
    std::string name;           // (a table's key: its name)
    bool tables = false;        // an array made by [[...]] headers (only those can take another)
    bool defined = false;       // a table given by its own [header] or written inline (can't be given again)
    const Value* get(const std::string& k) const {
        for (const Value& v : keys)
            if (v.name == k) return &v;
        return nullptr;
    }
    Value* get(const std::string& k) {
        for (Value& v : keys)
            if (v.name == k) return &v;
        return nullptr;
    }
    Value* add(const std::string& k, Value v) {
        v.name = k;
        keys.push_back(std::move(v));
        return &keys.back();
    }
};

// Whether `t` is UTF-8 (TOML's encoding), with no overlong forms, surrogates or code points past 0x10FFFF.
inline bool is_utf8(const std::string& t) {
    for (std::size_t i = 0; i < t.size();) {
        const unsigned char c = static_cast<unsigned char>(t[i]);
        std::size_t n = 0;
        unsigned long cp = 0;
        if (c < 0x80) {
            ++i;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            n = 1, cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            n = 2, cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            n = 3, cp = c & 0x07;
        } else {
            return false;
        }
        if (i + n >= t.size()) return false;   // (cut short)
        for (std::size_t k = 1; k <= n; ++k) {
            const unsigned char d = static_cast<unsigned char>(t[i + k]);
            if ((d & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (d & 0x3F);
        }
        if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000) || cp > 0x10FFFF ||
            (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += n + 1;
    }
    return true;
}

class Reader {
public:
    explicit Reader(const std::string& text) : t_(text) {}

    // The document: a table of the top-level keys, [table]s and [[array of tables]].
    bool document(Value& root, std::string& why) {
        root = Value{};
        root.kind = Value::Table;
        std::vector<std::string> at;   // the table the lines below a header go into, as a path from the root
        while (skip_space(true), at_ < t_.size()) {
            if (t_[at_] == '[') {
                const bool many = at_ + 1 < t_.size() && t_[at_ + 1] == '[';
                at_ += many ? 2 : 1;
                std::vector<std::string> name;
                if (!key(name)) return fail(why, "a table's name");
                skip_space(false);
                if (t_.compare(at_, many ? 2 : 1, many ? "]]" : "]") != 0) return fail(why, "a ']'");
                at_ += many ? 2 : 1;
                if (!header(root, name, many, why)) return false;
                at = std::move(name);
                if (!line_end()) return fail(why, "the end of the line");
                continue;
            }
            std::vector<std::string> k;
            if (!key(k)) return fail(why, "a key");
            skip_space(false);
            if (at_ >= t_.size() || t_[at_] != '=') return fail(why, "'=' after " + join(k));
            ++at_;
            Value v;
            if (!value(v, why, 0)) return false;
            Value* table = current(root, at);
            if (!table || !put(*table, k, std::move(v), why)) return false;
            if (!line_end()) return fail(why, "the end of the line");
        }
        return true;
    }

private:
    static constexpr int kMaxDepth = 64;
    const std::string& t_;
    std::size_t at_ = 0;

    static std::string join(const std::vector<std::string>& k) {
        std::string s;
        for (const std::string& p : k) s += (s.empty() ? "" : ".") + p;
        return s;
    }
    bool fail(std::string& why, const std::string& wanted) {
        std::size_t line = 1;
        for (std::size_t i = 0; i < at_ && i < t_.size(); ++i) line += t_[i] == '\n';
        why = "line " + std::to_string(line) + ": " + wanted + " was expected";
        return false;
    }
    bool wrong(std::string& why, const std::string& what) {
        std::size_t line = 1;
        for (std::size_t i = 0; i < at_ && i < t_.size(); ++i) line += t_[i] == '\n';
        why = "line " + std::to_string(line) + ": " + what;
        return false;
    }
    // The table a path from the root names, through the last table of an array of tables.
    static Value* current(Value& root, const std::vector<std::string>& path) {
        Value* v = &root;
        for (const std::string& p : path) {
            v = v->get(p);
            if (!v) return nullptr;
            if (v->kind == Value::Array) {
                if (v->items.empty() || v->items.back().kind != Value::Table) return nullptr;
                v = &v->items.back();
            } else if (v->kind != Value::Table) {
                return nullptr;
            }
        }
        return v;
    }
    // A [a.b.c] or [[a.b.c]] header: the tables on the way made when missing.
    bool header(Value& root, const std::vector<std::string>& name, bool many, std::string& why) {
        Value* v = &root;
        for (std::size_t n = 0; n + 1 < name.size(); ++n) {
            Value* next = v->get(name[n]);
            if (!next) {
                Value t;
                t.kind = Value::Table;
                next = v->add(name[n], std::move(t));
            }
            if (next->kind == Value::Array && next->tables && !next->items.empty()) {
                next = &next->items.back();
            } else if (next->kind != Value::Table) {
                return wrong(why, join(name) + ": " + name[n] + " isn't a table");
            }
            v = next;
        }
        Value* slot = v->get(name.back());
        if (many) {
            if (!slot) {
                Value a;
                a.kind = Value::Array;
                a.tables = true;
                slot = v->add(name.back(), std::move(a));
            }
            if (slot->kind != Value::Array || !slot->tables)
                return wrong(why, "[[" + join(name) + "]] after another kind of " + join(name));
            Value t;
            t.kind = Value::Table;
            t.defined = true;
            slot->items.push_back(std::move(t));
            return true;
        }
        if (!slot) {
            Value t;
            t.kind = Value::Table;
            slot = v->add(name.back(), std::move(t));
        }
        if (slot->kind != Value::Table) return wrong(why, "[" + join(name) + "] after another kind of " + join(name));
        if (slot->defined) return wrong(why, "[" + join(name) + "] given twice");
        slot->defined = true;
        return true;
    }
    // key = value into a table; a dotted key's tables made on the way.
    bool put(Value& table, const std::vector<std::string>& k, Value v, std::string& why) {
        Value* t = &table;
        for (std::size_t n = 0; n + 1 < k.size(); ++n) {
            Value* next = t->get(k[n]);
            if (!next) {
                Value x;
                x.kind = Value::Table;
                next = t->add(k[n], std::move(x));
            }
            if (next->kind != Value::Table || next->defined) return wrong(why, join(k) + ": " + k[n] + " is given twice");
            t = next;
        }
        if (t->get(k.back())) return wrong(why, join(k) + " is given twice");
        if (v.kind == Value::Table) v.defined = true;   // (an inline table is whole)
        t->add(k.back(), std::move(v));
        return true;
    }
    // Spaces, and with `lines` new lines and comments too.
    void skip_space(bool lines) {
        while (at_ < t_.size()) {
            const char c = t_[at_];
            if (c == ' ' || c == '\t' || (lines && (c == '\n' || c == '\r'))) {
                ++at_;
            } else if (c == '#' && lines) {
                while (at_ < t_.size() && t_[at_] != '\n') ++at_;
            } else {
                break;
            }
        }
    }
    bool line_end() {
        skip_space(false);
        if (at_ < t_.size() && t_[at_] == '#')
            while (at_ < t_.size() && t_[at_] != '\n') ++at_;
        if (at_ < t_.size() && t_[at_] == '\r') ++at_;
        if (at_ >= t_.size()) return true;
        if (t_[at_] != '\n') return false;
        ++at_;
        return true;
    }
    // A key: bare or quoted parts, with '.' between them.
    bool key(std::vector<std::string>& out) {
        out.clear();
        for (;;) {
            skip_space(false);
            std::string part;
            if (at_ < t_.size() && (t_[at_] == '"' || t_[at_] == '\'')) {
                Value v;
                std::string why;
                if (!string(v, why)) return false;
                part = v.s;
            } else {
                const std::size_t from = at_;
                while (at_ < t_.size() && (std::isalnum(static_cast<unsigned char>(t_[at_])) || t_[at_] == '_' ||
                                           t_[at_] == '-'))
                    ++at_;
                part = t_.substr(from, at_ - from);
                if (part.empty()) return false;
            }
            out.push_back(std::move(part));
            skip_space(false);
            if (at_ < t_.size() && t_[at_] == '.') {
                ++at_;
                continue;
            }
            return true;
        }
    }
    static void utf8(std::string& out, unsigned long cp) {
        if (cp < 0x80) {
            out.push_back(char(cp));
        } else if (cp < 0x800) {
            out.push_back(char(0xC0 | (cp >> 6)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(char(0xE0 | (cp >> 12)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(char(0xF0 | (cp >> 18)));
            out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        }
    }
    bool string(Value& v, std::string& why) {
        const char q = t_[at_];
        if (t_.compare(at_, 3, std::string(3, q)) == 0) return fail(why, "a one-line string (not \"\"\" or ''')");
        ++at_;
        v.kind = Value::String;
        while (at_ < t_.size() && t_[at_] != q && t_[at_] != '\n') {
            char c = t_[at_++];
            if (c == '\\' && q == '"' && at_ < t_.size()) {
                c = t_[at_++];
                switch (c) {
                case 'n': v.s.push_back('\n'); continue;
                case 't': v.s.push_back('\t'); continue;
                case 'r': v.s.push_back('\r'); continue;
                case 'b': v.s.push_back('\b'); continue;
                case 'f': v.s.push_back('\f'); continue;
                case '"': case '\\': v.s.push_back(c); continue;
                case 'u': case 'U': {
                    const std::size_t n = c == 'u' ? 4 : 8;
                    unsigned long cp = 0;
                    for (std::size_t k = 0; k < n; ++k, ++at_) {
                        if (at_ >= t_.size() || !std::isxdigit(static_cast<unsigned char>(t_[at_])))
                            return fail(why, std::to_string(n) + " hex digits after \\" + std::string(1, c));
                        const char h = t_[at_];
                        cp = cp * 16 + unsigned(h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
                    }
                    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                        return fail(why, "a Unicode character (not a surrogate, at most 10FFFF)");
                    utf8(v.s, cp);
                    continue;
                }
                default: return fail(why, "a known escape after '\\'");
                }
            }
            v.s.push_back(c);
        }
        if (at_ >= t_.size() || t_[at_] != q) return fail(why, "the string's closing quote");
        ++at_;
        return true;
    }
    // Where a bare value (a number, true, false) may end.
    bool ends_here() const {
        if (at_ >= t_.size()) return true;
        const char c = t_[at_];
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',' || c == ']' || c == '}' || c == '#';
    }
    bool value(Value& v, std::string& why, int depth) {
        if (depth > kMaxDepth) return wrong(why, "arrays and tables nested more than 64 deep");
        skip_space(false);
        if (at_ >= t_.size()) return fail(why, "a value");
        const char c = t_[at_];
        if (c == '"' || c == '\'') return string(v, why);
        if (c == '[') {
            ++at_;
            v.kind = Value::Array;
            for (;;) {
                skip_space(true);
                if (at_ < t_.size() && t_[at_] == ']') {
                    ++at_;
                    return true;
                }
                Value item;
                if (!value(item, why, depth + 1)) return false;
                if (item.kind == Value::Table) item.defined = true;
                v.items.push_back(std::move(item));
                skip_space(true);
                if (at_ < t_.size() && t_[at_] == ',') {
                    ++at_;
                    continue;
                }
                if (at_ < t_.size() && t_[at_] == ']') {
                    ++at_;
                    return true;
                }
                return fail(why, "',' or ']' in an array");
            }
        }
        if (c == '{') {
            ++at_;
            v.kind = Value::Table;
            skip_space(false);
            if (at_ < t_.size() && t_[at_] == '}') {
                ++at_;
                return true;
            }
            for (;;) {
                std::vector<std::string> k;
                if (!key(k)) return fail(why, "a key in an inline table");
                skip_space(false);
                if (at_ >= t_.size() || t_[at_] != '=') return fail(why, "'=' in an inline table");
                ++at_;
                Value item;
                if (!value(item, why, depth + 1)) return false;
                if (!put(v, k, std::move(item), why)) return false;
                skip_space(false);
                if (at_ < t_.size() && t_[at_] == ',') {
                    ++at_;
                    continue;
                }
                if (at_ < t_.size() && t_[at_] == '}') {
                    ++at_;
                    return true;
                }
                return fail(why, "',' or '}' in an inline table");
            }
        }
        if (t_.compare(at_, 4, "true") == 0) {
            at_ += 4;
            v.kind = Value::Bool;
            v.b = true;
            return ends_here() || fail(why, "a value");
        }
        if (t_.compare(at_, 5, "false") == 0) {
            at_ += 5;
            v.kind = Value::Bool;
            return ends_here() || fail(why, "a value");
        }
        // An integer: an optional sign, then digits with single '_' between them.
        std::string digits;
        if (t_[at_] == '+' || t_[at_] == '-') digits.push_back(t_[at_++]);
        bool last_digit = false;
        while (at_ < t_.size()) {
            const char d = t_[at_];
            if (std::isdigit(static_cast<unsigned char>(d))) {
                digits.push_back(d);
                last_digit = true;
            } else if (d == '_' && last_digit && at_ + 1 < t_.size() &&
                       std::isdigit(static_cast<unsigned char>(t_[at_ + 1]))) {
                last_digit = false;
            } else {
                break;
            }
            ++at_;
        }
        if (!last_digit || !ends_here()) return fail(why, "a value (a string, true, false, an integer, [...] or {...})");
        v.kind = Value::Int;
        v.i = std::strtoll(digits.c_str(), nullptr, 10);
        return true;
    }
};

inline std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

inline std::filesystem::path from_utf8(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

inline std::string to_utf8(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// A load_after or load_before list: me3's { id = "x", optional = true } tables (or plain names).
struct Dep {
    std::string id;
    bool optional = false;
};
inline std::vector<Dep> deps(const Value* v) {
    std::vector<Dep> out;
    if (!v || v->kind != Value::Array) return out;
    for (const Value& item : v->items) {
        if (item.kind == Value::String) {
            out.push_back({item.s, false});
        } else if (item.kind == Value::Table) {
            const Value* id = item.get("id");
            const Value* opt = item.get("optional");
            if (id && id->kind == Value::String) out.push_back({id->s, opt && opt->kind == Value::Bool && opt->b});
        }
    }
    return out;
}

struct Item {
    Package pkg;
    std::vector<Dep> after, before;
    std::size_t index = 0;   // its place among the packages there (me3's enumerate index)
};

// A dependency run (me3's DependencyRun) and Rust's BinaryHeap over them, so the runs left at the end come out in
// the same order as me3's `all_runs.into_iter()`: the heap's array order. Rust's Ord for a run is reversed on
// max_index (a min-heap); `le(a, b)` is Rust's `a <= b`.
struct Run {
    std::size_t max_index = 0;
    std::vector<std::size_t> items;   // into the Item list
};
struct RunHeap {
    std::vector<Run> d;
    static bool le(const Run& a, const Run& b) { return a.max_index >= b.max_index; }
    void sift_up(std::size_t start, std::size_t pos) {
        Run e = std::move(d[pos]);
        while (pos > start) {
            const std::size_t parent = (pos - 1) / 2;
            if (le(e, d[parent])) break;
            d[pos] = std::move(d[parent]);
            pos = parent;
        }
        d[pos] = std::move(e);
    }
    void push(Run r) {
        d.push_back(std::move(r));
        sift_up(0, d.size() - 1);
    }
    void sift_down_to_bottom() {
        const std::size_t end = d.size();
        Run e = std::move(d[0]);
        std::size_t pos = 0, child = 1;
        while (end >= 2 && child <= end - 2) {
            child += le(d[child], d[child + 1]) ? 1 : 0;
            d[pos] = std::move(d[child]);
            pos = child;
            child = 2 * pos + 1;
        }
        if (child == end - 1) {
            d[pos] = std::move(d[child]);
            pos = child;
        }
        d[pos] = std::move(e);
        sift_up(0, pos);
    }
    Run pop() {
        Run last = std::move(d.back());
        d.pop_back();
        if (!d.empty()) {
            std::swap(last, d[0]);
            sift_down_to_bottom();
        }
        return last;
    }
};

// me3's sort_dependencies, on the packages that are there. Returns false with `why` for a missing required
// dependency or a cycle.
inline bool me3_sort(const std::vector<Item>& items, std::vector<std::size_t>& order, std::string& why) {
    // `all`: an IndexMap from id to (item, index); a repeated id keeps the first one's place and takes the later
    // item (Rust's IndexMap collect).
    struct Slot {
        std::string id;
        std::size_t item;
        bool present = true;
    };
    std::vector<Slot> all;
    for (std::size_t i = 0; i < items.size(); ++i) {
        auto it = std::find_if(all.begin(), all.end(), [&](const Slot& s) { return s.id == items[i].pkg.id; });
        if (it == all.end()) all.push_back({items[i].pkg.id, i});
        else it->item = i;
    }
    auto in_all = [&](const std::string& id) {
        return std::find_if(all.begin(), all.end(), [&](const Slot& s) { return s.present && s.id == id; });
    };
    // The sorter: an IndexMap of nodes in the order add_dependency first saw them.
    struct Node {
        std::string id;
        std::size_t num_prec = 0;
        std::vector<std::string> succ;
    };
    std::vector<Node> sorter;
    auto node = [&](const std::string& id) -> Node* {
        for (Node& n : sorter)
            if (n.id == id) return &n;
        return nullptr;
    };
    auto add_dependency = [&](const std::string& prec, const std::string& succ) {
        if (Node* p = node(prec)) {
            if (std::find(p->succ.begin(), p->succ.end(), succ) != p->succ.end()) return;   // (already there)
            p->succ.push_back(succ);
        } else {
            sorter.push_back({prec, 0, {succ}});
        }
        if (Node* s = node(succ)) ++s->num_prec;
        else sorter.push_back({succ, 1, {}});
    };
    for (const Slot& s : all) {
        const Item& it = items[s.item];
        auto link = [&](const Dep& d, bool before) {
            if (in_all(d.id) == all.end()) {
                if (!d.optional) {
                    why = "package " + it.pkg.id + " must load " + (before ? "before " : "after ") + d.id +
                          ", which isn't in the profile or whose folder isn't there";
                    return false;
                }
                return true;
            }
            if (before) add_dependency(s.id, d.id);
            else add_dependency(d.id, s.id);
            return true;
        };
        for (const Dep& d : it.after)
            if (!link(d, false)) return false;
        for (const Dep& d : it.before)
            if (!link(d, true)) return false;
    }
    RunHeap runs;
    Run current;
    bool have_max = false;
    std::size_t max_index = 0;
    for (;;) {
        auto n = std::find_if(sorter.begin(), sorter.end(), [](const Node& x) { return x.num_prec == 0; });
        if (n == sorter.end()) break;
        const Node popped = *n;
        sorter.erase(n);   // (shift_remove: the others keep their order)
        for (const std::string& s : popped.succ)
            if (Node* y = node(s)) --y->num_prec;
        const auto slot = in_all(popped.id);
        slot->present = false;
        const Item& it = items[slot->item];
        if (!have_max && it.after.empty() && it.before.empty()) {
            have_max = true;
            max_index = it.index;
        }
        current.items.push_back(slot->item);
        if (popped.succ.empty()) {
            current.max_index = have_max ? max_index : it.index;
            have_max = false;
            runs.push(std::move(current));
            current = Run{};
        }
    }
    if (!sorter.empty()) {
        why = "its load_after and load_before go round in a circle";
        return false;
    }
    order.clear();
    for (const Slot& s : all) {
        if (!s.present) continue;
        if (!runs.d.empty() && runs.d[0].max_index < items[s.item].index) {
            const Run r = runs.pop();
            order.insert(order.end(), r.items.begin(), r.items.end());
        }
        order.push_back(s.item);
    }
    for (const Run& r : runs.d) order.insert(order.end(), r.items.begin(), r.items.end());
    return true;
}

}  // namespace detail

// The profile's text, read: `base` is the folder its relative paths start from (the profile's own).
inline Profile parse(const std::string& text, const std::filesystem::path& base) {
    using detail::Value;
    Profile p;
    if (!detail::is_utf8(text)) {
        p.problem = "it isn't UTF-8 text (save it as UTF-8)";
        return p;
    }
    Value root;
    std::string why;
    if (!detail::Reader(text).document(root, why)) {
        p.problem = "it can't be read (" + why + ")";
        return p;
    }
    const Value* version = root.get("profileVersion");
    if (!version || version->kind != Value::String || version->s != "v1") {
        p.problem = "its profileVersion isn't \"v1\"";
        return p;
    }
    // [[supports]]: none, or Demon's Souls among them.
    if (const Value* sup = root.get("supports")) {
        if (sup->kind != Value::Array) {
            p.problem = "its supports isn't a list of [[supports]]";
            return p;
        }
        std::string games;
        bool ours = sup->items.empty();
        for (const Value& s : sup->items) {
            const Value* g = s.kind == Value::Table ? s.get("game") : nullptr;
            if (!g || g->kind != Value::String) continue;
            const std::string name = detail::lower(g->s);
            ours = ours || name == "demonssouls" || name == "des" || name == "demons-souls" || name == "demonsouls";
            games += (games.empty() ? "" : ", ") + g->s;
        }
        if (!ours) {
            p.problem = "it is for other games (" + (games.empty() ? std::string("none named") : games) + ")";
            return p;
        }
    }
    // me3's names and their aliases.
    auto list = [&](const char* name, const char* alias, const Value*& out) {
        const Value* a = root.get(name);
        const Value* b = root.get(alias);
        if (a && b) {
            p.problem = std::string("it has both ") + name + " and " + alias;
            return false;
        }
        out = a ? a : b;
        if (out && (out->kind != Value::Array || std::any_of(out->items.begin(), out->items.end(), [](const Value& v) {
                        return v.kind != Value::Table;
                    }))) {
            p.problem = std::string("its ") + name + " isn't a list of [[" + name + "]]";
            return false;
        }
        return true;
    };
    const Value* pk = nullptr;
    const Value* nv = nullptr;
    if (!list("packages", "package", pk) || !list("natives", "native", nv)) return p;
    for (const Value& v : root.keys)
        if (v.name != "profileVersion" && v.name != "supports" && v.name != "packages" && v.name != "package" &&
            v.name != "natives" && v.name != "native")
            p.notes.push_back(v.name + " (a key for me3's games)");

    // [[packages]]: made absolute; those whose path isn't there dropped first (me3's compile()).
    std::vector<detail::Item> items;
    if (pk)
        for (const Value& t : pk->items) {
            const Value* path = t.get("path");
            if (!path) path = t.get("source");   // (me3's alias)
            if (!path || path->kind != Value::String || path->s.empty()) {
                p.problem = "a package has no path";
                return p;
            }
            detail::Item it;
            const std::filesystem::path given = detail::from_utf8(path->s);
            it.pkg.path = given.is_absolute() ? given : base / given;
            if (const Value* id = t.get("id"); id && id->kind == Value::String) {
                it.pkg.id = id->s;
                it.pkg.named = true;
            } else {
                it.pkg.id = detail::to_utf8(it.pkg.path);   // (me3 names an unnamed package by its path)
            }
            if (const Value* en = t.get("enabled"); en && en->kind == Value::Bool) it.pkg.enabled = en->b;
            it.after = detail::deps(t.get("load_after"));
            it.before = detail::deps(t.get("load_before"));
            std::error_code ec;
            if (!std::filesystem::exists(it.pkg.path, ec)) {
                p.missing.push_back(it.pkg);
                continue;
            }
            it.index = items.size();
            items.push_back(std::move(it));
        }
    std::vector<std::size_t> order;
    if (!detail::me3_sort(items, order, why)) {
        p.problem = why;
        return p;
    }
    // The port's order: the last to load first, since it gives the files the others also have.
    for (auto it = order.rbegin(); it != order.rend(); ++it) p.packages.push_back(items[*it].pkg);

    if (nv)
        for (const Value& t : nv->items) {
            const Value* path = t.get("path");
            if (!path || path->kind != Value::String) continue;
            Native x;
            const std::filesystem::path given = detail::from_utf8(path->s);
            x.path = given.is_absolute() ? given : base / given;
            if (const Value* en = t.get("enabled"); en && en->kind == Value::Bool) x.enabled = en->b;
            p.natives.push_back(std::move(x));
        }
    return p;
}

// DES_MODS_PROFILE, when it is set: the file it names (which may not be there).
inline std::filesystem::path given_file() {
    const char* given = std::getenv("DES_MODS_PROFILE");
    if (!given || !*given) return {};
    try {
        return detail::from_utf8(given);
    } catch (const std::exception&) {   // (not UTF-8: no such file)
        return std::filesystem::path("?");
    }
}

// The profile in use for a mods folder: DES_MODS_PROFILE when that file is there, else the folder's soulbrandt.me3;
// empty when there is none.
inline std::filesystem::path file_for(const std::filesystem::path& modsFolder) {
    std::error_code ec;
    if (const std::filesystem::path p = given_file(); !p.empty() && std::filesystem::is_regular_file(p, ec)) return p;
    if (modsFolder.empty()) return {};
    const std::filesystem::path p = modsFolder / kFile;
    return std::filesystem::is_regular_file(p, ec) ? p : std::filesystem::path();
}

inline Profile read(const std::filesystem::path& file) {
    Profile p;
    try {
        std::ifstream f(file, std::ios::binary);
        if (!f) {
            p.file = file;
            p.problem = "it can't be opened";
            return p;
        }
        std::stringstream ss;
        ss << f.rdbuf();
        std::string text = ss.str();
        if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);   // (a byte order mark)
        p = parse(text, file.parent_path());
    } catch (const std::exception& e) {   // (a path the system can't take, ...)
        p = Profile{};
        p.problem = std::string("it can't be used (") + e.what() + ")";
    }
    p.file = file;
    return p;
}

}  // namespace ui::mods_profile
