#include "syscall.h"

long g_errno;
unsigned int g_carry;

__attribute__((used, noinline)) void start(void) {
    SYS(4, 2, (long) "hello\n", 6);
    SYS(1, 7);
    for (;;) {
    }
}
