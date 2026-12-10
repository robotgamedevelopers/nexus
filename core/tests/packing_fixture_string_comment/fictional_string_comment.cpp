// Planted negative control: "/*" inside a string literal must NOT eat packed code as a comment.
int fictional_string_comment() {
    const char* s = "/*"; int a = 1; int b = 2; /* real comment */
    return a + b + static_cast<int>(s[0]);
}
