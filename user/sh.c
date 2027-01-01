#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <cfos.h>
#include <rotation.h>
#include <clear.h>

#define LINE_MAX 512
#define HISTORY_MAX 16
#define TOKEN_MAX 512
#define ARG_MAX 16
#define SCRIPT_LIMIT (1024 * 1024)
#define KEY_ARROW_UP    0x8C
#define KEY_ARROW_DOWN  0x8D
#define KEY_ESCAPE      0x8E
#define KEY_ARROW_LEFT  0x8F
#define KEY_ARROW_RIGHT 0x90

static char root[CFOS_PATH_MAX] = "/";
static char cwd[CFOS_PATH_MAX] = "/";
static char home[CFOS_PATH_MAX];
static char login_name[32];
static char paths[ARG_MAX][CFOS_PATH_MAX];
static char *script_data;
static size_t script_len, script_pos;
static char operators[ARG_MAX];
static char *environment[17];
static int env_count;
static int last_status;
static char history[HISTORY_MAX][LINE_MAX];
static size_t history_count;

static void remember(const char *line) {
    if (history_count && !strcmp(history[history_count - 1], line)) return;
    if (history_count == HISTORY_MAX) {
        memmove(history, history + 1, (HISTORY_MAX - 1) * LINE_MAX);
        --history_count;
    }
    strcpy(history[history_count++], line);
}

static int clear_command(int count, char **args) {
    int mode = count > 2 ? 0 : clear_option(args[1]);
    if (!mode || mode == CLEAR_SHOW_HELP) {
        puts("Usage: " CLEAR_USAGE);
        puts(CLEAR_HELP);
        return mode ? 0 : 2;
    }
    if ((mode & CLEAR_SCREEN) &&
        __cfos_syscall(SYS_TTY_ROW, CF_TTY_CLEAR, 0, 0, 0, 0, 0)) {
        puts("clear: console unavailable");
        return 1;
    }
    if (mode & CLEAR_HISTORY) {
        memset(history, 0, sizeof(history));
        history_count = 0;
    }
    return 0;
}

static int identifier(char c, int first) {
    return c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (!first && c >= '0' && c <= '9');
}

static int env_index(const char *key, size_t n) {
    for (int i = 0; i < env_count; ++i)
        if (!strncmp(environment[i], key, n) && environment[i][n] == '=') return i;
    return env_count;
}

static int change_env(const char *arg, int remove) {
    size_t n = 0, bytes = 0;
    while (identifier(arg[n], n == 0)) ++n;
    if (!n || arg[n] != (remove ? '\0' : '=')) return 1;
    int i = env_index(arg, n);
    if (remove) {
        if (i != env_count) {
            free(environment[i]);
            environment[i] = environment[--env_count];
            environment[env_count] = NULL;
        }
        return 0;
    }
    if (i >= 16) return 1;
    for (int j = 0; j < env_count; ++j) if (j != i) bytes += strlen(environment[j]) + 1;
    if (bytes + strlen(arg) + 1 > 4096) return 1;
    char *value = strdup(arg);
    if (!value) return 1;
    free(environment[i]);
    environment[i] = value;
    if (i == env_count) ++env_count;
    return 0;
}

static int is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/* Resolve relative paths and remove '.'/'..' before the VFS sees them. */
static int normalize(const char *base, const char *arg, char *out, size_t cap) {
    char joined[CFOS_PATH_MAX * 2];
    size_t j = 0;
    if (arg[0] != '/') {
        size_t bl = strlen(base);
        if (bl + 1 >= sizeof(joined)) return 0;
        memcpy(joined, base, bl);
        j = bl;
        if (!j || joined[j - 1] != '/') joined[j++] = '/';
    }
    size_t al = strlen(arg);
    if (al >= sizeof(joined) - j) return 0;
    memcpy(joined + j, arg, al + 1);

    size_t used = 0;
    if (cap < 3) return 0;
    out[used++] = '/';
    const char *p = joined;
    while (*p) {
        while (*p == '/') ++p;
        const char *start = p;
        while (*p && *p != '/') ++p;
        size_t n = (size_t)(p - start);
        if (!n || (n == 1 && start[0] == '.')) continue;
        if (n == 2 && start[0] == '.' && start[1] == '.') {
            if (used > 1) {
                while (used > 1 && out[used - 1] != '/') --used;
                if (used > 1) --used;
            }
            continue;
        }
        if (used > 1) {
            if (used + 1 >= cap) return 0;
            out[used++] = '/';
        }
        if (used + n >= cap) return 0;
        memcpy(out + used, start, n);
        used += n;
    }
    out[used] = '\0';
    return 1;
}

static int join(const char *dir, const char *name, char *out, size_t cap) {
    size_t dl = strlen(dir), nl = strlen(name);
    int slash = dl && dir[dl - 1] != '/';
    if (dl + (size_t)slash + nl + 1 > cap) return 0;
    memcpy(out, dir, dl);
    if (slash) out[dl++] = '/';
    memcpy(out + dl, name, nl + 1);
    return 1;
}

static int tokenize(const char *line, char *buf, size_t cap,
                    char **argv, int max) {
    const char *p = line;
    size_t used = 0;
    int argc = 0;
    while (*p) {
        while (is_space(*p)) ++p;
        if (!*p) break;
        if (argc >= max) return -1;
        operators[argc] = 0;
        if (strchr("|<>&", *p)) {
            operators[argc] = *p++;
            if (operators[argc] == '>' && *p == '>') { operators[argc] = '+'; ++p; }
            argv[argc++] = NULL;
            continue;
        }
        argv[argc++] = buf + used;
        char quote = 0;
        while (*p && (quote || (!is_space(*p) && !strchr("|<>&", *p)))) {
            char c = *p++;
            if (!quote && (c == '\'' || c == '"')) {
                quote = c;
                continue;
            }
            if (quote && c == quote) {
                quote = 0;
                continue;
            }
            if (c == '$' && quote != '\'' && *p == '?') {
                ++p;
                int n = snprintf(buf+used,cap-used,"%u",(unsigned)last_status&255);
                if (n < 0 || (size_t)n >= cap-used) return -1;
                used += n;
                continue;
            }
            if (c == '$' && quote != '\'' && identifier(*p, 1)) {
                const char *key = p++;
                while (identifier(*p, 0)) ++p;
                size_t len = p - key;
                int i = env_index(key, len);
                if (i == env_count) continue;
                const char *value = environment[i] + len + 1;
                while (*value) {
                    if (used + 1 >= cap) return -1;
                    buf[used++] = *value++;
                }
                continue;
            }
            if (used + 1 >= cap) return -1;
            buf[used++] = c;
        }
        if (quote) return -2;
        if (used + 1 >= cap) return -1;
        buf[used++] = '\0';
    }
    argv[argc] = NULL;
    return argc;
}

static int is_dir(const char *path) {
    struct stat st;
    return !stat(path, &st) && st.st_type == CFOS_TYPE_DIR;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int is_fs_command(const char *cmd) {
    const char *base = base_name(cmd);
    return !strcmp(base, "ls") || !strcmp(base, "ls.elf") ||
           !strcmp(base, "cat") || !strcmp(base, "cat.elf") ||
           !strcmp(base, "mkdir") || !strcmp(base, "mkdir.elf") ||
           !strcmp(base, "rm") || !strcmp(base, "rm.elf");
}

static void print_help(void) {
    puts("CFOS shell commands:");
    puts("  help          show this help");
    puts("  sh -c 'CMD'   run a command; $? is the last status");
    puts("  export PATH=/system:/tmp   search absolute directories in order");
    puts("  pwd           print working directory");
    puts("  dmesg         show kernel log");
    puts("  " CLEAR_USAGE);
    puts("  " CLEAR_HELP "; Up/Down: recall commands");
    puts("  " ROTATE_USAGE "  toggle 180 or set clockwise angle");
    puts("  cd [path]     change working directory");
    puts("  exit [status] exit the shell");
    puts("  wait          wait for background commands");
    puts("  jobs          list background PIDs; kill PID: send SIGTERM");
    puts("  restrict PATH run with no helper elevation, network, JIT or child processes");
    puts("  export K=V    set $K; unset K removes it; env lists variables");
    puts("  cmd | cmd     pipe; < input, > output, >> append, & background");
    puts("External programs (in the directory containing sh.elf):");
    puts("  ls cat echo mkdir rm cp mv touch grep ps top free uname");
    puts("  net [dhcp]    show addresses or request a lease");
    puts("  ping HOST     send one echo request; resolve HOST: look up IPv4");
    puts("  cfe FILE [-kbp-vim]   edit text");
    puts("  cc [-run] FILE.c [args...]   compile and run in Ring 3");
    puts("  cc -c FILE.c [-o FILE.o]     compile an object");
    puts("  cc FILE.c|FILE.o ... -o app.elf [-I dir] [-L dir] [-lname]");
    puts("  ./app.elf [args...]          run a saved program");
}

static int resolve_fs_args(char **argv, int argc, int *new_argc) {
    if (!is_fs_command(argv[0])) return 1;
    if (!strcmp(base_name(argv[0]), "ls") || !strcmp(base_name(argv[0]), "ls.elf")) {
        if (argc == 1) {
            if (argc + 1 >= ARG_MAX) return 0;
            argv[argc++] = cwd;
            argv[argc] = NULL;
        }
    }
    int out = 0;
    for (int i = 0; i < argc; ++i) {
        if (i == 0) {
            argv[out++] = argv[i];
            continue;
        }
        if (!normalize(cwd, argv[i], paths[i], sizeof(paths[i]))) {
            printf("sh: path too long: %s\n", argv[i]);
            return 0;
        }
        argv[out++] = paths[i];
    }
    argv[out] = NULL;
    *new_argc = out;
    return 1;
}

static int file_exists(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

static int execute(char **argv, int argc) {
    if (!strcmp(argv[0], "pwd")) return puts(cwd) < 0;
    if (!strcmp(argv[0], "env")) {
        for (int i = 0; i < env_count; ++i) puts(environment[i]);
        return 0;
    }
    int n = argc;
    if (!resolve_fs_args(argv, argc, &n)) return 1;
    char candidate[CFOS_PATH_MAX];
    char command[CFOS_PATH_MAX];
    const char *cmd = argv[0];
    size_t cmd_len = strlen(cmd);
    if (cmd_len >= sizeof(command)) {
        puts("sh: command name too long");
        return 1;
    }
    memcpy(command, cmd, cmd_len + 1);
    int existed = 0;
    if (strchr(cmd, '/')) {
        if (!normalize(cwd, cmd, candidate, sizeof(candidate))) {
            printf("sh: path too long: %s\n", cmd);
            return 1;
        }
        if (file_exists(candidate)) existed = 1;
        argv[0] = candidate;
        execve(candidate, argv, environment);
    } else {
        int idx = env_index("PATH",4);
        const char *path = idx == env_count ? NULL : environment[idx]+5;
        char defaults[2*CFOS_PATH_MAX+2];
        if (!path) {
            if (!login_name[0] && strcmp(root,cwd))
                snprintf(defaults,sizeof defaults,"%s:%s",root,cwd);
            else strcpy(defaults,root);
            path = defaults;
        }
        char with_ext[CFOS_PATH_MAX];
        while (*path) {
            char dir[CFOS_PATH_MAX];
            size_t len = strcspn(path,":");
            const char *start = path;
            path += len;
            if (*path) ++path;
            if (!len || len >= sizeof dir || *start != '/') continue;
            memcpy(dir,start,len);
            dir[len] = 0;
            if (strlen(cmd) + 5 < sizeof(with_ext)) {
                memcpy(with_ext, cmd, strlen(cmd));
                strcpy(with_ext + strlen(cmd), ".elf");
                if (join(dir, with_ext, candidate, sizeof(candidate))) {
                    if (file_exists(candidate)) existed = 1;
                    argv[0] = candidate;
                    execve(candidate, argv, environment);
                }
            }
            if (join(dir, cmd, candidate, sizeof(candidate))) {
                if (file_exists(candidate)) existed = 1;
                argv[0] = candidate;
                execve(candidate, argv, environment);
            }
        }
    }
    printf("sh: %s: %s\n", command, existed ? "cannot execute" : "command not found");
    return existed ? 126 : 127;
}

typedef struct {
    char *args[ARG_MAX + 1];
    int argc, append;
    const char *in, *out;
} stage_t;

static int redirect(const char *path, int fd, int flags) {
    if (!path) return 1;
    int file = open(path, flags);
    if (file < 0) return 0;
    if (file == fd) return 1;
    int ok = !dup2(file, fd);
    close(file);
    return ok;
}

/* Start every stage before waiting. Only the next reader survives in the
 * parent, so early exit downstream reliably closes the last pipe reader. */
static int background[64], jobs;
static int reap(int block) {
    int status = 0;
    for (int i = 0; i < jobs;) {
        int code;
        int pid = waitpid(background[i], &code, block ? 0 : WNOHANG);
        if (!pid) { ++i; continue; }
        status = pid > 0 ? code & 255 : 1;
        background[i] = background[--jobs];
    }
    return status;
}

static int pipeline(char **argv, int count) {
    int children[ARG_MAX], used = 0, input = -1;
    int bg = operators[count-1] == '&';
    if (bg) --count;
    stage_t stages[ARG_MAX] = {0};
    int last = 0;
    for (int i = 0; i < count; ++i) {
        stage_t *s = &stages[last];
        char op = operators[i];
        if (!op) s->args[s->argc++] = argv[i];
        else if (op == '&') return 2;
        else if (op == '|') {
            if (!s->argc) return 2;
            ++last;
        } else {
            if (++i == count || operators[i]) return 2;
            if (op == '<') {
                if (s->in) return 2;
                s->in = argv[i];
            } else {
                if (s->out) return 2;
                s->out = argv[i];
                s->append = op == '+';
            }
        }
    }
    if (!stages[last].argc) return 2;
    if (bg && jobs + last + 1 > 64) return 1;
    if (bg && !stages[0].in) stages[0].in = "/dev/null";
    for (int i = 0; i <= last; ++i) {
        stage_t *s = &stages[i];
        int next[2] = {-1,-1};
        if (i < last && pipe(next)) goto fail;
        int child = fork();
        if (!child) {
            if (!i && !bg && login_name[0] && isatty(0)) {
                /* The child may run before its parent hands off the tty. */
                for (int tries = 0; tries < 64; ++tries) {
                    if (__cfos_syscall(SYS_TTY_FG,UINT64_MAX,0,0,0,0,0) == 1) break;
                    cfos_yield();
                }
            }
            if (input >= 0) {
                if (dup2(input, 0)) _exit(1);
                close(input);
            }
            if (next[1] >= 0) {
                close(next[0]);
                if (dup2(next[1], 1)) _exit(1);
                close(next[1]);
            }
            if (!redirect(s->in, 0, O_RDONLY) ||
                !redirect(s->out, 1, O_WRONLY | O_CREAT | (s->append ? O_APPEND : O_TRUNC))) {
                const char msg[] = "sh: redirection failed\n";
                write(2, msg, sizeof(msg)-1);
                _exit(1);
            }
            _exit(execute(s->args, s->argc));
        }
        if (input >= 0) close(input);
        if (next[1] >= 0) close(next[1]);
        input = next[0];
        if (child < 0) goto fail;
        children[used++] = child;
    }
    if (bg) {
        for (int i = 0; i < used; ++i) background[jobs++] = children[i];
        printf("[%d]\n", children[used-1]);
        return 0;
    }
    cfos_tty_fg(children[0]);
    long status = 0;
    for (int i = 0; i < used; ++i) status = cfos_wait(children[i]);
    cfos_tty_fg(0);
    return status < 0 ? 1 : status & 255;
fail:
    if (input >= 0) close(input);
    for (int i = 0; i < used; ++i) kill(children[i], CFOS_SIGKILL);
    for (int i = 0; i < used; ++i) cfos_wait(children[i]);
    return 1;
}

static int read_byte(int fd, char *c) {
    ssize_t n = read(fd, c, 1);
    if (n == 1) return 1;
    return n == 0 ? 0 : -1;
}

/* Read the whole script first so commands may modify the volume it lives on. */
static char *read_script(const char *path, size_t *out_len, int *error) {
    *error = 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        *error = 1;
        return NULL;
    }
    size_t cap = 4096, used = 0;
    char *buf = malloc(cap + 1);
    if (!buf) {
        close(fd);
        *error = 3;
        return NULL;
    }
    for (;;) {
        if (used == cap) {
            if (cap >= SCRIPT_LIMIT) {
                char probe;
                ssize_t n = read(fd, &probe, 1);
                if (n < 0) {
                    free(buf);
                    close(fd);
                    *error = 2;
                    return NULL;
                }
                if (n > 0) {
                    free(buf);
                    close(fd);
                    *error = 4;
                    return NULL;
                }
                break;
            }
            size_t next_cap = cap * 2;
            if (next_cap > SCRIPT_LIMIT || next_cap < cap) next_cap = SCRIPT_LIMIT;
            char *next = realloc(buf, next_cap + 1);
            if (!next) {
                free(buf);
                close(fd);
                *error = 3;
                return NULL;
            }
            buf = next;
            cap = next_cap;
        }
        ssize_t n = read(fd, buf + used, cap - used);
        if (n < 0) {
            free(buf);
            close(fd);
            *error = 2;
            return NULL;
        }
        if (!n) break;
        used += (size_t)n;
    }
    close(fd);
    buf[used] = '\0';
    *out_len = used;
    return buf;
}

/* Returns 1 for a line, 0 for EOF, -1 for an overlong line. */
static int read_script_line(char *line, size_t cap) {
    if (script_pos >= script_len) return 0;
    size_t len = 0;
    int too_long = 0;
    while (script_pos < script_len) {
        char c = script_data[script_pos++];
        if (c == '\r') continue;
        if (c == '\n') break;
        if (len + 1 < cap) line[len++] = c;
        else too_long = 1;
    }
    if (too_long) return -1;
    line[len] = '\0';
    return 1;
}

static void print_editing_suffix(const char *line, size_t cursor, size_t len) {
    for (size_t i = cursor; i < len; ++i) putchar(line[i]);
}

/* Returns 1 for a line, 0 for EOF, -1 for input error, 2 for ctrl-C. */
static int read_line(int fd, int interactive, char *line, size_t cap) {
    size_t len = 0, cursor = 0;
    size_t index = history_count;
    char draft[LINE_MAX];
    if (interactive && login_name[0])
        printf("%s@coreforge:%s%c ",login_name,!strcmp(home,cwd) ? "~" : cwd,geteuid() ? '$' : '#');
    else if (interactive) printf("cfos:%s$ ", cwd);
    for (;;) {
        char c;
        int r = read_byte(fd, &c);
        if (r < 0) {
            if (interactive && len) putchar('\n');
            return -1;
        }
        if (!r) {
            if (interactive && len) {
                putchar('\n');
                line[len] = '\0';
                return 1;
            }
            return 0;
        }
        if (c == '\r' || c == '\n') {
            if (interactive) putchar('\n');
            line[len] = '\0';
            return 1;
        }
        if (c == '\b' || c == 127) {
            if (cursor) {
                --cursor;
                for (size_t i = cursor; i + 1 < len; ++i) line[i] = line[i + 1];
                --len;
                if (interactive) {
                    putchar('\b');
                    print_editing_suffix(line, cursor, len);
                    putchar(' ');
                    size_t back = len - cursor + 1;
                    while (back--) putchar('\b');
                }
            }
            continue;
        }
        if (c == 3) {
            if (interactive) printf("^C\n");
            len = cursor = 0;
            if (interactive) return 2;
            continue;
        }
        if (c == 4) {
            if (!len) return 0;
            continue;
        }
        unsigned char uc = (unsigned char)c;
        if (interactive && (uc == KEY_ARROW_UP || uc == KEY_ARROW_DOWN)) {
            if (uc == KEY_ARROW_UP) {
                if (!index) continue;
                if (index == history_count) {
                    memcpy(draft, line, len);
                    draft[len] = '\0';
                }
                --index;
            } else {
                if (index == history_count) continue;
                ++index;
            }
            /* Backspace erases a cell. First advance to the old line end. */
            print_editing_suffix(line, cursor, len);
            while (len) { putchar('\b'); --len; }
            strcpy(line, index == history_count ? draft : history[index]);
            cursor = len = strlen(line);
            print_editing_suffix(line, 0, len);
            continue;
        }
        if (uc == KEY_ARROW_LEFT) {
            if (cursor) {
                --cursor;
                if (interactive) putchar('\b');
            }
            continue;
        }
        if (uc == KEY_ARROW_RIGHT) {
            if (cursor < len) {
                if (interactive) putchar(line[cursor]);
                ++cursor;
            }
            continue;
        }
        if (uc < 32 || uc > 126) continue;
        if (len + 1 >= cap) continue;
        if (cursor < len) {
            for (size_t i = len; i > cursor; --i) line[i] = line[i - 1];
        }
        line[cursor++] = c;
        ++len;
        if (interactive) {
            print_editing_suffix(line, cursor - 1, len);
            size_t back = len - cursor;
            while (back--) putchar('\b');
        }
    }
}

int main(int argc, char **argv, char **envp) {
    for (int i = 0; envp && envp[i]; ++i) change_env(envp[i], 0);
    if (argc < 1 || !argv || !argv[0]) return 1;
    const char *self = argv[0];
    const char *slash = strrchr(self, '/');
    if (slash && slash != self) {
        size_t n = (size_t)(slash - self);
        if (n >= sizeof(root)) return 1;
        memcpy(root, self, n);
        root[n] = '\0';
    } else {
        strcpy(root, "/");
    }
    strcpy(home,root);
    for (int i = 0; envp && envp[i]; ++i) {
        if (!strncmp(envp[i],"HOME=/",6) && strlen(envp[i]+5) < sizeof(home))
            strcpy(home,envp[i]+5);
        if (!strncmp(envp[i],"USER=",5) && strlen(envp[i]+5) < sizeof(login_name))
            strcpy(login_name,envp[i]+5);
    }
    if (chdir(home) || !getcwd(cwd, sizeof(cwd))) return 1;

    int input = 0;
    int interactive = 1;
    if (argc >= 2 && !strcmp(argv[1],"-c")) {
        if (argc != 3) { puts("usage: sh -c COMMAND"); return 2; }
        script_data = strdup(argv[2]);
        if (!script_data) return 1;
        script_len = strlen(script_data);
        interactive = 0;
    } else if (argc >= 2 && argv[1] && argv[1][0]) {
        int error = 0;
        script_data = read_script(argv[1], &script_len, &error);
        if (!script_data) {
            const char *why = "cannot open";
            if (error == 2) why = "cannot read";
            else if (error == 3) why = "out of memory reading";
            else if (error == 4) why = "script too large:";
            printf("sh: %s %s\n", why, argv[1]);
            return 1;
        }
        interactive = 0;
    }

    char line[LINE_MAX], token_buf[TOKEN_MAX];
    char *cmd[ARG_MAX + 1];
    for (;;) {
        reap(0);
        int r = interactive ? read_line(input, 1, line, sizeof(line))
                            : read_script_line(line, sizeof(line));
        if (r == 0) break;
        if (r == 2) continue;
        if (r < 0) {
            if (interactive) puts("sh: input error");
            else puts("sh: script line too long");
            last_status = 1;
            if (interactive) break;
            continue;
        }
        int count = tokenize(line, token_buf, sizeof(token_buf), cmd, ARG_MAX);
        if (count == 0) continue;
        if (interactive) remember(line);
        if (count < 0) {
            puts(count == -2 ? "sh: unmatched quote" : "sh: line too long");
            last_status = 2;
            continue;
        }
        int special = 0;
        for (int i = 0; i < count; ++i) if (operators[i]) special = 1;
        if (special) {
            last_status = pipeline(cmd, count);
        } else if (!strcmp(cmd[0], "wait")) {
            last_status = reap(1);
        } else if (!strcmp(cmd[0], "jobs")) {
            for (int i = 0; i < jobs; ++i) printf("%d running\n",background[i]);
            last_status = 0;
        } else if (!strcmp(cmd[0], "kill")) {
            char *end = NULL;
            long pid = count == 2 ? strtol(cmd[1],&end,10) : 0;
            last_status = pid <= 0 || pid > INT32_MAX || *end || kill(pid,CFOS_SIGTERM);
            if (last_status) puts("kill: expected an accessible PID");
        } else if (!strcmp(cmd[0], "clear")) {
            last_status = clear_command(count, cmd);
        } else if (!strcmp(cmd[0], "export") || !strcmp(cmd[0], "unset")) {
            last_status = count != 2 || change_env(cmd[1], !strcmp(cmd[0], "unset"));
        } else if (!strcmp(cmd[0], "rotate")) {
            uint32_t angle;
            if (count > 2 || !parse_rotation(count == 2 ? cmd[1] : NULL, &angle)) {
                puts("Usage: " ROTATE_USAGE);
                last_status = 2;
            } else {
                last_status = __cfos_syscall(SYS_TTY_ROW, CF_TTY_ROTATE, angle, 0, 0, 0, 0) != 0;
                if (last_status) puts("rotate: console unavailable");
            }
        } else if (!strcmp(cmd[0], "help")) {
            print_help();
            last_status = 0;
        } else if (!strcmp(cmd[0], "pwd")) {
            puts(cwd);
            last_status = 0;
        } else if (!strcmp(cmd[0], "cd")) {
            const char *target = count > 1 ? cmd[1] : home;
            char resolved[CFOS_PATH_MAX];
            if (!normalize(cwd, target, resolved, sizeof(resolved)) || !is_dir(resolved) ||
                chdir(resolved) || !getcwd(cwd, sizeof(cwd))) {
                printf("sh: cd: %s: no such directory\n", target);
                last_status = 1;
            } else {
                last_status = 0;
            }
        } else if (!strcmp(cmd[0], "exit")) {
            int code = last_status & 255;
            if (count > 1) {
                char *end = NULL;
                long value = strtol(cmd[1], &end, 10);
                if (!cmd[1][0] || !end || *end) {
                    puts("sh: exit: numeric argument required");
                    code = 2;
                } else {
                    code = (int)(value & 255);
                }
            }
            if (script_data) free(script_data);
            return code;
        } else {
            last_status = pipeline(cmd, count);
        }
    }
    if (script_data) free(script_data);
    return last_status;
}
