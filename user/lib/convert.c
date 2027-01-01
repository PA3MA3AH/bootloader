#include <stdlib.h>

/* Same musl parser as TinyCC, built against the process's own errno. */
extern long double __cfos_scan_float(const char *, char **, int);
float strtof(const char *s, char **end) { return (float)__cfos_scan_float(s, end, 0); }
double strtod(const char *s, char **end) { return (double)__cfos_scan_float(s, end, 1); }
long double strtold(const char *s, char **end) { return __cfos_scan_float(s, end, 2); }
double atof(const char *s) { return strtod(s, NULL); }
