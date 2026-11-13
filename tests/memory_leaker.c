
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>

#define ALLOCATION_SIZE (10 * 1024 * 1024)  // 10 MB

int main(void)
{
    size_t total = 0;

    printf("Memory leak test started. PID: %d\n", getpid());
    fflush(stdout);

    while (1) {
        void *memory = malloc(ALLOCATION_SIZE);

        if (memory == NULL) {
            fprintf(stderr, "Memory allocation failed after %zu MB\n",
                    total / (1024 * 1024));
            return 1;
        }

        // Touch the allocated pages so memory is actually committed.
        memset(memory, 1, ALLOCATION_SIZE);

        total += ALLOCATION_SIZE;

        printf("Allocated approximately %zu MB\n",
               total / (1024 * 1024));
        fflush(stdout);

        sleep(1);
    }

    return 0;
}
