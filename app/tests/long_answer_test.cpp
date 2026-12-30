// A tool's answer too large for one turn (app/broker/long_answer.h), against v1.0.80's own cases
// (drivers/rpc/test_result_cap.py). Files only under the working directory; no clock, socket, process or network.
#include "app/broker/json.h"
#include "app/broker/long_answer.h"
#include "tests/check.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

const char* const kGeneral =
    "Ask for less: name one record, or use the verb's own filter or paging arguments (its help lists them).";

std::string response(const std::string& text, bool failed = false) {
    JsonValue item = JsonValue::make_object();
    item.set("type", JsonValue::make_string("text"));
    item.set("text", JsonValue::make_string(text));
    JsonValue content = JsonValue::make_array();
    content.array_val.push_back(std::move(item));
    JsonValue result = JsonValue::make_object();
    result.set("content", std::move(content));
    result.set("isError", JsonValue::make_bool(failed));
    JsonValue out = JsonValue::make_object();
    out.set("jsonrpc", JsonValue::make_string("2.0"));
    out.set("id", JsonValue::make_int(7));
    out.set("result", std::move(result));
    return dump_json(out);
}

// The text the AI is given; the rest of the response is as it was.
std::string shown(const std::string& raw, bool failed = false) {
    JsonValue doc;
    std::string why, text;
    CHECK(parse_json(raw, doc, why, false, 1u << 28));
    if (const JsonValue* result = doc.find("result")) {
        if (const JsonValue* content = result->find("content"); content != nullptr && content->array_val.size() == 1) {
            content->array_val[0].get_string("text", text);
        }
    }
    CHECK(raw == response(text, failed));
    return text;
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool ends_with(const std::string& text, const std::string& end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

struct Work {
    fs::path dir;
    int made = 0;
    LongAnswerFiles files;
    explicit Work(const std::string& name)
        : dir(fresh(name)), files(dir.string(), [this] { return "t" + std::to_string(made++); }) {}
    static fs::path fresh(const std::string& name) {
        const fs::path p = fs::canonical(fs::current_path()) / "long-answer-work" / name;
        fs::remove_all(p);
        fs::create_directories(p);
        return p;
    }
    std::string give(const std::string& tool, const std::string& text, bool failed = false) {
        return shown(fit_long_answer(response(text, failed), tool, &files, {}), failed);
    }
};

void test_an_answer_that_fits_is_unchanged() {
    Work w("fits");
    for (const std::string& t : {std::string(), std::string("ok"), std::string(kLongAnswerBytes, 'x'), std::string(kLongAnswerBytes, '\n')}) {
        CHECK(fit_long_answer(response(t), "nexus_sprint", &w.files, {}) == response(t));
    }
    const std::string list = R"({"jsonrpc":"2.0","id":1,"result":{"tools":[")" + std::string(kLongAnswerBytes, 'x') + "\"]}}";
    CHECK(fit_long_answer(list, "nexus_sprint", &w.files, {}) == list);
    CHECK(fs::is_empty(w.dir));
}

#if !defined(_WIN32)
void test_a_long_one_is_its_start_and_a_file_with_the_whole() {
    Work w("long");
    std::string full;
    for (int i = 0; i < 200000; ++i) full += "line " + std::to_string(i) + "\n";
    const std::string got = w.give("nexus_registry", full);
    const fs::path file = w.dir / ".nexus-spill-t0" / "1-nexus_registry.txt";
    CHECK(read_file(file) == full);
    CHECK(got == full.substr(0, 8192) + "\n\n[Output too large for one answer: " + std::to_string(full.size()) +
                     " bytes, of which the first 8192 are above. The whole output is in " + file.string() +
                     ". Read it with your file-reading tool, or in your shell with sed -n '1,200p' '" + file.string() +
                     "' or grep. Read one record: args [<kind>, \"show\", <name>]; history takes --max <n> (nova-config help).]");
    CHECK(fs::status(file).permissions() == (fs::perms::owner_read | fs::perms::owner_write));
    CHECK(fs::status(file.parent_path()).permissions() == fs::perms::owner_all);
    CHECK(read_file(file.parent_path() / ".gitignore") == "*\n");
}

void test_a_letter_is_never_cut() {
    Work w("letters");
    for (const std::string& letter : {std::string("\xC3\xA9"), std::string("\xE2\x82\xAC"), std::string("\xF0\x9F\x98\x80")}) {
        for (std::size_t shift = 0; shift < 4; ++shift) {
            std::string full(shift, 'x');
            while (full.size() <= kLongAnswerBytes) full += letter;
            for (const bool failed : {false, true}) {
                const std::string got = w.give("nexus_cairn", full, failed);
                const std::size_t head = got.find("\n\n[Output");
                CHECK(head != std::string::npos && head <= 8192 && head > 8192 - letter.size() && (head - shift) % letter.size() == 0);
                const std::string label = "\n[nexus_cairn: the output's last lines]\n";
                const std::size_t end = got.find(label);
                CHECK((end != std::string::npos) == failed);
                if (failed) CHECK(got.compare(end + label.size(), letter.size(), letter) == 0 && got.size() - end - label.size() <= 1024);
            }
        }
    }
}

void test_an_errors_words_and_the_exit_line_are_shown() {
    Work w("errors");
    std::string body;
    for (int i = 0; i < 20000; ++i) body += "row " + std::to_string(i) + "\n";
    const std::string failed = w.give("nexus_github", "Exit 1\n" + body + "gh: the pull request is closed\n", true);
    CHECK(failed.rfind("Exit 1\nrow 0\n", 0) == 0);
    CHECK(ends_with(failed, std::string(kGeneral) + "]\n[nexus_github: the output's last lines]\nrow 19993\nrow 19994\nrow 19995\n"
                            "row 19996\nrow 19997\nrow 19998\nrow 19999\ngh: the pull request is closed"));
    // nexus_secrets exec says how the command ended on its last line.
    CHECK(ends_with(w.give("nexus_secrets", body + "SECRETS EXEC EXIT 0"), std::string(kGeneral) + "]\nSECRETS EXEC EXIT 0"));
    CHECK(ends_with(w.give("nexus_ssh", "Exit 0\n" + body), std::string(kGeneral) + "]"));
    // One long line has an end too.
    CHECK(ends_with(w.give("nexus_ssh", std::string(200000, 'a') + "why", true), std::string(1021, 'a') + "why"));
}

// The newlines after an error's words are not its end: they are not shown again, and never pass the limit.
void test_an_error_with_many_newlines_after_it() {
    Work w("newlines");
    const std::string blank(70000, '\n'), label = "[nexus_ssh: the output's last lines]\n";
    std::string rows;
    while (rows.size() < 9000) rows += "a row\n";
    for (const bool written : {true, false}) {
        const auto give = [&](const std::string& text) {
            return shown(fit_long_answer(response(text, true), "nexus_ssh", written ? &w.files : nullptr, "the AI was stopped"), true);
        };
        // The start holds all of it.
        const std::string brief = give("failed" + blank);
        CHECK(brief.rfind("failed\n", 0) == 0 && brief.find(label) == std::string::npos);
        CHECK(ends_with(brief, std::string(kGeneral) + "]"));
        CHECK(brief.size() < (written ? std::size_t{10000} : kLongAnswerBytes + 1));
        // The start does not reach it.
        const std::string late = give(rows + (written ? "" : std::string(60000, 'b') + "\n") + "why it failed" + blank);
        CHECK(ends_with(late, "\nwhy it failed") && late.find(label) != std::string::npos);
        CHECK(late.size() < (written ? std::size_t{10000} : kLongAnswerBytes + 1));
        const std::string none = give(blank);
        CHECK(none.size() <= kLongAnswerBytes && ends_with(none, std::string(kGeneral) + "]"));
    }
}

void test_the_newest_are_kept_and_a_folder_taken_is_made_again() {
    Work w("kept");
    const std::string full(kLongAnswerBytes + 1, 'q');
    for (int i = 0; i < 34; ++i) (void)w.give("nexus_fleet", full);
    const fs::path first = w.dir / ".nexus-spill-t0";
    std::size_t there = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator(first)) ++there;
    CHECK(there == 33);  // 32, and the .gitignore
    CHECK(!fs::exists(first / "2-nexus_fleet.txt") && fs::exists(first / "3-nexus_fleet.txt") && fs::exists(first / "34-nexus_fleet.txt"));
    fs::remove_all(first);
    const fs::path second = w.dir / ".nexus-spill-t1" / "35-nexus_fleet.txt";
    CHECK(w.give("nexus_fleet", full).find(second.string()) != std::string::npos);
    CHECK(read_file(second) == full);
}

void test_a_file_that_cannot_be_written_is_said() {
    const std::string full(1024 * 1024, 'a');
    const auto cut = [&](const std::string& got, const std::string& why) {
        CHECK(got.size() == kLongAnswerBytes);
        CHECK(ends_with(got, "a\n\n[Output too large for one answer: 1048576 bytes; only its start is shown, 65536 bytes with this "
                             "note. The whole output could not be kept in a file for you: " + why + ". " + kGeneral + "]"));
    };
    cut(shown(fit_long_answer(response(full), "nexus_fleet", nullptr, "the AI was stopped")), "the AI was stopped");
    LongAnswerFiles none("");
    cut(shown(fit_long_answer(response(full), "nexus_fleet", &none, {})), "this driver has no work dir to keep it in");
    // The folder's place taken, and the AI's own link where the folder was: nothing is written through it.
    Work w("refused");
    fs::create_directories(w.dir / ".nexus-spill-t0");
    cut(w.give("nexus_fleet", full), "is already there");
    (void)w.give("nexus_fleet", full);
    const fs::path elsewhere = Work::fresh("elsewhere");
    fs::remove_all(w.dir / ".nexus-spill-t1");
    fs::create_directory_symlink(elsewhere, w.dir / ".nexus-spill-t1");
    cut(w.give("nexus_fleet", full), "cannot be written");
    CHECK(fs::is_empty(elsewhere));
    // A failed call still ends with its error, and is no longer than the limit.
    const std::string failed = shown(fit_long_answer(response(full + "\nwhy it failed", true), "nexus_fleet", nullptr, "no"), true);
    CHECK(failed.size() == kLongAnswerBytes && ends_with(failed, "\nwhy it failed"));
}
#endif

}  // namespace

int main() {
    test_an_answer_that_fits_is_unchanged();
#if !defined(_WIN32)
    test_a_long_one_is_its_start_and_a_file_with_the_whole();
    test_a_letter_is_never_cut();
    test_an_errors_words_and_the_exit_line_are_shown();
    test_an_error_with_many_newlines_after_it();
    test_the_newest_are_kept_and_a_folder_taken_is_made_again();
    test_a_file_that_cannot_be_written_is_said();
#endif
    return check::finish("app_long_answer_test");
}
