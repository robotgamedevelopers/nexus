// Fixture with exactly 5 non-blank non-comment lines for vault_size.cmake verification.
int a = 1;
int b = 2; /* trailing comment */
/* block
   comment */
int c = 3;
int d = a + b + c;
int main() { return d; }
