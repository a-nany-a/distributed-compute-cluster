#include <stdio.h>
#include <unistd.h>

int main(void)
{
    printf("Segmentation fault test started. PID: %d\n", getpid());
    fflush(stdout);

    int *ptr = NULL;

    // Deliberately dereference a NULL pointer.
    *ptr = 42;

    return 0;
}
