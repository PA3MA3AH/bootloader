#ifndef CFOS_CLEAR_H
#define CFOS_CLEAR_H

#define CLEAR_USAGE "clear [-H|--history|-a|--all|-h|--help]"
#define CLEAR_HELP "clear: screen only; -H: history only; -a: both"
enum { CLEAR_SCREEN = 1, CLEAR_HISTORY = 2, CLEAR_SHOW_HELP = 4 };

static inline int clear_matches(const char *arg, const char *option) {
    while (*arg && *arg == *option) { ++arg; ++option; }
    return *arg == *option;
}

static inline int clear_option(const char *arg) {
    if (!arg) return CLEAR_SCREEN;
    if (clear_matches(arg, "-H") || clear_matches(arg, "--history"))
        return CLEAR_HISTORY;
    if (clear_matches(arg, "-a") || clear_matches(arg, "--all"))
        return CLEAR_SCREEN | CLEAR_HISTORY;
    if (clear_matches(arg, "-h") || clear_matches(arg, "--help"))
        return CLEAR_SHOW_HELP;
    return 0;
}
#endif
