/* The external symbol must retain its C name across independent compilations. */
int increment(int);

int entry(void) {
    int v = 41;
    return increment(v);
}
