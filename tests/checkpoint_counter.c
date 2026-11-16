#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>

#define CHECKPOINT_FILE "counter.checkpoint"

static volatile sig_atomic_t stop_requested = 0;

static void handle_signal(int signal_number)
{
    (void)signal_number;
    stop_requested = 1;
}

static int load_checkpoint(void)
{
    FILE *file = fopen(CHECKPOINT_FILE, "r");

    if (file == NULL)
        return 0;

    int count = 0;

    if (fscanf(file, "%d", &count) != 1)
        count = 0;

    fclose(file);
    return count;
}

static int save_checkpoint(int count)
{
    FILE *file = fopen(CHECKPOINT_FILE, "w");

    if (file == NULL)
        return -1;

    fprintf(file, "%d\n", count);

    if (fclose(file) != 0)
        return -1;

    return 0;
}

int main(void)
{
    signal(SIGTERM, handle_signal);
    signal(SIGINT, handle_signal);

    int count = load_checkpoint();

    printf("Checkpoint counter started. PID: %d\n", getpid());
    printf("Resuming from count: %d\n", count);
    fflush(stdout);

    while (!stop_requested) {
        count++;

        printf("Counter: %d\n", count);
        fflush(stdout);

        if (count % 5 == 0) {
            if (save_checkpoint(count) < 0) {
                perror("Saving checkpoint");
                return 1;
            }

            printf("Checkpoint saved: %d\n", count);
            fflush(stdout);
        }

        sleep(1);
    }

    printf("Stopping. Saving final checkpoint: %d\n", count);

    if (save_checkpoint(count) < 0) {
        perror("Saving final checkpoint");
        return 1;
    }

    return 0;
}
