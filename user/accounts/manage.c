#include "session.h"
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>

/* Preserve disabled records as UID reservations, including their home
 * directories. Never give a new account ownership of leftover data. */
static int save_users(database_t *db) {
    static char data[DB_SIZE];
    size_t pos = 0;
    for (unsigned i = 0; i < db->count; ++i) {
        account_t *u = db->users+i;
        int n = snprintf(data+pos,sizeof(data)-pos,"%s:%s:%u:%u::%s:/sh.elf\n",
                         u->name,u->disabled ? "!" : "x",u->uid,u->gid,u->home);
        if (n < 0 || (size_t)n >= sizeof(data)-pos) return 0;
        pos += n;
    }
    return save_text("/etc/passwd",data);
}

static int update(database_t *db, const char *name, const char *hash) {
    if (!load_accounts(db)) return 0;
    account_t *u = by_name(db,name);
    if (!hash) {
        if (!u || !u->uid || u->disabled) return 0;
        u->disabled = 1;
        return save_users(db) && shadow_set(name,"!");
    }
    if (u || db->count == ACCOUNT_MAX || !group_by_id(db,100)) return 0;
    unsigned uid = 1000;
    while (by_id(db,uid)) ++uid;
    u = &db->users[db->count++];
    u->uid = uid;
    u->gid = 100;
    strcpy(u->name,name);
    snprintf(u->home,sizeof(u->home),"/home/%s",name);
    umask(0077);
    if (!mkdir(u->home,0700)) {
        if (chown(u->home,uid,u->gid) == 0 && shadow_set(name,hash) && save_users(db)) return 1;
        rmdir(u->home);
    }
    return 0;
}

int main(int argc, char **argv) {
    static database_t db;
    if (getuid() || geteuid() || argc != 2 || !valid_name(argv[1])) {
        puts("useradd/userdel: root and a valid account name required");
        return 1;
    }
    const char *base = strrchr(argv[0],'/');
    int add = !strcmp(base ? base+1 : argv[0],"useradd.elf");
    if (!load_accounts(&db) || (add && by_name(&db,argv[1]))) {
        puts("Account unavailable");
        return 1;
    }
    char hash[HASH_SIZE];
    if ((add && !new_password(hash)) || !start_update()) {
        puts("Account update cancelled");
        return 1;
    }
    int ok = update(&db,argv[1],add ? hash : NULL);
    finish_update();
    forget(hash,sizeof(hash));
    puts(ok ? (add ? "Account created" : "Account disabled; home retained") : "Account update failed");
    return !ok;
}
