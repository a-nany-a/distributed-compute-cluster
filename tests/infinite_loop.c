#include <stdio.h>
#include <unistd.h>

int main(void)
{
    printf("Infinite loop test started. PID: %d\n", getpid());
    fflush(stdout);

    while (1) {
        sleep(1);
    }

    return 0;
}
