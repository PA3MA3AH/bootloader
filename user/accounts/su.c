#include "session.h"
#include <unistd.h>
#include <stdio.h>

int main(int argc, char **argv) {
    static database_t db;
    if (argc < 1 || argc > 2 || geteuid() || !load_accounts(&db)) return 1;
    account_t *u = by_name(&db,argc == 2 ? argv[1] : "root");
    if ((getuid() && !authenticate(u)) || !u || u->disabled) {
        puts("su: authentication failed");
        return 1;
    }
    return enter_shell(u);
}
