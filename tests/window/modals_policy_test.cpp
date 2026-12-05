// The policy's modals (window.star _modals, the window answer's `modals`), through the window's own reader
// (src/window_app.h readModals): absent is none; a declaration the window could not draw as declared is refused with
// why: no title, an action the window does not know, any buttons, a field on a confirm, a field of a kind the window does
// not draw, two fields. No buttons is the shipped shape and is read. Pure: no window, no OS, no clock. Plants: let an unknown action through (readModalsIn's action
// check), or an empty title; unknownActionIsRefused or emptyTitleIsRefused fails.

#include "window_app.h"

#include <cstdio>
#include <map>
#include <string>

namespace {

using nexus::ModalSpec;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

bool read(const std::string& modals, std::map<std::string, ModalSpec>& out, std::string& why) {
    why.clear();
    return nexus::readModals(R"({"modals":)" + modals + "}", out, why);
}

// A modal has no buttons (Glenn, 2026-12-05: "There is not any YES or NO buttons."): a declaration that names any,
// even none, is refused, so nothing on a card can confirm.
const std::string kButtons = R"("buttons":[{"label":"yes","role":"yes"},{"label":"no","role":"no"}])";
const std::string kNone = R"("lines":[])";

void absentIsNone() {
    std::map<std::string, ModalSpec> out{{"stale", {}}};
    std::string why;
    CHECK(nexus::readModals(R"({"panels":[]})", out, why));
    CHECK(out.empty());
}

void aDeclarationIsRead() {
    std::map<std::string, ModalSpec> out;
    std::string why;
    CHECK(read(R"({"archive_session":{"title":"Archive {session}?","lines":["one {ai}"],"fields":[],)"
               R"("action":"archive_session"}})", out, why));
    CHECK(out.size() == 1 && out["archive_session"].title == "Archive {session}?");
    CHECK(out["archive_session"].lines.size() == 1 && out["archive_session"].action == "archive_session");
}

void unknownActionIsRefused() {
    std::map<std::string, ModalSpec> out;
    std::string why;
    CHECK(!read(R"({"x":{"title":"Delete everything?",)" + kNone + R"(,"action":"rm_rf"}})", out, why));
    CHECK(why.find("action") != std::string::npos);
    CHECK(!read(R"({"x":{"title":"No action?",)" + kNone + "}}", out, why));
}

void emptyTitleIsRefused() {
    std::map<std::string, ModalSpec> out;
    std::string why;
    CHECK(!read(R"({"x":{"title":"",)" + kNone + R"(,"action":"logout"}})", out, why));
    CHECK(why.find("title") != std::string::npos);
    CHECK(!read(R"({"x":{)" + kNone + R"(,"action":"logout"}})", out, why));
}

void badButtonsAreRefused() {
    std::map<std::string, ModalSpec> out;
    std::string why;
    CHECK(read(R"({"x":{"title":"t","action":"logout"}})", out, why));                  // the shipped shape
    CHECK(!read(R"({"x":{"title":"t","buttons":[],"action":"logout"}})", out, why));    // no buttons, not even none
    CHECK(why.find("no buttons") != std::string::npos);
    CHECK(!read(R"({"x":{"title":"t",)" + kButtons + R"(,"action":"logout"}})", out, why));
    CHECK(!read(R"({"x":{"title":"t","buttons":[{"label":"a","role":"no"},{"label":"b","role":"no"},{"label":"c","role":"no"},{"label":"d","role":"no"},{"label":"e","role":"no"}],"action":"logout"}})", out, why));
    CHECK(!read(R"({"x":{"title":"t","buttons":[{"label":"","role":"yes"}],"action":"logout"}})", out, why));
    CHECK(!read(R"({"x":{"title":"t","buttons":[{"label":"go","role":"maybe"}],"action":"logout"}})", out, why));
    CHECK(!read(R"({"x":{"title":"t","buttons":[{"label":"a","role":"yes"},{"label":"b","role":"yes"}],"action":"logout"}})",
                out, why));
    CHECK(!read(R"({"x":{"title":"t","fields":[{"name":"f"}],"action":"logout"}})", out, why));
    CHECK(!read(R"({"x":{"title":"t","action":"logout","own_cue":"yes"}})", out, why));
    CHECK(read(R"({"x":{"title":"t","action":"archive_session","own_cue":true}})", out, why));
    CHECK(out["x"].ownCue);
    // accept_cue: "confirm" unless the declaration says "select", the generic selection sound; anything else refused.
    CHECK(out["x"].acceptCue == "confirm");
    CHECK(read(R"({"x":{"title":"t","action":"archive_session","accept_cue":"select"}})", out, why));
    CHECK(out["x"].acceptCue == "select");
    CHECK(!read(R"({"x":{"title":"t","action":"archive_session","accept_cue":"session_close"}})", out, why));
    CHECK(!read(R"({"x":{"title":"t","action":"archive_session","accept_cue":true}})", out, why));
    // title_align: centred unless the declaration says "left"; anything else is refused.
    CHECK(out["x"].titleCentred);
    CHECK(read(R"({"x":{"title":"t","action":"logout","title_align":"left"}})", out, why));
    CHECK(!out["x"].titleCentred);
    CHECK(read(R"({"x":{"title":"t","action":"logout","title_align":"center"}})", out, why));
    CHECK(out["x"].titleCentred);
    CHECK(!read(R"({"x":{"title":"t","action":"logout","title_align":"right"}})", out, why));
    // title_size: large unless the declaration says "body"; anything else is refused.
    CHECK(read(R"({"x":{"title":"t","action":"server","title_size":"body"}})", out, why));
    CHECK(!out["x"].titleLarge);
    CHECK(read(R"({"x":{"title":"t","action":"logout"}})", out, why));
    CHECK(out["x"].titleLarge);
    CHECK(!read(R"({"x":{"title":"t","action":"logout","title_size":"huge"}})", out, why));
}

// The window's own dialogs drawn by the one modal (window.star "server", "secret", "vault_entry") declare their one field:
// its kind and the example shown while it is empty. A confirm has no field; an unknown kind, two fields, a field that
// is not an object, and a placeholder of more than one line are refused. Plant: drop the field check in readModalsIn
// (a confirm with a field is read).
void aFieldIsRead() {
    std::map<std::string, ModalSpec> out;
    std::string why;
    CHECK(read(R"({"server":{"title":"Your login","fields":[{"kind":"address","placeholder":"you@host"}],)"
               R"("action":"server"},"secret":{"title":"{ask}","fields":[{"kind":"secret"}],"action":"secret"},)"
               R"("vault_entry":{"title":"{account}: {what}","fields":[{"kind":"held"}],"action":"vault"}})", out, why));
    CHECK(out["server"].field && out["server"].field->kind == "address" && out["server"].field->placeholder == "you@host");
    CHECK(out["secret"].field && out["secret"].field->kind == "secret" && out["secret"].field->placeholder.empty());
    CHECK(out["vault_entry"].field && out["vault_entry"].field->kind == "held");
    CHECK(read(R"({"x":{"title":"t","fields":[],"action":"logout"}})", out, why));
    CHECK(!out["x"].field);
    CHECK(!read(R"({"x":{"title":"t","fields":[{"kind":"secret"}],"action":"logout"}})", out, why));
    CHECK(why.find("field") != std::string::npos);
    CHECK(!read(R"({"x":{"title":"t","fields":[{"kind":"slider"}],"action":"server"}})", out, why));
    CHECK(!read(R"({"x":{"title":"t","fields":[{"kind":"address"},{"kind":"address"}],"action":"server"}})", out, why));
    CHECK(!read(R"({"x":{"title":"t","fields":["address"],"action":"server"}})", out, why));
    CHECK(!read(R"({"x":{"title":"t","fields":[{"kind":"address","placeholder":"a\nb"}],"action":"server"}})", out, why));
}

} // namespace

int main() {
    aFieldIsRead();
    absentIsNone();
    aDeclarationIsRead();
    unknownActionIsRefused();
    emptyTitleIsRefused();
    badButtonsAreRefused();
    if (failures) {
        std::fprintf(stderr, "modals policy tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("modals policy tests: all passed\n");
    return 0;
}
