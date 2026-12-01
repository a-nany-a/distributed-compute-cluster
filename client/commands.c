#include "commands.h"
#include "../common/net.h"
#include "../common/proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/select.h>
#include <sys/socket.h>

#define COMMAND_BUFFER_SIZE 4096

// Shared state 
static atomic_int scheduler_disconnected = 0;
static atomic_int completed_log_job = -1;
static atomic_int intentional_shutdown = 0;

//Signal-handler flags 
static volatile sig_atomic_t follow_active = 0;
static volatile sig_atomic_t stop_follow_requested = 0;
static volatile sig_atomic_t exit_requested = 0;

static int32_t active_follow_job = -1;

static void handle_sigint(int signal_number) //Signal handling
{
    (void)signal_number;

    if (follow_active)
        stop_follow_requested = 1;
    else
        exit_requested = 1;
}

static int parse_job_id(const char *str, int32_t *job_id) //Parsing helpers
{
    if (str == NULL || *str == '\0')
        return -1;

    char *end;
    errno = 0;

    long value = strtol(str, &end, 10);

    if (errno != 0 || *end != '\0' ||
        value <= 0 || value > INT32_MAX)
        return -1;

    *job_id = (int32_t)value;
    return 0;
}


static int parse_positive_int(const char *str, int32_t *value)
{
    if (str == NULL || *str == '\0')
        return -1;

    char *end;
    errno = 0;

    long parsed = strtol(str, &end, 10);

    if (errno != 0 || *end != '\0' ||
        parsed < 0 || parsed > INT32_MAX)
        return -1;

    *value = (int32_t)parsed;
    return 0;
}


static int validate_dependencies(const char *deps)
{
    if (deps == NULL || *deps == '\0')
        return -1;

    char copy[MAX_DEPS_STR];
    size_t len = strlen(deps);

    if (len >= sizeof(copy))
        return -1;

    // Reject empty entries: leading, trailing, or consecutive commas.
    if (deps[0] == ',' ||
        deps[len - 1] == ',' ||
        strstr(deps, ",,") != NULL) {
        return -1;
    }

    snprintf(copy, sizeof(copy), "%s", deps);

    char *saveptr = NULL;
    char *token = strtok_r(copy, ",", &saveptr);

    while (token != NULL) {
        int32_t id;

        if (token[0] == 'g') {
            // Group dependency: g followed by a positive ID.
            if (parse_job_id(token + 1, &id) < 0)
                return -1;
        }
        else {
            // Job dependency: positive numeric ID.
            if (parse_job_id(token, &id) < 0)
                return -1;
        }

        token = strtok_r(NULL, ",", &saveptr);
    }

    return 0;
}

static int send_job_request(int sock, uint32_t type, //Sending requests
                            int32_t job_id)
{
    p_job_ref_t request;
    memset(&request, 0, sizeof(request));

    request.job_id = job_id;

    return send_msg(sock, type, &request, sizeof(request));
}


static int send_submit_request(int sock, char *saveptr)
{
    p_submit_t request;
    memset(&request, 0, sizeof(request));

    char *binary = strtok_r(NULL, " \t", &saveptr);

    if (binary == NULL ||
        strlen(binary) >= sizeof(request.spec.binary)) {
        printf("Usage: submit <binary> -cores <n> -ram <mb> "
               "-time <sec> -prio <1-3> [options]\n");
        return 0;
    }

    snprintf(request.spec.binary,
             sizeof(request.spec.binary), "%s", binary);

    int have_cores = 0;
    int have_ram = 0;
    int have_time = 0;
    int have_prio = 0;
    int have_gpu = 0;
    int have_group = 0;
    int have_deps = 0;
    int have_preemptible = 0;
    int have_every = 0;

    char *flag;

    while ((flag = strtok_r(NULL, " \t", &saveptr)) != NULL) {

        //Standalone flag 
        if (strcmp(flag, "-preemptible") == 0) {
            if (have_preemptible) {
                printf("Duplicate -preemptible\n");
                return 0;
            }

            request.spec.preemptible = 1;
            have_preemptible = 1;
            continue;
        }

        char *value = strtok_r(NULL, " \t", &saveptr);

        if (value == NULL) {
            printf("Missing value for %s\n", flag);
            return 0;
        }

        // Dependency list 
        if (strcmp(flag, "-depends-on") == 0) {
        if (have_deps || strlen(value) >= sizeof(request.spec.depends_on)) {
            printf("Invalid or duplicate -depends-on\n");
            return 0;}

        if (validate_dependencies(value) < 0) {
        printf("Invalid dependency list. Use positive job IDs " "or group IDs (e.g. 1,2,g3).\n");
        return 0;}

        snprintf(request.spec.depends_on, sizeof(request.spec.depends_on), "%s", value);

            have_deps = 1;
            continue;
            }

        int32_t parsed;

        if (parse_positive_int(value, &parsed) < 0) {
            printf("Invalid numeric value for %s\n", flag);
            return 0;
        }

        if (strcmp(flag, "-cores") == 0) {
            if (have_cores || parsed < 1) {
                printf("Invalid or duplicate -cores\n");
                return 0;
            }

            request.spec.cores = parsed;
            have_cores = 1;
        }
        else if (strcmp(flag, "-ram") == 0) {
            if (have_ram || parsed < 1) {
                printf("Invalid or duplicate -ram\n");
                return 0;
            }

            request.spec.ram_mb = parsed;
            have_ram = 1;
        }
        else if (strcmp(flag, "-time") == 0) {
            if (have_time || parsed < 1) {
                printf("Invalid or duplicate -time\n");
                return 0;
            }

            request.spec.time_sec = parsed;
            have_time = 1;
        }
        else if (strcmp(flag, "-prio") == 0) {
            if (have_prio || parsed < 1 || parsed > 3) {
                printf("Priority must be 1, 2, or 3\n");
                return 0;
            }

            request.spec.prio = parsed;
            have_prio = 1;
        }
        else if (strcmp(flag, "-gpu") == 0) {
            if (have_gpu) {
                printf("Duplicate -gpu\n");
                return 0;
            }

            request.spec.gpu = parsed;
            have_gpu = 1;
        }
        else if (strcmp(flag, "-group") == 0) {
            if (have_group || parsed < 1) {
                printf("Invalid or duplicate -group\n");
                return 0;
            }

            request.spec.group = parsed;
            have_group = 1;
        }
        else if (strcmp(flag, "-every") == 0) {
            if (have_every || parsed < 1) {
                printf("Invalid or duplicate -every\n");
                return 0;
            }

            request.spec.every_sec = parsed;
            have_every = 1;
        }
        else {
            printf("Unknown submit option: %s\n", flag);
            return 0;
        }
    }

    if (!have_cores || !have_ram ||
        !have_time || !have_prio) {
        printf("Missing required flag: "
               "-cores, -ram, -time, -prio\n");
        return 0;
    }

    if (have_every && have_deps) {
        printf("-every cannot be combined with -depends-on\n");
        return 0;
    }

    if (send_msg(sock, MSG_SUBMIT,
                 &request, sizeof(request)) < 0) {
        perror("send submit");
        return -1;
    }

    return 0;
}

static void print_reply_text(const void *payload, size_t offset, size_t len) //Receiving scheduler messages
{
    if (len <= offset)
        return;

    const char *text = payload;
    fwrite(text + offset, 1, len - offset, stdout);
    if (text[len - 1] != '\n')
        putchar('\n');
}

static int handle_server_message(int sock)
{
    uint32_t type;
    uint32_t len;
    void *payload = NULL;

    if (recv_msg(sock, &type, &payload, &len) < 0) {
        if (!atomic_load(&intentional_shutdown))
            fprintf(stderr, "\n[Client] Scheduler disconnected.\n");
        return -1;
    }

    switch (type) {

        case MSG_SUBMIT_RESP: {
            p_submit_resp_t response;
            putchar('\n');
            if (len < sizeof(response)) {
                puts("[Client] Invalid submit response.");
                break;
            }
            memcpy(&response, payload, sizeof(response));

            if (response.result == RES_QUEUE_FULL) {
                puts("[Client] Job submission rejected: queue is full.");
            } else if (response.result != RES_OK) {
                puts("[Client] Job submission rejected.");
            } else if (response.cron_id > 0) {
                printf("[Client] Cron template registered. Template ID: %d\n",
                       response.cron_id);
            } else {
                puts("[Client] Job submitted.");
                printf("[Client] Job ID assigned: %d (%s)\n", response.job_id,
                       job_state_str((job_state_t)response.initial_state));
            }
            print_reply_text(payload, sizeof(response), len);
            break;
        }

        case MSG_REPLY:
        case MSG_ERROR:
        case MSG_LOGIN_ACK: {
            p_result_t response;
            putchar('\n');
            if (len < sizeof(response)) {
                puts("[Client] Invalid scheduler reply.");
                break;
            }
            memcpy(&response, payload, sizeof(response));
            if (len > sizeof(response)) {
                print_reply_text(payload, sizeof(response), len);
            } else if (response.result != RES_OK || type == MSG_ERROR) {
                puts("[Client] Scheduler rejected the request.");
            } else {
                puts("[Client] OK.");
            }
            break;
        }

        case MSG_EVENT:
            printf("\n");
            if (len > 0)
                fwrite(payload, 1, len, stdout);
            printf("\n");
            break;

        case MSG_LOG_CHUNK:
            if (len >= sizeof(p_output_t)) {
                size_t offset = sizeof(p_output_t);
                size_t data_len = len - offset;

                if (data_len > 0) {
                    fwrite((char *)payload + offset,
                           1, data_len, stdout);
                    fflush(stdout);
                }
            }
            break;

        case MSG_LOG_END: {
            if (len < sizeof(p_job_ref_t)) {
                printf("\n[Client] Invalid log-end message.\n");
                break;
            }

            p_job_ref_t response;
            memcpy(&response, payload, sizeof(response));

            //An optional result after the reference means the follow failed. Its error text arrives in MSG_REPLY.
            p_result_t follow_result = { RES_OK };
            if (len >= sizeof(response) + sizeof(follow_result))
                memcpy(&follow_result, (char *)payload + sizeof(response),
                       sizeof(follow_result));
            if (follow_result.result == RES_OK)
                printf("\n-- Job %d finished --\n", response.job_id);

            // Notify the main thread, it owns the follow-state variables.
            atomic_store(&completed_log_job, response.job_id);

            break;
        }

        default:
            printf("\n[Client] Unexpected message type: %u\n",
                   type);
            break;
    }

    free(payload);
    fflush(stdout);

    return 0;
}

static void *reader_thread(void *arg) //Dedicated reader thread
{
    int sock = *(int *)arg;

    while (!atomic_load(&scheduler_disconnected)) {
        if (handle_server_message(sock) < 0) {
            if (!atomic_load(&intentional_shutdown))
                atomic_store(&scheduler_disconnected, 1);
            break;
        }
    }

    return NULL;
}

static int process_command(int sock, char *line) //Command processing
{
    char *saveptr;
    char *command = strtok_r(line, " \t", &saveptr);

    if (command == NULL)
        return 0;

    if (strcmp(command, "quit") == 0 ||
        strcmp(command, "exit") == 0) {
        return 1;
    }

    /* Submit */
    if (strcmp(command, "submit") == 0) {
        return send_submit_request(sock, saveptr);
    }

    /* Nodes */
    if (strcmp(command, "nodes") == 0) {
        if (strtok_r(NULL, " \t", &saveptr) != NULL) {
            printf("Usage: nodes\n");
            return 0;
        }

        if (send_msg(sock, MSG_NODES, NULL, 0) < 0)
            return -1;

        return 0;
    }

    if (strcmp(command, "migrate") == 0) { //Migrate
        char *arg = strtok_r(NULL, " \t", &saveptr);
        int32_t job_id;

        if (parse_job_id(arg, &job_id) < 0 ||
            strtok_r(NULL, " \t", &saveptr) != NULL) {
            printf("Usage: migrate <job_id>\n");
            return 0;
        }

        if (send_job_request(sock, MSG_MIGRATE, job_id) < 0)
            return -1;

        return 0;
    }

    // List cron templates 
    if (strcmp(command, "crons") == 0) {
        if (strtok_r(NULL, " \t", &saveptr) != NULL) {
            printf("Usage: crons\n");
            return 0;
        }

        if (send_msg(sock, MSG_CRONS, NULL, 0) < 0)
            return -1;

        return 0;
    }

    // Cancel cron template 
    if (strcmp(command, "cancel-cron") == 0) {
        char *arg = strtok_r(NULL, " \t", &saveptr);
        int32_t cron_id;

        if (parse_job_id(arg, &cron_id) < 0 ||
            strtok_r(NULL, " \t", &saveptr) != NULL) {
            printf("Usage: cancel-cron <template_id>\n");
            return 0;
        }

        p_cron_ref_t request;
        memset(&request, 0, sizeof(request));
        request.cron_id = cron_id;

        if (send_msg(sock, MSG_CANCEL_CRON,
                     &request, sizeof(request)) < 0)
            return -1;

        return 0;
    }

    // Status, logs, cancel 
    if (strcmp(command, "status") == 0 ||
        strcmp(command, "logs") == 0 ||
        strcmp(command, "cancel") == 0) {

        char *arg = strtok_r(NULL, " \t", &saveptr);
        char *option = strtok_r(NULL, " \t", &saveptr);

        int32_t job_id;

        if (parse_job_id(arg, &job_id) < 0) {
            printf("Usage: %s <job_id>%s\n",
                   command,
                   strcmp(command, "logs") == 0
                       ? " [-f]" : "");
            return 0;
        }

        uint32_t type;

        if (strcmp(command, "status") == 0) {
            if (option != NULL) {
                printf("Usage: status <job_id>\n");
                return 0;
            }

            type = MSG_STATUS;
        }
        else if (strcmp(command, "cancel") == 0) {
            if (option != NULL) {
                printf("Usage: cancel <job_id>\n");
                return 0;
            }

            type = MSG_CANCEL;
        }
        else {
            if (option == NULL) {
                type = MSG_LOGS;
            }
            else if (strcmp(option, "-f") == 0) {
                if (strtok_r(NULL, " \t", &saveptr) != NULL) {
                    printf("Usage: logs <job_id> [-f]\n");
                    return 0;
                }

                type = MSG_LOGS_FOLLOW;
            }
            else {
                printf("Usage: logs <job_id> [-f]\n");
                return 0;
            }
        }

        if (type == MSG_LOGS_FOLLOW) {
            // Set state before sending: the server may respond immediately.
            active_follow_job = job_id;
            stop_follow_requested = 0;
            follow_active = 1;

            if (send_job_request(sock, type, job_id) < 0) {
                follow_active = 0;
                active_follow_job = -1;
                stop_follow_requested = 0;
                return -1;
            }

            printf("[Client] Following logs for job %d. "
                   "Press Ctrl+C to stop.\n", job_id);
            fflush(stdout);
        }
        else {
            if (send_job_request(sock, type, job_id) < 0)
                return -1;
        }

        return 0;
    }

    printf("Unknown command: %s\n", command);
    printf("Available: submit, nodes, status, logs, cancel, "
           "migrate, crons, cancel-cron, quit\n");

    return 0;
}

int run_command_loop(int sock) //Interactive command loop
{
    pthread_t reader;
    char input[COMMAND_BUFFER_SIZE];

    atomic_store(&scheduler_disconnected, 0);
    atomic_store(&completed_log_job, -1);
    atomic_store(&intentional_shutdown, 0);

    follow_active = 0;
    stop_follow_requested = 0;
    exit_requested = 0;
    active_follow_job = -1;

    struct sigaction sa, previous;
    memset(&sa, 0, sizeof(sa));

    sa.sa_handler = handle_sigint;
    sigemptyset(&sa.sa_mask);

    if (sigaction(SIGINT, &sa, &previous) < 0) {
        perror("sigaction");
        return -1;
    }

    if (pthread_create(&reader, NULL, reader_thread, &sock) != 0) {
        fprintf(stderr, "Could not create reader thread.\n");
        sigaction(SIGINT, &previous, NULL);
        return -1;
    }

    printf("client> ");
    fflush(stdout);

    int result = 0;

    while (!atomic_load(&scheduler_disconnected)) {

        // Handle natural completion of a followed job on the main thread.
        int completed_job = atomic_exchange(&completed_log_job, -1);

        if (completed_job > 0 &&
            follow_active &&
            completed_job == active_follow_job) {
            follow_active = 0;
            active_follow_job = -1;
            stop_follow_requested = 0;
            printf("client> ");
            fflush(stdout);
        }

        // Ctrl+C while following logs: unsubscribe. 
        if (stop_follow_requested && follow_active) {
            int32_t job_id = active_follow_job;

            stop_follow_requested = 0;
            follow_active = 0;
            active_follow_job = -1;

            if (send_job_request(sock, MSG_LOGS_UNFOLLOW,
                                 job_id) < 0) {
                perror("send logs unfollow");
                result = -1;
                break;
            }

            printf("\n[Client] Stopped following job %d.\n", job_id);
            printf("client> ");
            fflush(stdout);
        }

        // Ctrl+C outside follow mode exits the client.
        if (exit_requested)
            break;

        fd_set readfds;
        FD_ZERO(&readfds);
        if (!follow_active)
            FD_SET(STDIN_FILENO, &readfds);

        struct timeval timeout;
        timeout.tv_sec = 0;
        timeout.tv_usec = 200000;

        int ready = select(STDIN_FILENO + 1,
                           &readfds, NULL, NULL, &timeout);

        if (ready < 0) {
            if (errno == EINTR)
                continue;

            perror("select");
            result = -1;
            break;
        }

        if (ready == 0)
            continue;

        if (fgets(input, sizeof(input), stdin) == NULL) {
            if (feof(stdin))
                break;

            if (errno == EINTR) {
                clearerr(stdin);
                continue;
            }

            perror("fgets");
            result = -1;
            break;
        }

        input[strcspn(input, "\n")] = '\0';

        int command_result = process_command(sock, input);

        if (command_result == 1)
            break;

        if (command_result < 0) {
            fprintf(stderr, "\n[Client] Failed to send command.\n");
            result = -1;
            break;
        }

        if (!follow_active && !atomic_load(&scheduler_disconnected)) {
            printf("client> ");
            fflush(stdout);
        }
    }

    // Wake the reader thread if it is blocked in recv_msg().
    // Distinguish a user-requested exit from a real network failure.
    atomic_store(&intentional_shutdown, 1);
    shutdown(sock, SHUT_RDWR);
    pthread_join(reader, NULL);
    sigaction(SIGINT, &previous, NULL);

    return atomic_load(&scheduler_disconnected) ? -1 : result;
}