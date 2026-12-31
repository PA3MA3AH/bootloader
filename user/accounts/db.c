#include "db.h"
#include <string.h>

int valid_name(const char *s) {
    if (!s || !*s) return 0;
    for (unsigned i = 0; s[i]; ++i) {
        char c = s[i];
        if (i >= ACCOUNT_NAME-1 || !((c >= 'a' && c <= 'z') || c == '_' ||
            (i && (c == '-' || (c >= '0' && c <= '9'))))) return 0;
    }
    return 1;
}

account_t *by_name(database_t *db, const char *name) {
    for (unsigned i = 0; i < db->count; ++i)
        if (!strcmp(name,db->users[i].name)) return db->users+i;
    return NULL;
}
account_t *by_id(database_t *db, uint32_t uid) {
    for (unsigned i = 0; i < db->count; ++i)
        if (uid == db->users[i].uid) return db->users+i;
    return NULL;
}
group_t *group_by_id(database_t *db, uint32_t gid) {
    for (unsigned i = 0; i < db->group_count; ++i)
        if (gid == db->groups[i].gid) return db->groups+i;
    return NULL;
}

static int number(const char *s, uint32_t *out) {
    if (!*s) return 0;
    uint64_t n = 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 0;
        n = n*10 + (*s-'0');
        if (n >= UINT32_MAX) return 0;
    }
    *out = n;
    return 1;
}

static int fields(char **p, char **f, int count) {
    for (int i = 0; i < count; ++i) {
        f[i] = *p;
        while (**p && **p != '\n' && **p != ':') ++*p;
        if (**p != (i == count-1 ? '\n' : ':')) return 0;
        *(*p)++ = 0;
    }
    return 1;
}

int parse_accounts(database_t *db, char *passwd, char *group) {
    memset(db,0,sizeof(*db));
    char *f[7];
    while (*passwd) {
        if (db->count == ACCOUNT_MAX || !fields(&passwd,f,7)) return 0;
        account_t *u = db->users+db->count;
        if (!valid_name(f[0]) || by_name(db,f[0]) || !number(f[2],&u->uid) ||
            by_id(db,u->uid) || !number(f[3],&u->gid) || strcmp(f[6],"/sh.elf") ||
            (strcmp(f[1],"x") && strcmp(f[1],"!"))) return 0;
        strcpy(u->name,f[0]);
        u->disabled = f[1][0] == '!';
        if (!u->uid) {
            if (strcmp(u->name,"root") || u->gid || u->disabled) return 0;
            strcpy(u->home,"/root");
        } else {
            if (!strcmp(u->name,"root")) return 0;
            strcpy(u->home,"/home/");
            strcat(u->home,u->name);
        }
        if (strcmp(f[5],u->home)) return 0;
        ++db->count;
    }
    while (*group) {
        if (db->group_count == ACCOUNT_MAX || !fields(&group,f,4)) return 0;
        group_t *g = db->groups+db->group_count;
        if (!valid_name(f[0]) || strcmp(f[1],"x") || !number(f[2],&g->gid) ||
            group_by_id(db,g->gid)) return 0;
        for (unsigned i = 0; i < db->group_count; ++i)
            if (!strcmp(db->groups[i].name,f[0])) return 0;
        strcpy(g->name,f[0]);
        ++db->group_count;
        for (char *p = f[3]; *p;) {
            char *end = strchr(p,',');
            if (end) *end++ = 0;
            account_t *u = by_name(db,p);
            if (!u || u->ngroups == GROUPS_MAX || (end && !*end)) return 0;
            for (unsigned i = 0; i < u->ngroups; ++i) if (u->groups[i] == g->gid) return 0;
            if (u->gid != g->gid) u->groups[u->ngroups++] = g->gid;
            if (!end) break;
            p = end;
        }
    }
    for (unsigned i = 0; i < db->count; ++i)
        if (!group_by_id(db,db->users[i].gid)) return 0;
    return by_id(db,0) != NULL;
}
