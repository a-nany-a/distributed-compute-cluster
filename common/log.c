#include "log.h"

#include <stdio.h>
#include <stdarg.h>
#include <time.h>

void log_line(const char *tag, const char *fmt, ...)
{
    time_t now = time(NULL);
    struct tm local_time;

#ifdef _WIN32
    localtime_s(&local_time, &now);
#else
    localtime_r(&now, &local_time);
#endif

    char timestamp[16];
    strftime(timestamp, sizeof(timestamp), "%H:%M:%S", &local_time);

    // Keep the entire log message together across threads.
    flockfile(stdout);

    fprintf(stdout, "[%s] [%s] ",
            timestamp,
            tag != NULL ? tag : "INFO");

    va_list args;
    va_start(args, fmt);
    vfprintf(stdout, fmt, args);
    va_end(args);

    fputc('\n', stdout);
    fflush(stdout);

    funlockfile(stdout);
}
