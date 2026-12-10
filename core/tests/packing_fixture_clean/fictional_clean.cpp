// Clean fixture: for-loop semicolons, else after brace, and semicolons inside strings must not trigger.
int fictional_clean(bool flag) {
    int sum = 0;
    const char* lit = "a; b; } int fake() {";
    for (int i = 0; i < 3; ++i) {
        sum += i;
    }
    if (flag) {
        return sum + static_cast<int>(lit[0]);
    } else {
        return sum;
    }
}
