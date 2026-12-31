#ifndef CFOS_ACCOUNTS_H
#define CFOS_ACCOUNTS_H
#include <stdint.h>

#define ACCOUNT_MAX 32
#define ACCOUNT_NAME 32
#define DB_SIZE 8192
#define GROUPS_MAX 16
typedef struct {
    char name[ACCOUNT_NAME], home[ACCOUNT_NAME+8];
    uint32_t uid, gid, groups[GROUPS_MAX];
    unsigned ngroups;
    int disabled;
} account_t;
typedef struct {
    char name[ACCOUNT_NAME];
    uint32_t gid;
} group_t;
typedef struct {
    account_t users[ACCOUNT_MAX];
    group_t groups[ACCOUNT_MAX];
    unsigned count, group_count;
} database_t;

int valid_name(const char *s);
account_t *by_name(database_t *db, const char *name);
account_t *by_id(database_t *db, uint32_t uid);
group_t *group_by_id(database_t *db, uint32_t gid);
int parse_accounts(database_t *db, char *passwd, char *group);
int load_accounts(database_t *db);
int load_text(const char *path, char data[DB_SIZE], int secret);
int save_text(const char *path, const char *data);
#endif
