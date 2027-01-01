#include "check.h"
#include "../kernel/shell.h"

#include "../kernel/pmm.h"
#include "../kernel/kheap.h"
#include "../kernel/vfs.h"
#include "../kernel/process.h"

extern void __real_console_write_len(CONSOLE *, const char *, uint32_t);
void __wrap_console_write_len(CONSOLE *con, const char *s, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) outb(0xe9, s[i]);
    __real_console_write_len(con, s, n);
}

static unsigned execute(const char *const *args) {
    int n = 0;
    while (args[n]) ++n;
    uint32_t child = process_spawn_argv(args[0], args, n), status;
    CHECK(child && process_wait(child, &status));
    return status;
}
#define RUN(...) execute((const char *const[]){__VA_ARGS__, NULL})
#define CC(...) RUN("/cc.elf", __VA_ARGS__)

static void put(const char *path, const void *s, unsigned n) {
    int fd = vfs_open(path, VFS_O_WRONLY | VFS_O_CREAT | VFS_O_TRUNC);
    CHECK(fd >= 0 && vfs_write(fd, s, n) == n && vfs_close(fd));
}
#define source(path, text) put(path, text, sizeof(text)-1)

static void check_elf(const char *path, unsigned type) {
    unsigned char h[64];
    int fd = vfs_open(path, VFS_O_RDONLY);
    CHECK(fd >= 0 && vfs_read(fd, h, sizeof h) == sizeof h && vfs_close(fd));
    CHECK(h[0] == 127 && h[1]=='E' && h[2]=='L' && h[3]=='F' && h[4]==2);
    CHECK(h[16] == type && !h[17] && h[18] == 62 && !h[19]);
}

static void check_exit_record(void) {
    char bytes[12];
    int fd = vfs_open("/tmp/at-exit", VFS_O_RDONLY);
    CHECK(fd >= 0 && vfs_read(fd, bytes, sizeof bytes) == 11 && vfs_close(fd));
    for (unsigned i = 0; i < 11; ++i) CHECK(bytes[i] == "secondfirst"[i]);
    CHECK(vfs_unlink("/tmp/at-exit"));
}

static void standalone(void) {
    source("/tmp/add.c","static int base=40; static int *ref=&base;"
           "int add(int n){return *ref+n;}\n");
    CHECK(!CC("-shared","/tmp/add.c","-o","/tmp/add.so"));
    check_elf("/tmp/add.so",3);
    source("/tmp/load.c","#include <dlfcn.h>\n#include <stdio.h>\n"
           "int main(void){if(dlopen(\"/tmp/load.c\",RTLD_NOW)||!dlerror())return 2;"
           "for(int i=0;i<16;++i){void *h=dlopen(\"/tmp/add.so\",RTLD_NOW);"
           "if(!h){puts(dlerror());return 3;}"
           "if(dlsym(h,\"missing\")||!dlerror()||dlerror())return 4;"
           "int (*f)(int)=dlsym(h,\"add\");if(!f){puts(dlerror());return 5;}"
           "if(f(2)!=42||dlclose(h)||!dlclose(h))return 6;}"
           "puts(\"PASS: guest cc -shared, ELF64 relocations, dlsym and repeated dlclose\");return 0;}");
    CHECK(!CC("/tmp/load.c","-o","/tmp/load.elf"));
    CHECK(!RUN("/tmp/load.elf"));
    CHECK(vfs_unlink("/tmp/add.c") && vfs_unlink("/tmp/add.so") &&
          vfs_unlink("/tmp/load.c") && vfs_unlink("/tmp/load.elf"));
    CHECK(!CC("/sd0p1/libc.c"));
    check_exit_record();
    CHECK(!CC("-run", "/sd0p1/libc.c"));
    check_exit_record();
    CHECK(!CC("/sd0p1/libc.c", "-o", "/tmp/libc.elf"));
    CHECK(!RUN("/tmp/libc.elf"));
    check_exit_record();
    CHECK(vfs_unlink("/tmp/libc.elf"));
    CHECK(!CC("-c", "/sd0p1/hello.c", "-o", "/sd0p1/hello.o"));
    check_elf("/sd0p1/hello.o", 1);
    CHECK(!process_spawn("/sd0p1/hello.o"));
    CHECK(!CC("/sd0p1/hello.o", "-o", "/sd0p1/hello.elf"));
    check_elf("/sd0p1/hello.elf", 2);
    CHECK(!RUN("/sd0p1/hello.elf"));
    source("/tmp/main.c",
        "#include <greet.h>\n#include <stdlib.h>\n#include <stdio.h>\n"
        "#include <string.h>\n#include <unistd.h>\n"
        "extern int calc(int); static int bss[2048]; static int x=5; static int *ref=&x;\n"
        "int main(int argc,char **argv){char *p=malloc(32);"
        "if(!p || argc!=2 || strcmp(argv[1],\"abc\") || bss[2047] || getpid()<=0)return 9;"
        "bss[2047]=*ref; snprintf(p,32,\"%s:%d\",GREETING,bss[2047]); puts(p);free(p);"
        "return calc(bss[2047]);}\n");
    source("/tmp/calc.c",
        "#include <math.h>\n#include <stdarg.h>\nextern int answer(int);"
        "static int sum(int n,...){va_list ap;va_start(ap,n);int s=va_arg(ap,double);"
        "while(n--)s+=va_arg(ap,int);va_end(ap);return s;}"
        "int calc(int x){return answer(sum(7,sqrt(x*x),1,2,3,4,3,2,1));}\n");
    CHECK(!CC("-I/sd0p1", "/tmp/main.c", "/tmp/calc.c", "-L", "/sd0p1",
              "-lans", "-lm", "-o", "/tmp/app.elf"));
    CHECK(RUN("/tmp/app.elf", "abc") == 42);
    CHECK(!CC("-c", "-I", "/sd0p1", "/tmp/main.c", "-o/tmp/main.o"));
    CHECK(!CC("-c", "/tmp/calc.c", "-o", "/tmp/calc.o"));
    CHECK(!CC("/tmp/main.o", "/tmp/calc.o", "-L/sd0p1", "-l", "ans", "-lm",
              "-o", "/tmp/app.elf"));
    CHECK(CC("/tmp/main.o", "-o", "/tmp/app.elf") == 1);
    CHECK(CC("/tmp/main.o", "-lmissing", "-o", "/tmp/app.elf") == 1);
    CHECK(CC("-c", "/sd0p1/hello.c", "-o", "/sd0p1/HELLO.C") == 1);
    unsigned char truncated[64];
    int fd = vfs_open("/tmp/main.o", VFS_O_RDONLY);
    CHECK(fd >= 0 && vfs_read(fd, truncated, sizeof truncated) == sizeof truncated && vfs_close(fd));
    put("/tmp/bad.o", truncated, sizeof truncated);
    CHECK(CC("/tmp/bad.o", "-o", "/tmp/app.elf") == 1);
    source("/tmp/bad.a", "!<arch>\n/               0           0     0     0       4         `\n"
                         "\xff\xff\xff\xff");
    CHECK(CC("/tmp/bad.a", "-o", "/tmp/app.elf") == 1);
    CHECK(vfs_unlink("/tmp/bad.a") && vfs_unlink("/tmp/bad.o"));
    source("/tmp/main.c", "int main(void){return ; + ;}");
    CHECK(CC("/tmp/main.c", "-o", "/tmp/app.elf") == 1);
    CHECK(vfs_unlink("/tmp/main.o") && vfs_unlink("/tmp/calc.o"));
    CHECK(vfs_unlink("/tmp/main.c") && vfs_unlink("/tmp/calc.c"));
    source("/tmp/args.c", "int main(int n,char **v){return n==2 && v[1][0]=='-' ? 37 : 1;}");
    CHECK(CC("-run", "/tmp/args.c", "-o") == 37);
    CHECK(vfs_unlink("/tmp/args.c"));
    CHECK(RUN("/tmp/app.elf", "abc") == 42);
    CHECK(vfs_unlink("/tmp/app.elf"));
}

void __wrap_syscall_init(void) {
    __real_syscall_init();
    CONSOLE con = {.cols = 80, .rows = 25};
    SHELL sh = {.con = &con, .input = "cc /sd0p1 hello.c"};
    uint64_t before = pmm_free_pages();
    KHEAP_STATS start, end;
    kheap_get_stats(&start);
    vfs_stat_t st;
    CHECK(vfs_stat("/sd2p1/cc.elf", &st) && !vfs_stat("/sd0p1/cc.elf", &st));
    CHECK(vfs_stat("/sd2p1/cfe.elf", &st) && !vfs_stat("/hello.c", &st));
    const char *args[] = {"/cc.elf", "/sd0p1", "hello.c", NULL};
    uint32_t child = process_spawn_argv(args[0], args, 3), status;
    CHECK(child && process_wait(child, &status) && !status);
    CHECK(shell_tcc_dispatch(&sh) == 0);
    sh.input[3] = ' ';
    CHECK(shell_tcc_dispatch(&sh) == 0);
    CHECK(before == pmm_free_pages());
    standalone();
    CHECK(before == pmm_free_pages());
    kheap_get_stats(&end);
    CHECK(start.free_bytes == end.free_bytes && start.used_bytes == end.used_bytes &&
          start.allocation_count == end.allocation_count && start.free_block_count == end.free_block_count);
    finish("PASS: Ring 3 cc, FAT32 .o, standalone ELF64, argv, BSS, libc, -I/-L/-l and libm\n", 16);
}
