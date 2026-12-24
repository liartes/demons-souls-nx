// Mods that change the program's code (program_mods.hpp, docs/184 stage 5b): the check, run through the setup engine's
// Python and script, and what the build is asked.
#include "program_mods.hpp"

#include "child_process.hpp"
#include "path_utf8.hpp"
#include "setup_engine.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <system_error>

namespace ui::program_mods {

namespace {

// The check answers in a second or two (it reads the patches and the set's folder, nothing more)
constexpr std::chrono::seconds kCheckLimit{120};

std::string utf8(const std::filesystem::path& p) {
    return path_utf8(p);  // (never throws: path_utf8.hpp)
}

std::filesystem::path list_file(const std::filesystem::path& data) {
    return data / "setup" / "program_mods.txt";
}

void log_result(const Result& r, size_t files) {
    std::fprintf(stderr, "[mods] program changes: checked %zu patch file(s)\n", files);
    if (!r.error.empty()) {
        std::fprintf(stderr, "[mods]   the check failed: %s\n", r.error.c_str());
        return;
    }
    if (r.code == 0) {
        std::fprintf(stderr, "[mods]   no patch changes the program's code\n");
    } else {
        std::fprintf(stderr, "[mods]   %d patch(es) change the program's code, set %s: %s\n", r.code, r.set.c_str(),
                     r.built ? "built" : "not built yet");
        for (const auto& p : r.patches)
            std::fprintf(stderr, "[mods]   built in: %s (%s)\n", p.second.c_str(), p.first.c_str());
        if (!r.built)
            std::fprintf(stderr, "[mods]   the build takes about %d to %d minutes\n", r.low, r.high);
    }
    for (const Result::Refused& x : r.refused)
        std::fprintf(stderr, "[mods]   left out: %s (%s): %s\n", x.patch.c_str(), x.file.c_str(), x.why.c_str());
}

}  // namespace

std::vector<std::string> build_args(const std::filesystem::path& data) {
    return {"program-mods", "--data", utf8(data), "--patches", utf8(list_file(data))};
}

Result check(const std::filesystem::path& data, const std::vector<std::string>& patchFiles) {
    Result r;
    r.ran = true;
    const auto fail = [&](const std::string& why) {
        r.error = why;
        log_result(r, patchFiles.size());
        remember(r);
        return r;
    };
    const auto py = setup::python();
    const auto script = setup::engine_script();
    if (py.empty() || script.empty() || data.empty())
        return fail(py.empty() ? "setup's Python is not there" : "setup's files are not there");
    std::error_code ec;
    std::filesystem::create_directories(list_file(data).parent_path(), ec);
    {
        std::ofstream out(list_file(data), std::ios::binary | std::ios::trunc);
        for (const std::string& f : patchFiles) out << f << '\n';
        if (!out) return fail("the list of patch files could not be written (" + utf8(list_file(data)) + ")");
    }
    std::vector<std::string> args = {"-X", "utf8", "-u", utf8(script)};
    for (const std::string& a : build_args(data)) args.push_back(a);
    args.push_back("--check");

    std::mutex lock;
    std::condition_variable ended;
    std::string text;
    bool done = false;
    int status = 0;
    ChildProcess process;  // (after what its thread writes to: destroyed first)
    if (!process.start(
            py, args,
            [&](std::string line) {
                std::lock_guard<std::mutex> g(lock);
                text += line + "\n";
            },
            [&](int code, bool) {
                std::lock_guard<std::mutex> g(lock);
                status = code;
                done = true;
                ended.notify_all();
            }))
        return fail("the check could not start (" + process.why() + ")");
    {
        std::unique_lock<std::mutex> g(lock);
        if (!ended.wait_for(g, kCheckLimit, [&] { return done; })) {
            g.unlock();
            process.stop();
            return fail("the check took too long");
        }
    }
    std::string answer;
    {
        std::lock_guard<std::mutex> g(lock);
        answer = text;
    }
    r = parse(answer);
    if (!r.ran) {  // (nothing the engine's check prints: a crash or another version's script)
        r.ran = true;
        r.error = "the check gave no answer (exit " + std::to_string(status) + ")";
    } else if (status != 0 && r.error.empty()) {
        r.error = "the check ended with exit " + std::to_string(status);
    }
    log_result(r, patchFiles.size());
    remember(r);
    return r;
}

}  // namespace ui::program_mods
