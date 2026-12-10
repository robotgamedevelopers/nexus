// Clean fixture: for-loop semicolons (including nested parens), else after brace,
// semicolons inside strings, and >160-char string literals must not trigger.
int fictional_bound(int x) {
    return x + 1;
}

int fictional_clean(bool flag) {
    int sum = 0;
    const char* lit = "a; b; } int fake() {";
    const char* long_url = "https://example.com/nexus/v2/this-is-a-deliberately-over-160-character-string-literal-that-must-not-be-flagged-as-statement-packing-because-non-literal-code-is-short";
    for (int i = fictional_bound(0); i < fictional_bound(3); ++i) {
        sum += i;
    }
    if (flag) {
        return sum + static_cast<int>(lit[0]) + static_cast<int>(long_url[0]);
    } else {
        return sum;
    }
}
