#ifndef CFOS_PASSWORD_H
#define CFOS_PASSWORD_H
#define PASS_MAX 128
#define HASH_SIZE 144
int hash_password(const char *password, char hash[HASH_SIZE]);
int verify_password(const char *password, const char *hash);
void forget(void *buf, unsigned size);
#endif
