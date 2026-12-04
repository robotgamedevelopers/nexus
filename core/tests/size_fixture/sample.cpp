// A fixture for build_unit_core_size: 7 lines count (marked "counts").
#include <cstdio>  // counts

/* A block comment
   over lines */
int a = 1; /* counts: code before a comment */
/* a comment */ int b = 2;  // counts: code after one

int main() {  // counts
    // a comment alone
    return a + b;  /* counts */
}  // counts
   
