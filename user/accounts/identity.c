#include "db.h"
#include <stdio.h>
#include <unistd.h>
#include <string.h>

int main(int argc, char **argv) {
    static database_t db;
    if (argc != 1 || !load_accounts(&db)) return 1;
    account_t *u = by_id(&db,geteuid());
    const char *name = strrchr(argv[0],'/');
    name = name ? name+1 : argv[0];
    if (!strcmp(name,"whoami.elf")) {
        if (!u || u->disabled) return 1;
        puts(u->name);
        return 0;
    }
    group_t *g = group_by_id(&db,getegid());
    gid_t groups[GROUPS_MAX];
    int n = getgroups(GROUPS_MAX,groups);
    if (n < 0) return 1;
    printf("uid=%u(%s) gid=%u(%s) groups=%u",geteuid(),u ? u->name : "?",
           getegid(),g ? g->name : "?",getegid());
    for (int i = 0; i < n; ++i) printf(",%u",groups[i]);
    putchar('\n');
    return 0;
}
