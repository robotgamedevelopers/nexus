#pragma once // 1: code before line comment
// comment-only line (0)
constexpr const char* kOpenBlockInLiteral = "/* not a comment"; // 2: must NOT open block comment
constexpr int kAfterLiteral = 42; // 3: must still count after "/*"
