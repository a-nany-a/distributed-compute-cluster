#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static volatile sig_atomic_t stop_requested;

static void handle_signal(int signal_number)
{
    (void)signal_number;
    stop_requested = 1;
}

static int load_checkpoint(const char *state, int *count)
{
    FILE *file = fopen(state, "r");
    if (!file)
        return errno == ENOENT ? 0 : -1;

    int scanned = fscanf(file, "%d", count);
    int result = fclose(file);
    if (scanned != 1) {
        errno = EINVAL;
        return -1;
    }
    return result;
}

static int save_checkpoint(const char *state, const char *temporary, int count)
{
    FILE *file = fopen(temporary, "w");
    if (!file)
        return -1;

    int written = fprintf(file, "%d\n", count);
    int closed = fclose(file);
    if (written < 0 || closed < 0)
        return -1;
    return rename(temporary, state);
}

int main(void)
{
    const char *directory = getenv("OSN_CHECKPOINT_DIR");
    if (!directory || !*directory) {
        fprintf(stderr, "OSN_CHECKPOINT_DIR is required\n");
        return 1;
    }

    char state[4096], temporary[4096];
    int n = snprintf(state, sizeof(state), "%s/state", directory);
    int m = snprintf(temporary, sizeof(temporary), "%s/state.tmp", directory);
    if (n < 0 || (size_t)n >= sizeof(state) ||
        m < 0 || (size_t)m >= sizeof(temporary)) {
        fprintf(stderr, "Checkpoint path is too long\n");
        return 1;
    }

    signal(SIGTERM, handle_signal);
    signal(SIGINT, handle_signal);

    int count = 0;
    if (load_checkpoint(state, &count) < 0) {
        perror("Loading checkpoint");
        return 1;
    }
    printf("Resuming from count: %d\n", count);
    fflush(stdout);

    while (!stop_requested) {
        printf("Counter: %d\n", ++count);
        fflush(stdout);
        if (count % 5 == 0 && save_checkpoint(state, temporary, count) < 0) {
            perror("Saving checkpoint");
            return 1;
        }
        sleep(1);
    }

    if (save_checkpoint(state, temporary, count) < 0) {
        perror("Saving final checkpoint");
        return 1;
    }
    printf("Saved final checkpoint: %d\n", count);
    return 0;
}