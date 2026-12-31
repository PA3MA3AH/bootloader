#include "session.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(void) {
    static database_t db;
    char name[ACCOUNT_NAME], hash[HASH_SIZE];
    if (getuid() || geteuid() || cfos_tty_fg(getpid()) || !load_accounts(&db) ||
        !shadow_read("root",hash)) {
        puts("login: cannot load trusted account files");
        return 1;
    }
    if (!strcmp(hash,"setup")) {
        puts("CoreForge: set the initial root password.");
        if (!new_password(hash) || !shadow_set("root",hash)) {
            puts("login: root password setup failed");
            return 1;
        }
    }
    forget(hash,sizeof(hash));
    if (!read_line("login: ",name,sizeof(name),0)) return 1;
    account_t *u = by_name(&db,name);
    if (!authenticate(u)) {
        puts("Login incorrect");
        return 1;
    }
    return enter_shell(u);
}
