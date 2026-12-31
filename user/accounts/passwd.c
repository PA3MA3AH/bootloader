#include "session.h"
#include <stdio.h>
#include <unistd.h>
#include <string.h>

int main(int argc, char **argv) {
    static database_t db;
    if (argc < 1 || argc > 2 || geteuid() || !load_accounts(&db)) return 1;
    account_t *u = argc == 2 ? by_name(&db,argv[1]) : by_id(&db,getuid());
    if (!u || u->disabled || (getuid() && u->uid != getuid())) {
        puts("passwd: permission denied");
        return 1;
    }
    char old[HASH_SIZE], check[HASH_SIZE], hash[HASH_SIZE];
    if (!shadow_read(u->name,old) || (getuid() && !authenticate(u)) ||
        !new_password(hash) || !start_update()) {
        puts("passwd: password unchanged");
        return 1;
    }
    int ok = shadow_read(u->name,check) && !strcmp(check,old) && shadow_set(u->name,hash);
    finish_update();
    forget(old,sizeof(old));
    forget(check,sizeof(check));
    forget(hash,sizeof(hash));
    puts(ok ? "Password updated" : "passwd: password unchanged");
    return !ok;
}
