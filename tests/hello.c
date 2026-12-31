#include <stdio.h>
#include <string.h>
#include "greet.h"

int main(void) {
    return printf("%s\n", GREETING) != (int)strlen(GREETING) + 1;
}
