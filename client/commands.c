#include "commands.h"
#include "../common/net.h"
#include "../common/proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <ctype.h>

static int parse_job_id(const char *str, int32_t *job_id)
{
    if (!str || !*str)
        return -1;

    char *end;
    long value = strtol(str, &end, 10);

    if (*end != '\0' || value <= 0 || value > INT32_MAX)
        return -1;

    *job_id = (int32_t)value;
    return 0;
}

static int send_job_request(int sock, uint32_t type, int32_t job_id)
{
    p_job_ref_t request = {
        .job_id = job_id
    };

    return send_msg(sock, type, &request, sizeof(request));
}

static int receive_reply(int sock)
{
    uint32_t type, len;
    void *payload = NULL;

    if (recv_msg(sock, &type, &payload, &len) < 0) {
        fprintf(stderr, "[Client] Scheduler disconnected.\n");
        return -1;
    }

    if (type == MSG_REPLY || type == MSG_ERROR) {
        if (len >= sizeof(p_result_t)) {
            size_t text_len = len - sizeof(p_result_t);
            if (text_len > 0)
                fwrite((char *)payload + sizeof(p_result_t),
                       1, text_len, stdout);
        }
    } else if (type == MSG_EVENT) {
        fwrite(payload, 1, len, stdout);
    } else {
        printf("[Client] Unexpected message type: %u\n", type);
    }

    free(payload);
    return 0;
}

int run_command_loop(int sock)
{
    char line[4096];

    while (1) {
        printf("osn> ");
        fflush(stdout);

        if (!fgets(line, sizeof(line), stdin))
            break;

        line[strcspn(line, "\n")] = '\0';

        char *saveptr;
        char *command = strtok_r(line, " \t", &saveptr);

        if (!command)
            continue;

        if (strcmp(command, "quit") == 0 ||
            strcmp(command, "exit") == 0)
            break;

        if (strcmp(command, "nodes") == 0) {
            if (send_msg(sock, MSG_NODES, NULL, 0) < 0 ||
                receive_reply(sock) < 0)
                return -1;
        }
        else if (strcmp(command, "status") == 0 ||
                 strcmp(command, "logs") == 0 ||
                 strcmp(command, "cancel") == 0) {

            char *arg = strtok_r(NULL, " \t", &saveptr);
            int32_t job_id;

            if (parse_job_id(arg, &job_id) < 0) {
                printf("Usage: %s <job_id>\n", command);
                continue;
            }

            uint32_t type;

            if (strcmp(command, "status") == 0)
                type = MSG_STATUS;
            else if (strcmp(command, "logs") == 0)
                type = MSG_LOGS;
            else
                type = MSG_CANCEL;

            if (send_job_request(sock, type, job_id) < 0 ||
                receive_reply(sock) < 0)
                return -1;
        }
        else {
            printf("Unknown command: %s\n", command);
            printf("Available: nodes, status, logs, cancel, quit\n");
        }
    }

    return 0;
}
