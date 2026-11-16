#include <stdio.h>
#include <unistd.h>
#include <signal.h>

int main(void)
{
    printf("Divide-by-zero test started. PID: %d\n", getpid());
    fflush(stdout);

    volatile int numerator = 100;
    volatile int denominator = 0;

    if (denominator == 0) {
        fprintf(stderr, "Division by zero detected!\n");
        fflush(stderr);

        raise(SIGFPE);
    }

    volatile int result = numerator / denominator;
    printf("Result: %d\n", result);

    return 0;
}
