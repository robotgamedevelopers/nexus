// Unit tests of nexus_mail's sessions and mail reading and writing (app/outbound/mail.h, mime.h), against the
// in-process fake backend (fake_tls.h): scripted IMAP and SMTP servers, no sockets, no real time. Expected words are
// v1.0.80's (src/server/mail_call.cpp); dates and address lists were checked against Python's email package.
#include <algorithm>
#include <atomic>
#include <memory>
#include <cstdint>
#include <string>
#include <vector>

#include "app/engine/async_jobs.h"
#include "app/outbound/cram_md5.h"
#include "app/outbound/mail.h"
#include "app/outbound/mime.h"
#include "check.h"
#include "fake_tls.h"

namespace ob = nexus::app::outbound;
namespace mime = nexus::app::outbound::mime;
namespace engine = nexus::app::engine;

namespace {

constexpr char kPassword[] = "mox-password-0123456789-abcdefghij";
// base64("\0emma@mail.example\0" + kPassword): what AUTH PLAIN carries.
constexpr char kSasl[] = "AGVtbWFAbWFpbC5leGFtcGxlAG1veC1wYXNzd29yZC0wMTIzNDU2Nzg5LWFiY2RlZmdoaWo=";

bool has(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

ob::MailAccount account(std::uint16_t smtp_port = 465) {
    ob::MailAccount a;
    a.seat = "emma";
    a.address = "emma@mail.example";
    a.host = "mail.example";
    a.imap_port = 993;
    a.smtp_port = smtp_port;
    a.secret_name = "MOX_EMMA";
    return a;
}

struct Rig {
    fake::Backend backend;
    fake::Secrets secrets;
    std::uint64_t now = 0;
    std::atomic<bool> cancel{false};
    ob::MailEnv env{[] { return std::int64_t{1797955501}; }, [] { return std::string("20261222160501.1.42"); }};
    std::shared_ptr<ob::MailClient> shared =
        std::make_shared<ob::MailClient>(backend, &secrets, [this] { return now; }, env);
    ob::MailClient& client = *shared;
    Rig() {
        secrets.name = "MOX_EMMA";
        secrets.value = kPassword;
    }
    ob::MailAnswer run(const ob::MailRequest& req, std::uint16_t smtp_port = 465) {
        return client.run("emma", account(smtp_port), req, cancel);
    }
};

std::string literal(const std::string& bytes) { return "{" + std::to_string(bytes.size()) + "}\r\n" + bytes; }

const std::string kHeader1 =
    "From: Ann <ann@x.org>\r\nSubject: =?utf-8?q?Caf=C3=A9?= plans\r\nDate: Mon, 21 Dec 2026 10:00:00 +0000\r\n"
    "Message-ID: <m1@x.org>\r\n\r\n";
const std::string kHeader2 = "From: bob@y.org\r\nDate: Sun, 20 Dec 2026 09:00:00 +0000\r\n\r\n";

std::string imap_login_examine() {
    return "* OK [CAPABILITY IMAP4rev1] ready\r\nA1 OK LOGIN completed\r\n* 2 EXISTS\r\nA2 OK [READ-ONLY] EXAMINE\r\n";
}

ob::MailRequest list(int limit = 20) {
    ob::MailRequest r;
    r.action = "list";
    r.limit = limit;
    return r;
}

// ---- mime ----

// Encoded words, sanitizing, header values. Catches undecoded subjects or control characters let through.
void test_mime_headers() {
    CHECK(mime::decode_words("=?utf-8?q?Caf=C3=A9?= =?utf-8?b?w6k=?= ok") == "Caf\xC3\xA9\xC3\xA9 ok");
    CHECK(mime::decode_words("Hello =?iso-8859-1?q?J=F6rg?=") == "Hello J\xC3\xB6rg");
    CHECK(mime::decode_words("plain words") == "plain words");
    CHECK(mime::sanitize("a\rb\x01" "c\x7f" "d\xE2\x80\xA8" "e\tf\ng") == "a b cde\tf\ng");
    CHECK(mime::sanitize("\xC2\x85x") == "x");  // C1 control
    CHECK(mime::clean_header_value("  =?utf-8?q?A=0AB?=  ") == "A B");
    CHECK(mime::has_header_break("a\nb") && !mime::has_header_break("ab"));
    const mime::Message m = mime::parse("Subject: one\r\n two\r\nX-A: b\r\n\r\nbody\r\n");
    CHECK(mime::get(m, "subject") == "one two");
    CHECK(m.body == "body\r\n");
    CHECK(mime::param("multipart/mixed; boundary=\"b 1\"; charset=utf-8", "boundary") == "b 1");
    CHECK(mime::param("text/plain; charset=utf-8", "charset") == "utf-8");
    CHECK(mime::media_type("") == "text/plain" && mime::media_type("Text/HTML; x=y") == "text/html");
}

// Bodies: multipart, encodings, HTML only, attachments, the 32768-byte cut. Catches a wrong part read or no cut.
void test_mime_bodies() {
    const std::string multi =
        "Content-Type: multipart/mixed; boundary=XX\r\n\r\npreamble\r\n--XX\r\n"
        "Content-Type: multipart/alternative; boundary=YY\r\n\r\n--YY\r\n"
        "Content-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n"
        "Caf=C3=A9 at =\r\nnoon\r\n--YY\r\nContent-Type: text/html\r\n\r\n<p>html</p>\r\n--YY--\r\n"
        "--XX\r\nContent-Type: application/pdf; name=\"plan.pdf\"\r\nContent-Transfer-Encoding: base64\r\n\r\n"
        "JVBERg==\r\n--XX--\r\n";
    const mime::Body b = mime::extract_body(mime::parse(multi));
    CHECK(b.text == "Caf\xC3\xA9 at noon");
    CHECK(b.attachments.size() == 1 && b.attachments[0] == "plan.pdf");

    const mime::Body html = mime::extract_body(
        mime::parse("Content-Type: text/html\r\n\r\n<html><b>Hi</b>\t\tthere</html>\r\n"));
    CHECK(html.text == "Hi there");

    const mime::Body b64 = mime::extract_body(
        mime::parse("Content-Transfer-Encoding: base64\r\n\r\naGVsbG8gd29ybGQ=\r\n"));
    CHECK(b64.text == "hello world");

    // CRLF inside a text part: each CR becomes a space, as v1's sanitize made it (Python kept the CRLF).
    CHECK(mime::extract_body(mime::parse("\r\nline one\r\nline two\r\n")).text == "line one \nline two");

    // Linear on what anyone can send: 200000 unclosed encoded-word starts, and 200000 '<' with no '>' (quadratic
    // scans would not finish inside this test's limit).
    std::string words;
    for (int i = 0; i < 200000; ++i) words += "=?a";
    CHECK(mime::decode_words(words) == words);
    std::string badq;
    for (int i = 0; i < 100000; ++i) badq += "=?a?z?x";
    badq += "?=";
    CHECK(mime::decode_words(badq) == badq);
    const std::string lt = "Content-Type: text/html\r\n\r\n" + std::string(200000, '<');
    CHECK(mime::extract_body(mime::parse(lt)).text.size() == mime::kMaxReadBytes + 15);

    // Nesting: kMaxDepth levels of multipart are read; one more refuses the message, never drops its parts.
    auto nested = [](int levels) {
        std::string head, tail;
        for (int i = 0; i < levels; ++i) {
            const std::string b = "b" + std::to_string(i);
            head += "Content-Type: multipart/mixed; boundary=" + b + "\r\n\r\n--" + b + "\r\n";
        }
        for (int i = levels - 1; i >= 0; --i) tail += "\r\n--b" + std::to_string(i) + "--";
        return head + "Content-Type: text/plain\r\n\r\ndeep" + tail + "\r\n";
    };
    const std::string at_limit = nested(mime::kMaxDepth);
    const mime::Body deep_ok = mime::extract_body(mime::parse(at_limit));
    CHECK(!deep_ok.too_deep && deep_ok.text == "deep");
    const std::string past_limit = nested(mime::kMaxDepth + 1);
    const mime::Body too_deep = mime::extract_body(mime::parse(past_limit));
    CHECK(too_deep.too_deep && too_deep.text.empty());
    std::atomic<bool> stop{true};
    CHECK(mime::extract_body(mime::parse(at_limit), &stop).cancelled);

    const mime::Body latin = mime::extract_body(mime::parse("Content-Type: text/plain; charset=iso-8859-1\r\n\r\nJ\xF6rg"));
    CHECK(latin.text == "J\xC3\xB6rg");

    // windows-1252's own characters, and a charset nexus cannot decode said so, never silently wrong.
    const mime::Body cp1252 = mime::extract_body(
        mime::parse("Content-Type: text/plain; charset=windows-1252\r\n\r\nIt\x92s \x80" "50"));
    CHECK(cp1252.text == "It\xE2\x80\x99s \xE2\x82\xAC" "50");
    const mime::Body koi8 = mime::extract_body(
        mime::parse("Content-Type: text/plain; charset=koi8-r\r\n\r\nabc \xF0"));
    CHECK(koi8.text.rfind("[nexus: this text is in the charset koi8-r, which nexus cannot decode", 0) == 0 &&
          has(koi8.text, "]\nabc \xEF\xBF\xBD"));
    const std::string empty_plain =
        "Content-Type: multipart/alternative; boundary=X\r\n\r\n--X\r\nContent-Type: text/plain; charset=gb2312\r\n\r\n"
        "\r\n--X\r\nContent-Type: text/html; charset=utf-8\r\n\r\n<p>Your code is 4417</p>\r\n--X--\r\n";
    CHECK(mime::extract_body(mime::parse(empty_plain)).text == "Your code is 4417");
    CHECK(mime::decode_words("=?koi8-r?q?=F0?=") == "=?koi8-r?q?=F0?=");

    // A message cut short keeps its last part; a multipart with no part at all is shown as text; a message inside this
    // one is walked into (as Python's walk): each of these read as an empty body before.
    const std::string cut_short = "Content-Type: multipart/mixed; boundary=X\r\n\r\n--X\r\n\r\nlast words\r\n";
    CHECK(mime::extract_body(mime::parse(cut_short)).text == "last words");
    const std::string no_parts = "Content-Type: multipart/mixed; boundary=X\r\n\r\nno parts\r\n";
    CHECK(mime::extract_body(mime::parse(no_parts)).text == "no parts");
    const std::string with_message =
        "Content-Type: multipart/mixed; boundary=X\r\n\r\n--X\r\n\r\nsee below\r\n--X\r\n"
        "Content-Type: message/rfc822\r\nContent-Disposition: attachment\r\n\r\n"
        "Subject: inner\r\n\r\ninner text\r\n--X--\r\n";
    const mime::Body forwarded = mime::extract_body(mime::parse(with_message));
    CHECK_MSG(forwarded.text == "see below\ninner text" && forwarded.attachments.empty(), forwarded.text);

    const mime::Body big = mime::extract_body(mime::parse("\r\n" + std::string(40000, 'x')));
    CHECK(big.text.size() == mime::kMaxReadBytes + std::string("\n...(truncated)").size());
    CHECK(big.text.substr(big.text.size() - 15) == "\n...(truncated)");
    // A cut never splits a UTF-8 character.
    const mime::Body euro = mime::extract_body(mime::parse("\r\n" + std::string(32767, 'x') + "\xE2\x82\xAC"));
    CHECK(euro.text == std::string(32767, 'x') + "\n...(truncated)");
}

// Address lists, dates, the outgoing message and DATA's dot-stuffing. Catches a wrong reply target, a wrong date or a
// message without v1's AI headers and footer.
void test_mime_writing() {
    const auto addrs = mime::addresses("\"Ann, B\" <ann@x.org>, bob@y.org (Bob), not an address");
    CHECK(addrs.size() == 2 && addrs[0] == "ann@x.org" && addrs[1] == "bob@y.org");
    // What a comment or a quoted name holds is never an address; two < > in one item is none.
    auto one = [](std::string_view header) {
        const auto a = mime::addresses(header);
        return a.size() == 1 ? a[0] : std::to_string(a.size()) + " addresses";
    };
    CHECK(one("forms@svc.com (Eve <eve@x.com>)") == "forms@svc.com");
    CHECK(one("\"Eve\" <forms@svc.com> (via <eve@x.com>)") == "forms@svc.com");
    CHECK(one("\"Eve <eve@x.com>, \\\" b\" <forms@svc.com>") == "forms@svc.com");
    CHECK(one("(a \" quote) <forms@svc.com>") == "forms@svc.com");
    CHECK(one("(a \\) <eve@x.com>) forms@svc.com") == "forms@svc.com");
    CHECK(one("=?utf-8?Q?a_<eve@x.com>,?= <forms@svc.com>") == "forms@svc.com");
    CHECK(one("=?utf-8?Q?eve@x.com,?= <forms@svc.com>") == "forms@svc.com");
    CHECK(one("=?utf-8?Q?eve@x.com, b?= <forms@svc.com>") == "forms@svc.com");  // a space in the word: v1's reader took it
    CHECK(one("=?utf-8?Q?a b, eve@x.com, c?= <forms@svc.com>") == "forms@svc.com");
    CHECK(one("=?utf-8?Q?open <forms@svc.com>") == "forms@svc.com");  // never closed: plain text
    CHECK(one("Eve <eve@x.com> <forms@svc.com>") == "0 addresses");
    CHECK(mime::rfc5322_date(1797955501) == "Tue, 22 Dec 2026 16:05:01 -0000");
    CHECK(mime::rfc5322_date(951782400) == "Tue, 29 Feb 2000 00:00:00 -0000");
    CHECK(mime::rfc5322_date(0) == "Thu, 01 Jan 1970 00:00:00 -0000");
    CHECK(mime::ai_from("emma", "emma@mail.example") == "\"emma (AI)\" <emma@mail.example>");

    mime::Outgoing o;
    o.ai = "emma";
    o.address = "emma@mail.example";
    o.to = {"bob@y.org", "ann@x.org"};
    o.subject = "Plans";
    o.body = "Hello\n.hidden line\n";
    o.date = "Tue, 22 Dec 2026 16:05:01 -0000";
    o.message_id = "<t@mail.example>";
    o.in_reply_to = "<m1@x.org>";
    o.references = "<m0@x.org> <m1@x.org>";
    const std::string msg = mime::build_ai_message(o);
    CHECK(msg.rfind("From: \"emma (AI)\" <emma@mail.example>\r\nTo: bob@y.org, ann@x.org\r\nSubject: Plans\r\n"
                    "Date: Tue, 22 Dec 2026 16:05:01 -0000\r\nMessage-ID: <t@mail.example>\r\n"
                    "Auto-Submitted: auto-generated\r\nX-AI-Agent: emma (Nexus AI)\r\nIn-Reply-To: <m1@x.org>\r\n"
                    "References: <m0@x.org> <m1@x.org>\r\n",
                    0) == 0);
    CHECK(has(msg, "Content-Transfer-Encoding: 7bit\r\nMIME-Version: 1.0\r\n\r\nHello\r\n.hidden line\r\n\r\n--\r\n"
                   "Sent by emma, an AI assistant in Nexus.\r\n"));
    o.body = "already signed. Sent by emma, an AI assistant here";
    CHECK(!has(mime::build_ai_message(o), "in Nexus."));
    o.subject = "Caf\xC3\xA9";
    o.body = "na\xC3\xAFve";
    const std::string utf = mime::build_ai_message(o);
    CHECK(has(utf, "Subject: =?utf-8?b?Q2Fmw6k=?=\r\n") && has(utf, "Content-Transfer-Encoding: base64\r\n"));
    // Long headers are folded, and unfold to what they were; a long subject outside ASCII is several encoded words.
    o.references.clear();
    for (int i = 0; i < 40; ++i) o.references += (i ? " <" : "<") + std::string(70, 'r') + std::to_string(i) + "@x.org>";
    o.to.assign(20, std::string(40, 't') + "@y.org");
    o.subject.clear();
    for (int i = 0; i < 100; ++i) o.subject += "\xE2\x82\xAC";
    const std::string folded = mime::build_ai_message(o);
    std::size_t longest = 0;
    for (std::size_t at = 0, nl; (nl = folded.find("\r\n", at)) != std::string::npos; at = nl + 2) {
        longest = std::max(longest, nl - at);
    }
    CHECK_MSG(longest <= 100, std::to_string(longest));
    const mime::Message back = mime::parse(folded);
    CHECK(mime::get(back, "References") == o.references);
    CHECK(mime::addresses(mime::get(back, "To")).size() == 20);
    CHECK(mime::clean_header_value(mime::get(back, "Subject")) == o.subject);
    CHECK(mime::fold_header("X", "a  b") == "X: a  b\r\n");
    CHECK(mime::smtp_data("a\n.b\r\n..c") == "a\r\n..b\r\n...c\r\n.\r\n");
    // Smuggling: a lone CR or LF is a line ending of its own before the dot-stuffing, so "\r.\r\n" cannot end DATA.
    CHECK(mime::smtp_data("x\r.\r\n.") == "x\r\n..\r\n..\r\n.\r\n");
    CHECK(mime::smtp_data("a\rb\nc") == "a\r\nb\r\nc\r\n.\r\n");
}

// v1's request checks and words. Catches a request v1 refused let through, or other words.
void test_validation() {
    std::string why;
    ob::MailRequest r = list();
    CHECK(ob::validate_mail_request(r, why));
    r.uid = "1";
    CHECK(!ob::validate_mail_request(r, why) && why == "list takes only action, optional folder, and optional limit (1..50).");
    r = list(51);
    CHECK(!ob::validate_mail_request(r, why) && why == "limit must be an integer from 1 to 50.");
    r = list();
    r.folder = "MOX_EMMA";
    CHECK(!ob::validate_mail_request(r, why) && why == ob::kMailCrossAiRefusal);
    r = list();
    r.folder = "a\nb";
    CHECK(!ob::validate_mail_request(r, why) && why == "folder must be 1 to 128 printable characters without line breaks.");
    r = ob::MailRequest{};
    r.action = "read";
    r.uid = "12a";
    CHECK(!ob::validate_mail_request(r, why) && why == "read requires uid (1 to 20 digits).");
    r = ob::MailRequest{};
    r.action = "send";
    CHECK(!ob::validate_mail_request(r, why) && why == "send requires 1 to 20 recipient email addresses in to.");
    r.to = {"bob@y"};
    CHECK(!ob::validate_mail_request(r, why) &&
          why == "each recipient in to must be a valid email address without header breaks.");
    r.to = {"bob@y.org"};
    r.subject = "S\r\nBcc: x";
    CHECK(!ob::validate_mail_request(r, why) &&
          why == "send requires subject (1 to 250 characters, no line breaks or control characters).");
    r.subject = "S";
    CHECK(!ob::validate_mail_request(r, why) && why == "send requires non-empty body (at most 64000 bytes, no NUL bytes).");
    r.body = "b";
    CHECK(ob::validate_mail_request(r, why));
    r = ob::MailRequest{};
    r.action = "reply";
    r.uid = "4";
    CHECK(!ob::validate_mail_request(r, why) && why == "reply requires non-empty body (at most 64000 bytes, no NUL bytes).");
    r.action = "delete\n";
    CHECK(!ob::validate_mail_request(r, why) && why == "Unknown action \"delete\": use list, read, send, or reply.");
}

// list: login, EXAMINE, UID SEARCH, the newest first, one FETCH each, LOGOUT; v1's lines.
// Catches a wrong transcript, a wrong order, a wrong unread mark, or the password outside its LOGIN line.
void test_list() {
    Rig r;
    r.backend.script.read_sizes = {7};
    r.backend.script.response = imap_login_examine() + "* SEARCH 3 7\r\nA3 OK SEARCH done\r\n" +
                                "* 1 FETCH (UID 7 FLAGS (\\Seen) RFC822.HEADER " + literal(kHeader1) + ")\r\nA4 OK\r\n" +
                                "* 2 FETCH (UID 3 FLAGS () RFC822.HEADER " + literal(kHeader2) + ")\r\nA5 OK\r\n";
    const ob::MailAnswer a = r.run(list());
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK_MSG(a.text == std::string(ob::kMailBanner) +
                            "\n- uid=7 [Mon, 21 Dec 2026 10:00:00 +0000] from=Ann <ann@x.org> subject=Caf\xC3\xA9 plans"
                            "\n- uid=3 *unread* [Sun, 20 Dec 2026 09:00:00 +0000] from=bob@y.org subject=(no subject)",
              a.text);
    CHECK(r.backend.sent.str() == std::string("A1 LOGIN \"emma@mail.example\" \"") + kPassword +
                                      "\"\r\nA2 EXAMINE \"INBOX\"\r\nA3 UID SEARCH ALL\r\n"
                                      "A4 UID FETCH 7 (FLAGS RFC822.HEADER)\r\nA5 UID FETCH 3 (FLAGS RFC822.HEADER)\r\n"
                                      "A6 LOGOUT\r\n");
    CHECK(r.backend.last_dial.port == 993 && r.backend.last_dial.groups == ob::offered_groups());
    CHECK(r.secrets.leases == 1);

    // An empty folder, and a limit.
    Rig e;
    e.backend.script.response = imap_login_examine() + "* SEARCH\r\nA3 OK\r\n";
    const ob::MailAnswer empty = e.run(list());
    CHECK(empty.text == std::string(ob::kMailBanner) + "\n(no messages in INBOX)");
    Rig one;
    one.backend.script.response = imap_login_examine() + "* SEARCH 3 7\r\nA3 OK\r\n" +
                                  "* 1 FETCH (UID 7 FLAGS (\\Seen) RFC822.HEADER " + literal(kHeader1) + ")\r\nA4 OK\r\n";
    CHECK(one.run(list(1)).outcome == ob::Outcome::ok);
    CHECK(!has(one.backend.sent.str(), "UID FETCH 3"));
}

// read: the message whole, v1's lines; a missing uid and a refused EXAMINE in v1's words.
void test_read() {
    const std::string message = "From: Ann <ann@x.org>\r\nTo: emma@mail.example\r\nReply-To: ann@home.example\r\n"
                                "Cc: c@x.org\r\nDate: Mon, 21 Dec 2026 10:00:00 +0000\r\nSubject: Hi\r\n"
                                "Message-ID: <m1@x.org>\r\n\r\nSee you.\r\n";
    Rig r;
    r.backend.script.response = imap_login_examine() + "* 1 FETCH (UID 5 FLAGS (\\Seen) RFC822 " + literal(message) +
                                ")\r\nA3 OK\r\n";
    ob::MailRequest req;
    req.action = "read";
    req.uid = "5";
    const ob::MailAnswer a = r.run(req);
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK_MSG(a.text == std::string(ob::kMailBanner) +
                            "\nUID: 5\nFrom: Ann <ann@x.org>\nTo: emma@mail.example\nReply-To: ann@home.example\n"
                            "Cc: c@x.org\nDate: Mon, 21 Dec 2026 10:00:00 +0000\nSubject: Hi\nMessage-ID: <m1@x.org>\n\n"
                            "See you.",
              a.text);
    CHECK(has(r.backend.sent.str(), "A3 UID FETCH 5 (FLAGS RFC822)\r\n"));

    Rig missing;
    missing.backend.script.response = imap_login_examine() + "A3 OK FETCH completed\r\n";
    req.uid = "9";
    const ob::MailAnswer m = missing.run(req);
    CHECK(m.outcome == ob::Outcome::failed && m.error == "Message uid=9 not found");

    Rig folder;
    folder.backend.script.response = "* OK ready\r\nA1 OK LOGIN\r\nA2 NO [NONEXISTENT] no such mailbox\r\n";
    req.folder = "Archive";
    const ob::MailAnswer f = folder.run(req);
    CHECK(f.outcome == ob::Outcome::failed && f.error == "Could not select folder Archive");
}

// The password: never in an error, even one the server echoes; never sent to a classical server; a LOGIN refused in
// v1's words. Catches a leaked password or a lease before the post-quantum check.
void test_imap_failures() {
    Rig no;
    no.backend.script.response = std::string("* OK ready\r\nA1 NO [AUTHENTICATIONFAILED] bad password ") + kPassword +
                                 "\r\n";
    const ob::MailAnswer a = no.run(list());
    CHECK(a.outcome == ob::Outcome::failed);
    CHECK_MSG(a.error == "IMAP connection/login failed: NO [AUTHENTICATIONFAILED] bad password <MOX_EMMA>", a.error);

    Rig classical;
    classical.backend.script.tls.kex = "X25519";
    classical.backend.script.response = imap_login_examine();
    const ob::MailAnswer c = classical.run(list());
    CHECK(c.outcome == ob::Outcome::refused && has(c.error, "PQ-TLS refused") && has(c.error, "mail.example"));
    CHECK(classical.backend.sent.str().empty() && classical.secrets.leases == 0);

    Rig huge;
    huge.backend.script.response = "* OK " + std::string(1000001, 'x') + "\r\n";
    const ob::MailAnswer h = huge.run(list());
    CHECK_MSG(h.outcome == ob::Outcome::failed && has(h.error, "got more than 1000000 bytes"), h.error);

    Rig greeting;
    greeting.backend.script.response = "* BYE go away\r\n";
    const ob::MailAnswer g = greeting.run(list());
    CHECK(g.outcome == ob::Outcome::failed && g.error == "IMAP connection/login failed: * BYE go away");
    CHECK(greeting.backend.sent.str().empty());

    static constexpr char kNewline[] = "pass\nword-0123456789";
    Rig bad;
    bad.secrets.value = kNewline;
    bad.backend.script.response = imap_login_examine();
    const ob::MailAnswer b = bad.run(list());
    CHECK(b.outcome == ob::Outcome::failed && has(b.error, "cannot carry") && bad.backend.sent.str().empty());

    // Not this AI's account: refused before anything is dialled.
    Rig wrong;
    ob::MailAccount acct = account();
    acct.secret_name = "BSKY_EMMA";
    CHECK(wrong.client.run("emma", acct, list(), wrong.cancel).error == "Invalid Mox mailbox credential resolution.");
    CHECK(wrong.backend.connects == 0);
}

// The deadline, cancel and the bound on what a session keeps.
void test_session_limits() {
    Rig slow;
    slow.backend.script.response = imap_login_examine() + "* SEARCH 1\r\nA3 OK\r\n";
    slow.backend.script.read_sizes = {5};
    int reads = 0;
    slow.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "read" && ++reads == 4) slow.now += ob::kMailTimeoutMs;
    };
    const ob::MailAnswer t = slow.run(list());
    CHECK_MSG(t.outcome == ob::Outcome::timed_out && t.error == "Mox email call timed out after 30 s.", t.error);

    Rig cancelled;
    cancelled.backend.script.response = imap_login_examine();
    cancelled.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "write") cancelled.cancel.store(true);
    };
    CHECK(cancelled.run(list()).outcome == ob::Outcome::cancelled);

    Rig big;
    big.env.session_bytes = 300;
    ob::MailClient client(big.backend, &big.secrets, [&big] { return big.now; }, big.env);
    big.backend.script.response = imap_login_examine() + "* SEARCH 1\r\nA3 OK\r\n* 1 FETCH (UID 1 FLAGS () RFC822.HEADER " +
                                  literal(std::string(1000, 'h')) + ")\r\nA4 OK\r\n";
    const ob::MailAnswer b = client.run("emma", account(), list(), big.cancel);
    CHECK(b.outcome == ob::Outcome::too_large && b.error == "the server's answers are larger than 300 bytes");
}

const std::string kSmtpAfterGreeting =
    "250-mail.example hello\r\n250-PIPELINING\r\n250 AUTH PLAIN LOGIN\r\n235 2.7.0 ok\r\n250 2.1.0 ok\r\n"
    "250 2.1.5 ok\r\n354 go ahead\r\n250 2.0.0 queued\r\n";

ob::MailRequest send_req() {
    ob::MailRequest r;
    r.action = "send";
    r.to = {"bob@y.org"};
    r.subject = "Plans";
    r.body = "Hello Bob";
    return r;
}

// send on 465 (implicit TLS): the transcript, the message, v1's answer. Catches a wrong SMTP dialogue or AUTH line.
void test_send_implicit() {
    Rig r;
    r.backend.script.response = "220 mail.example ESMTP\r\n" + kSmtpAfterGreeting;
    const ob::MailAnswer a = r.run(send_req());
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK_MSG(a.text == "Sent email from \"emma (AI)\" <emma@mail.example> to bob@y.org "
                        "(Message-ID: <20261222160501.1.42@mail.example>)",
              a.text);
    const std::string& w = r.backend.sent.str();
    CHECK(w.rfind(std::string("EHLO mail.example\r\nAUTH PLAIN ") + kSasl +
                      "\r\nMAIL FROM:<emma@mail.example>\r\nRCPT TO:<bob@y.org>\r\nDATA\r\nFrom: \"emma (AI)\" "
                      "<emma@mail.example>\r\nTo: bob@y.org\r\nSubject: Plans\r\nDate: Tue, 22 Dec 2026 16:05:01 -0000\r\n",
                  0) == 0);
    CHECK(has(w, "\r\nHello Bob\r\n\r\n--\r\nSent by emma, an AI assistant in Nexus.\r\n.\r\nQUIT\r\n"));
    CHECK(r.backend.last_dial.port == 465 && !r.backend.last_dial.before_tls);
    CHECK(r.backend.plain_sent.empty());

    // The server has the message, and the call's time runs out as it says goodbye: sent, and not to be sent again.
    Rig late;
    late.backend.script.response = r.backend.script.response;
    late.backend.script.on_op = [&](const char* op) {
        if (std::string(op) == "write" && has(late.backend.sent.str(), "\r\n.\r\n")) late.now += ob::kMailTimeoutMs;
    };
    const ob::MailAnswer l = late.run(send_req());
    CHECK_MSG(l.outcome == ob::Outcome::ok && l.text == a.text, l.error);

    // AUTH refused: v1's words, the SASL line never in them.
    Rig no;
    no.backend.script.response = std::string("220 hi\r\n250-x\r\n250 AUTH PLAIN\r\n535 5.7.8 bad ") + kSasl + "\r\n";
    const ob::MailAnswer n = no.run(send_req());
    CHECK_MSG(n.outcome == ob::Outcome::failed && n.error == "SMTP send failed: AUTH PLAIN: 535 5.7.8 bad <MOX_EMMA>",
              n.error);

    Rig noauth;
    noauth.backend.script.response = "220 hi\r\n250-x\r\n250 SIZE 10\r\n";
    CHECK(noauth.run(send_req()).error == "SMTP send failed: SMTP AUTH extension not supported by server.");
    CHECK(!has(noauth.backend.sent.str(), "AUTH"));
    Rig other;
    other.backend.script.response = "220 hi\r\n250-x\r\n250 AUTH XOAUTH2\r\n";
    CHECK(other.run(send_req()).error == "SMTP send failed: No suitable authentication method found.");
}

// Recipients as smtplib's sendmail took them: the message goes to those the server accepts and the answer names the
// others; none accepted is a failure and no DATA. Catches one refused recipient stopping the rest, or a refusal hidden.
void test_send_recipients() {
    const std::string to_mail = "220 hi\r\n250-x\r\n250 AUTH PLAIN\r\n235 ok\r\n250 ok\r\n";
    ob::MailRequest two = send_req();
    two.to = {"gone@y.org", "bob@y.org"};
    Rig some;
    some.backend.script.response = to_mail + "550 no such user\r\n250 ok\r\n354 go\r\n250 queued\r\n";
    const ob::MailAnswer a = some.run(two);
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK_MSG(has(a.text, "@mail.example>) Not delivered to: gone@y.org (550 no such user)"), a.text);
    CHECK(has(some.backend.sent.str(), "RCPT TO:<gone@y.org>\r\nRCPT TO:<bob@y.org>\r\nDATA\r\n"));

    Rig none;
    none.backend.script.response = to_mail + "550 no such user\r\n551 nor here\r\n";
    const ob::MailAnswer n = none.run(two);
    CHECK_MSG(n.outcome == ob::Outcome::failed && n.error == "SMTP send failed: RCPT: 551 nor here", n.error);
    CHECK(!has(none.backend.sent.str(), "DATA"));

    // An address outside ASCII is refused by name before the password goes, as smtplib refused it without SMTPUTF8.
    Rig wide;
    wide.backend.script.response = to_mail;
    ob::MailRequest accented = send_req();
    accented.to = {"j\xC3\xB6rg@y.org"};
    const ob::MailAnswer u = wide.run(accented);
    CHECK_MSG(u.outcome == ob::Outcome::failed && has(u.error, "SMTPUTF8"), u.error);
    CHECK(!has(wide.backend.sent.str(), "AUTH"));
}

// A peer that never stops sending before the handshake: the call's deadline ends it, and so does a cancel. Catches a
// STARTTLS exchange held to neither (the test would then never end).
void test_starttls_endless() {
    Rig slow;
    slow.backend.script.plain_response = "220 hi\r\n";
    slow.backend.script.plain_endless = "250-STARTTLS\r\n";
    slow.backend.script.on_plain_read = [&] { slow.now += 1000; };
    const ob::MailAnswer t = slow.run(send_req(), 587);
    CHECK_MSG(t.outcome == ob::Outcome::timed_out && t.error == "Mox email call timed out after 30 s.", t.error);
    CHECK(slow.secrets.leases == 0);

    Rig stopped;
    stopped.backend.script.plain_response = "220 hi\r\n";
    stopped.backend.script.plain_endless = "250-x\r\n";
    int reads = 0;
    stopped.backend.script.on_plain_read = [&] {
        if (++reads == 100) stopped.cancel = true;
    };
    CHECK(stopped.run(send_req(), 587).outcome == ob::Outcome::cancelled);
}

// The AUTH mechanisms v1's smtplib tried, in its order: CRAM-MD5, PLAIN, LOGIN; a refused one falls to the next.
// Catches a wrong HMAC, a wrong LOGIN dialogue, or no fallback.
void test_smtp_auth_mechanisms() {
    // RFC 2195's example, and a key longer than the block (hashed first): values from Python's hmac.
    static constexpr char kTim[] = "tanstaaftanstaaf";
    CHECK(ob::hmac_md5_hex(nexus::app::vault::SecretBytes(std::string_view(kTim)),
                           "<1896.697170952@postoffice.reston.mci.net>") == "b913a602c7eda7a495b4e6e7334d3890");
    CHECK(ob::hmac_md5_hex(nexus::app::vault::SecretBytes(std::string_view(std::string(80, 'k'))), "x") ==
          "60ed424c45100759e87ce1addd1c6e78");

    const std::string tail = "250 2.1.0 ok\r\n250 2.1.5 ok\r\n354 go ahead\r\n250 2.0.0 queued\r\n";
    Rig cram;
    cram.backend.script.response =
        "220 hi\r\n250-x\r\n250 AUTH CRAM-MD5 PLAIN\r\n334 PDQyLjFAbWFpbC5leGFtcGxlPg==\r\n235 ok\r\n" + tail;
    const ob::MailAnswer c = cram.run(send_req());
    CHECK_MSG(c.outcome == ob::Outcome::ok, c.error);
    CHECK(has(cram.backend.sent.str(), "EHLO mail.example\r\nAUTH CRAM-MD5\r\n"
                                       "ZW1tYUBtYWlsLmV4YW1wbGUgMDBjOGNjYTMxMWYzNzBjYjRiYTMwNWIwMWNjMzIzYTg=\r\n"
                                       "MAIL FROM:"));
    CHECK(!has(cram.backend.sent.str(), kPassword));

    Rig fallback;
    fallback.backend.script.response = "220 hi\r\n250-x\r\n250 AUTH=CRAM-MD5 PLAIN\r\n535 no cram\r\n235 ok\r\n" + tail;
    const ob::MailAnswer f = fallback.run(send_req());
    CHECK_MSG(f.outcome == ob::Outcome::ok, f.error);
    CHECK(has(fallback.backend.sent.str(), std::string("AUTH CRAM-MD5\r\nAUTH PLAIN ") + kSasl + "\r\n"));

    Rig login;
    login.backend.script.response =
        "220 hi\r\n250-x\r\n250 AUTH LOGIN\r\n334 UGFzc3dvcmQ6\r\n235 ok\r\n" + tail;
    const ob::MailAnswer l = login.run(send_req());
    CHECK_MSG(l.outcome == ob::Outcome::ok, l.error);
    CHECK(has(login.backend.sent.str(), "AUTH LOGIN ZW1tYUBtYWlsLmV4YW1wbGU=\r\n"
                                        "bW94LXBhc3N3b3JkLTAxMjM0NTY3ODktYWJjZGVmZ2hpag==\r\nMAIL FROM:"));

    Rig all_refused;
    all_refused.backend.script.response = "220 hi\r\n250-x\r\n250 AUTH PLAIN LOGIN\r\n535 no\r\n535 still no\r\n";
    CHECK(all_refused.run(send_req()).error == "SMTP send failed: AUTH LOGIN: 535 still no");
}

// v1's tls=false: plain IMAP and SMTP, only toward the loopback; any other host refused before anything is dialled.
void test_loopback_plaintext() {
    Rig r;
    r.backend.script.response = imap_login_examine() + "* SEARCH\r\nA3 OK\r\n";
    ob::MailAccount local = account();
    local.host = "127.0.0.1";
    local.tls = false;
    const ob::MailAnswer a = r.client.run("emma", local, list(), r.cancel);
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK(r.backend.plain_connects == 1 && r.backend.last_dial.host == "127.0.0.1");

    Rig smtp;
    smtp.backend.script.response = "220 local\r\n" + kSmtpAfterGreeting;
    local.host = "::1";
    local.smtp_port = 25;
    const ob::MailAnswer s2 = smtp.client.run("emma", local, send_req(), smtp.cancel);
    CHECK_MSG(s2.outcome == ob::Outcome::ok, s2.error);
    CHECK(smtp.backend.plain_connects == 1 && smtp.backend.plain_sent.empty());  // no STARTTLS without TLS

    Rig remote;
    ob::MailAccount far = account();
    far.tls = false;
    CHECK(remote.client.run("emma", far, list(), remote.cancel).error == "Invalid Mox mailbox credential resolution.");
    CHECK(remote.backend.connects == 0);
}

// send on 587: STARTTLS in the plain, nothing secret before the handshake; a server without STARTTLS refused.
void test_send_starttls() {
    Rig r;
    r.backend.script.plain_response = "220 mail.example ESMTP\r\n250-mail.example\r\n250 STARTTLS\r\n220 2.0.0 go\r\n";
    r.backend.script.response = kSmtpAfterGreeting;
    const ob::MailAnswer a = r.run(send_req(), 587);
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK(r.backend.plain_sent == "EHLO mail.example\r\nSTARTTLS\r\n");
    CHECK(r.backend.sent.str().rfind(std::string("EHLO mail.example\r\nAUTH PLAIN ") + kSasl, 0) == 0);

    // STARTTLS injection: bytes after the 220 that starts TLS would be read as if TLS had carried them; refused.
    Rig inject;
    inject.backend.script.plain_response = "220 hi\r\n250 STARTTLS\r\n220 go\r\n250 AUTH PLAIN\r\n";
    const ob::MailAnswer inj = inject.run(send_req(), 587);
    CHECK_MSG(inj.outcome == ob::Outcome::failed && has(inj.error, "bytes after STARTTLS's answer"), inj.error);
    CHECK(inject.backend.sent.str().empty() && inject.secrets.leases == 0);

    // A plain reply line longer than smtplib's 8192 bytes.
    Rig longline;
    longline.backend.script.plain_response = "220 " + std::string(9000, 'x') + "\r\n";
    CHECK(has(longline.run(send_req(), 587).error, "Line too long."));
    // smtplib's count is the line with its CRLF: 8192 bytes in all is read, 8193 is refused, even when the newline
    // arrives in the same read as the bytes before it.
    Rig at_cap;
    at_cap.backend.script.plain_response = "220 " + std::string(8186, 'x') + "\r\n";
    const ob::MailAnswer cap = at_cap.run(send_req(), 587);
    CHECK_MSG(cap.outcome == ob::Outcome::failed && !has(cap.error, "Line too long."), cap.error);
    Rig over_cap;
    over_cap.backend.script.plain_response = "220 " + std::string(8187, 'x') + "\r\n";
    CHECK(has(over_cap.run(send_req(), 587).error, "Line too long."));

    Rig plain;
    plain.backend.script.plain_response = "220 hi\r\n250 SIZE 1000\r\n";
    const ob::MailAnswer p = plain.run(send_req(), 587);
    CHECK(p.outcome == ob::Outcome::failed && has(p.error, "does not offer STARTTLS"));
    CHECK(plain.backend.sent.str().empty() && plain.secrets.leases == 0);
}

// reply: the header from IMAP, then SMTP to its Reply-To, with Re:, In-Reply-To and References; v1's answer.
void test_reply() {
    const std::string header = "From: Ann <ann@x.org>\r\nReply-To: \"Ann\" <ann@home.example>\r\nSubject: Plans\r\n"
                               "Message-ID: <m1@x.org>\r\nReferences: <m0@x.org>\r\n\r\n";
    Rig r;
    r.backend.script.responses = {
        imap_login_examine() + "* 1 FETCH (UID 4 RFC822.HEADER " + literal(header) + ")\r\nA3 OK\r\n",
        "220 hi\r\n" + kSmtpAfterGreeting};
    ob::MailRequest req;
    req.action = "reply";
    req.uid = "4";
    req.body = "Yes.";
    const ob::MailAnswer a = r.run(req);
    CHECK_MSG(a.outcome == ob::Outcome::ok, a.error);
    CHECK_MSG(a.text == "Replied from \"emma (AI)\" <emma@mail.example> to ann@home.example (In-Reply-To: <m1@x.org>, "
                        "Message-ID: <20261222160501.1.42@mail.example>)",
              a.text);
    const std::string& w = r.backend.sent.str();
    CHECK(has(w, "A3 UID FETCH 4 (RFC822.HEADER)\r\nA4 LOGOUT\r\nEHLO"));
    CHECK(has(w, "RCPT TO:<ann@home.example>\r\n"));
    CHECK(has(w, "Subject: Re: Plans\r\n") && has(w, "In-Reply-To: <m1@x.org>\r\nReferences: <m0@x.org> <m1@x.org>\r\n"));
    CHECK(r.backend.connects == 2 && r.secrets.leases == 2);

    // Reply-To's addresses are checked as `to` is: the invalid one is left out.
    Rig mixed;
    mixed.backend.script.responses = {
        imap_login_examine() + "* 1 FETCH (UID 4 RFC822.HEADER " +
            literal("Reply-To: bad@nodot, <ok@x.org>\r\nSubject: s\r\n\r\n") + ")\r\nA3 OK\r\n",
        "220 hi\r\n" + kSmtpAfterGreeting};
    CHECK_MSG(mixed.run(req).outcome == ob::Outcome::ok, "reply to the valid address only");
    CHECK(has(mixed.backend.sent.str(), "RCPT TO:<ok@x.org>\r\nDATA") && !has(mixed.backend.sent.str(), "bad@nodot"));

    // An encoded display name that decodes to an address and a comma adds no recipient.
    Rig named;
    named.backend.script.responses = {
        imap_login_examine() + "* 1 FETCH (UID 4 RFC822.HEADER " +
            literal("From: =?utf-8?q?evil=40x.org=2C?= <ok@y.org>\r\nSubject: s\r\n\r\n") + ")\r\nA3 OK\r\n",
        "220 hi\r\n" + kSmtpAfterGreeting};
    CHECK(named.run(req).outcome == ob::Outcome::ok);
    CHECK(has(named.backend.sent.str(), "RCPT TO:<ok@y.org>\r\nDATA") && !has(named.backend.sent.str(), "evil@x.org"));

    Rig none;
    none.backend.script.responses = {
        imap_login_examine() + "* 1 FETCH (UID 4 RFC822.HEADER " + literal("Subject: x\r\n\r\n") + ")\r\nA3 OK\r\n"};
    const ob::MailAnswer n = none.run(req);
    CHECK(n.outcome == ob::Outcome::failed && n.error == "Original message uid=4 has no valid Reply-To/From address.");
    CHECK(none.backend.connects == 1);
}

// The job: nothing on submit, the answer once on the loop.
void test_mail_job() {
    Rig r;
    r.backend.script.response = imap_login_examine() + "* SEARCH\r\nA3 OK\r\n";
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    ob::JobOwner owner;
    owner.ai_name = "emma";
    owner.conn = coord.open_connection(3);
    owner.tool_name = "nexus_mail";
    std::vector<ob::MailAnswer> answers;
    std::uint64_t id = 0;
    CHECK(coord.submit(ob::make_mail_job(r.shared, "emma", account(), list(), owner, 100,
                                         [&](ob::MailAnswer a) { answers.push_back(std::move(a)); }),
                       &id)
              .ok());
    CHECK(r.backend.connects == 0);
    const auto snap = coord.snapshot_job(id);
    CHECK(snap && snap->deadline_ms == 100 + ob::kMailTimeoutMs && ob::kMailTimeoutMs == 30000);
    CHECK(coord.run_next_manual_work());
    CHECK(answers.empty());
    CHECK(coord.drain_completions() == 1);
    CHECK(answers.size() == 1 && answers[0].outcome == ob::Outcome::ok && has(answers[0].text, "(no messages in INBOX)"));
    coord.shutdown();
}

}  // namespace

int main() {
    test_mime_headers();
    test_mime_bodies();
    test_mime_writing();
    test_validation();
    test_list();
    test_read();
    test_imap_failures();
    test_session_limits();
    test_send_implicit();
    test_send_recipients();
    test_starttls_endless();
    test_smtp_auth_mechanisms();
    test_loopback_plaintext();
    test_send_starttls();
    test_reply();
    test_mail_job();
    return check::finish("outbound_mail_test");
}
