// Mods that change the program's code (program_mods.hpp, docs/184 stage 5b): the engine's answer read, and this start's
// result kept for the screens. No process runs here (program_mods_run.cpp), so the mods tests can take this file.
#include "program_mods.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <system_error>

namespace ui::program_mods {

namespace {

std::mutex sLock;
Result sLast;

namespace fs = std::filesystem;

// A symlink, or on Windows a junction: it is removed itself, and nothing is read through it.
bool is_link(const fs::file_status& st) {
    if (st.type() == fs::file_type::symlink) return true;
#ifdef _MSVC_STL_VERSION
    if (st.type() == fs::file_type::junction) return true;
#endif
    return false;
}

std::uintmax_t tree_bytes(const fs::path& dir) {
    std::uintmax_t total = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code e;
        const fs::file_status st = it->symlink_status(e);
        if (e || is_link(st)) continue;
        if (st.type() == fs::file_type::directory) {
            total += tree_bytes(it->path());
        } else if (st.type() == fs::file_type::regular) {
            const std::uintmax_t n = it->file_size(e);
            if (!e) total += n;
        }
    }
    return total;
}

// `path` and what is in it; a link goes alone. Stops at the first failure and says why in `err`.
bool remove_tree(const fs::path& path, std::string& err) {
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(path, ec);
    if (ec) {
        err = ec.message();
        return false;
    }
    if (!is_link(st) && st.type() == fs::file_type::directory) {
        std::vector<fs::path> children;   // (listed first: nothing goes while the folder is read)
        for (fs::directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec)) children.push_back(it->path());
        if (ec) {
            err = ec.message();
            return false;
        }
        for (const fs::path& c : children)
            if (!remove_tree(c, err)) return false;
    }
    if (!fs::remove(path, ec) && ec) {
        err = ec.message();
        return false;
    }
    return true;
}

std::filesystem::path path_from(const std::string& s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

// A patch file as it is compared: '/' for '\', and on Windows no difference of case
std::string normal(std::string s) {
    for (char& c : s) {
        if (c == '\\') c = '/';
#ifdef _WIN32
        else c = char(std::tolower(static_cast<unsigned char>(c)));
#endif
    }
    return s;
}

std::vector<std::string> split_tabs(const std::string& s) {
    std::vector<std::string> parts;
    size_t from = 0;
    for (;;) {
        const size_t tab = s.find('\t', from);
        if (tab == std::string::npos) {
            parts.push_back(s.substr(from));
            return parts;
        }
        parts.push_back(s.substr(from, tab - from));
        from = tab + 1;
    }
}

}  // namespace

Result parse(const std::string& text) {
    Result r;
    size_t from = 0;
    while (from <= text.size()) {
        size_t end = text.find('\n', from);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(from, end - from);
        from = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos || line[0] == '#') continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "error") {
            r.ran = true;
            r.error = value.empty() ? "the check failed" : value;
        } else if (key == "code") {
            r.ran = true;
            r.code = std::atoi(value.c_str());
        } else if (key == "set") {
            r.set = value;
        } else if (key == "id") {
            r.id = value;
        } else if (key == "built") {
            r.built = value == "1";
        } else if (key == "module") {
            r.module = path_from(value);
        } else if (key == "list") {
            r.list = path_from(value);
        } else if (key == "minutes") {
            r.low = std::atoi(value.c_str());
            const size_t space = value.find(' ');
            r.high = space == std::string::npos ? r.low : std::atoi(value.c_str() + space + 1);
        } else if (key == "patch") {
            const std::vector<std::string> p = split_tabs(value);
            r.patches.emplace_back(p[0], p.size() > 1 ? p[1] : std::string());
        } else if (key == "refused") {
            const std::vector<std::string> p = split_tabs(value);
            r.refused.push_back({p[0], p.size() > 1 ? p[1] : std::string(), p.size() > 2 ? p[2] : std::string()});
        }
    }
    return r;
}

const Result& last() {
    std::lock_guard<std::mutex> lock(sLock);
    return sLast;   // (written once at start, before anything reads it from another thread)
}

void remember(const Result& result) {
    std::lock_guard<std::mutex> lock(sLock);
    sLast = result;
}

bool changes_program(const std::string& patchFile) {
    const Result& r = last();
    if (r.patches.empty() || patchFile.empty()) return false;
    const std::string want = normal(patchFile);
    return std::any_of(r.patches.begin(), r.patches.end(),
                       [&](const std::pair<std::string, std::string>& p) { return normal(p.first) == want; });
}

bool is_set_name(const std::string& name) {
    if (name.size() != 16) return false;
    return std::all_of(name.begin(), name.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::vector<OldSet> old_sets(const fs::path& data, const std::string& inUse) {
    std::vector<OldSet> out;
    if (data.empty()) return out;
    std::error_code ec;
    for (fs::directory_iterator it(data / "program_mods", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (!is_set_name(name) || name == inUse) continue;
        std::error_code e;
        const fs::file_status st = it->symlink_status(e);
        if (e || !(is_link(st) || st.type() == fs::file_type::directory)) continue;   // (a file of that name: not a set)
        out.push_back({name, is_link(st) ? 0 : tree_bytes(it->path())});
    }
    std::sort(out.begin(), out.end(), [](const OldSet& a, const OldSet& b) { return a.name < b.name; });
    return out;
}

Deleted delete_old_sets(const fs::path& data, const std::string& inUse) {
    Deleted out;
    for (const OldSet& s : old_sets(data, inUse)) {
        std::string err;
        if (remove_tree(data / "program_mods" / s.name, err)) {
            out.removed.push_back(s.name);
            out.bytes += s.bytes;
        } else {
            out.errors.push_back(s.name + ": " + err);
        }
    }
    return out;
}

std::string size_text(std::uintmax_t bytes) {
    char buf[32];
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    if (mb >= 1024.0) std::snprintf(buf, sizeof buf, "%.1f GB", mb / 1024.0);
    else if (mb >= 1.0) std::snprintf(buf, sizeof buf, "%.0f MB", mb);
    else std::snprintf(buf, sizeof buf, "%llu KB", static_cast<unsigned long long>((bytes + 1023) / 1024));
    return buf;
}

std::string minutes_text(int low, int high) {
    if (low <= 0 && high <= 0) return "a few minutes";
    if (high <= low) return "about " + std::to_string(low) + (low == 1 ? " minute" : " minutes");
    return "about " + std::to_string(low) + " to " + std::to_string(high) + " minutes";
}

}  // namespace ui::program_mods
