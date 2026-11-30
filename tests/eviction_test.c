#include <stdio.h>

#ifndef PROGRAM_VARIANT
#define PROGRAM_VARIANT 'A'
#endif

/* Keep all three executables around 0.7 MiB with distinct contents. */
static const volatile unsigned char payload[680 * 1024] = { PROGRAM_VARIANT };

int main(void)
{
    printf("Eviction test %c\n", payload[0]);
    return 0;
}