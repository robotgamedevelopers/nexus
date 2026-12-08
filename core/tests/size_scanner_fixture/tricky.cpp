#include "tricky.h" // 4: include counts

/* Multi-line block comment containing "fake quotes" and // slashes
   still inside comment */
const char* kLineMarker = "// also code"; // 5: "//" inside string is literal
const char* kEscaped = "quote \" /* still literal */ backslash \\"; /* real block comment (6)
   suppresses this comment-only continuation line */
int kAfterEscaped = 7; // 7: code after closed block comment
char kSlash = '/'; char kStar = '*'; char kEscQuote = '\''; // 8: char literals
unsigned long long kSep = 1'000'000ULL; /* 9: block after C++14 digit separator
   comment-only continuation after 1'000'000 */
const char* kRawSingle = R"(/* still literal */ // too)"; // 10: single-line raw string
const char* kRawMulti = R"tag(/* 11: raw line 1
   12: raw line 2 with */ inside literal
)tag"; /* 13: block comment right after raw string closes
   comment-only line */
const char* kCont = "14: continued /* literal \
15: still string literal */"; /* trailing block comment
   comment-only line */
int final_line() { return kAfterLiteral + kAfterEscaped + static_cast<int>(kSep > 0) + (kSlash == '/') + (kStar == '*') + (kEscQuote == '\'') + (kLineMarker != nullptr) + (kEscaped != nullptr) + (kRawSingle != nullptr) + (kRawMulti != nullptr) + (kCont != nullptr); } // 16
