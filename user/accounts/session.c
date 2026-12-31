#include "session.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <fcntl.h>

int start_update(void) {
    int fd = open("/etc/.accounts-lock",O_CREAT|O_EXCL|O_WRONLY);
    return fd >= 0 && !close(fd);
}
void finish_update(void) { unlink("/etc/.accounts-lock"); }

int read_line(const char *prompt, char *out, unsigned size, int hidden) {
    if (!isatty(0) || !isatty(1) || printf("%s",prompt) < 0) return 0;
    unsigned n = 0;
    int overflow = 0;
    for (;;) {
        char ch;
        if (read(0,&ch,1) != 1) return 0;
        if (ch == '\r' || ch == '\n') break;
        if (ch == '\b' && n) {
            out[--n] = 0;
            if (!hidden) printf("\b \b");
        } else if (ch >= 32 && ch <= 126) {
            if (n+1 >= size) { overflow = 1; continue; }
            out[n++] = ch;
            if (!hidden) putchar(ch);
        }
    }
    putchar('\n');
    out[n] = 0;
    return n && !overflow;
}

int new_password(char hash[HASH_SIZE]) {
    char first[PASS_MAX+1], second[PASS_MAX+1];
    int ok = read_line("New password (12-128 characters): ",first,sizeof(first),1) &&
             read_line("Repeat password: ",second,sizeof(second),1) &&
             strlen(first) >= 12 && !strcmp(first,second) && hash_password(first,hash);
    forget(first,sizeof(first));
    forget(second,sizeof(second));
    return ok;
}

/* Shadow is private, root-owned and never passed through argv or envp. */
static int shadow(const char *name, char *out, const char *replacement) {
    static char data[DB_SIZE], updated[DB_SIZE];
    int ok = 0, found = 0;
    if (!valid_name(name) || !load_text("/etc/shadow",data,1)) goto done;
    size_t used = 0;
    for (char *p = data; *p;) {
        char *end = strchr(p,'\n');
        if (!end) goto done;
        *end++ = 0;
        char *value = strchr(p,':');
        if (!value) goto done;
        *value++ = 0;
        if (!valid_name(p) || !*value || strchr(value,':') || strlen(value) >= HASH_SIZE) goto done;
        if (!strcmp(name,p)) {
            if (found) goto done;
            found = 1;
            if (out) strcpy(out,value);
            p = end;
            continue;
        }
        int n = snprintf(updated+used,sizeof(updated)-used,"%s:%s\n",p,value);
        if (n < 0 || (size_t)n >= sizeof(updated)-used) goto done;
        used += n;
        p = end;
    }
    if (!replacement) { ok = found; goto done; }
    int n = snprintf(updated+used,sizeof(updated)-used,"%s:%s\n",name,replacement);
    if (n > 0 && (size_t)n < sizeof(updated)-used) ok = save_text("/etc/shadow",updated);
done:
    forget(data,sizeof(data));
    forget(updated,sizeof(updated));
    return ok;
}
int shadow_read(const char *name, char hash[HASH_SIZE]) { return shadow(name,hash,NULL); }
int shadow_set(const char *name, const char *hash) { return shadow(name,NULL,hash); }

int authenticate(account_t *u) {
    char pass[PASS_MAX+1], hash[HASH_SIZE];
    int known = u && !u->disabled && shadow_read(u->name,hash);
    if (!known) strcpy(hash,"argon2id-v19-m19456-t2-p1$00000000000000000000000000000000$"
                            "0000000000000000000000000000000000000000000000000000000000000000");
    int ok = read_line("Password: ",pass,sizeof(pass),1) && verify_password(pass,hash) && known;
    forget(pass,sizeof(pass));
    forget(hash,sizeof(hash));
    if (!ok) cfos_sleep(1000);
    return ok;
}

int enter_shell(account_t *u) {
    struct stat st;
    if (stat(u->home,&st) || st.st_type != CFOS_TYPE_DIR || st.st_uid != u->uid ||
        (st.st_mode & 0077) || !(st.st_mode & 0100)) {
        puts("login: missing or unsafe home directory");
        return 1;
    }
    char user[64], home[64];
    snprintf(user,sizeof(user),"USER=%s",u->name);
    snprintf(home,sizeof(home),"HOME=%s",u->home);
    char *args[] = {"/sh.elf",NULL};
    char *env[] = {user,home,"SHELL=/sh.elf",NULL};
    for (int fd = 3; fd < 32; ++fd) close(fd);
    umask(0077);
    if (setgroups(u->ngroups,u->groups) || setgid(u->gid) || setuid(u->uid) ||
        geteuid() != u->uid || getuid() != u->uid || chdir(u->home)) return 1;
    execve(args[0],args,env);
    return 1;
}
