#include <stdio.h>
#include <unistd.h>

#ifndef PROGRAM_NAME
#define PROGRAM_NAME "A"
#endif

int main(void)
{
    printf("Eviction test %s started. PID: %d\n",
           PROGRAM_NAME, getpid());
    fflush(stdout);

    while (1) {
        sleep(1);
    }

    return 0;
}
