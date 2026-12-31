#include "../user/accounts/db.h"
#include "../user/accounts/password.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>

static database_t db;
static int parse(const char *extra, const char *group) {
    char p[512] = "root:x:0:0::/root:/sh.elf\n";
    char g[512] = "root:x:0:\nusers:x:100:\n";
    strcat(p,extra);
    strcat(g,group);
    return parse_accounts(&db,p,g);
}
int main(void) {
    assert(parse("test:x:1001:100::/home/test:/sh.elf\n","dev:x:123:test\n"));
    account_t *u = by_id(&db,1001);
    assert(u && u == by_name(&db,"test") && u->ngroups == 1 && u->groups[0] == 123);
    assert(!parse("dup:x:0:0::/root:/sh.elf\n",""));
    assert(!parse("root:x:2:100::/home/root:/sh.elf\n",""));
    assert(!parse("test:x:1:100::/root:/sh.elf\n",""));
    assert(!parse("test:x:1:222::/home/test:/sh.elf\n",""));
    assert(!parse("test:x:4294967296:100::/home/test:/sh.elf\n",""));
    assert(!parse("","dev:x:123:none\n"));
    assert(!parse("","dev:x:0:\n"));
    assert(!valid_name("../etc") && !valid_name("a:b") && !valid_name(""));
    puts("PASS: account files, group membership, malformed entries and duplicate IDs");
    /* Reference output from libargon2, salt "0123456789abcdef". */
    const char *hash = "argon2id-v19-m19456-t2-p1$30313233343536373839616263646566$"
                       "0878ed8cc76d64e98c1d146d7913446f382c7f7ce49892b055ccaead269e9fbc";
    assert(verify_password("test password",hash));
    assert(!verify_password("wrong",hash) && !verify_password("test password","!"));
    assert(!verify_password("","") && !verify_password("test password",hash+1));
    puts("PASS: Argon2id independent reference, wrong password and invalid hashes");
}
