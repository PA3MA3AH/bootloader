#ifndef CFOS_SESSION_H
#define CFOS_SESSION_H
#include "db.h"
#include "password.h"
int read_line(const char *prompt, char *out, unsigned size, int hidden);
int new_password(char hash[HASH_SIZE]);
int shadow_read(const char *name, char hash[HASH_SIZE]);
int shadow_set(const char *name, const char *hash);
int authenticate(account_t *u);
int enter_shell(account_t *u);
int start_update(void);
void finish_update(void);
#endif
