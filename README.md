# courseproject
 to compile (teammate B)
gcc -Wall -Wextra -std=c11 -pthread \
    client/main.c \
    common/discovery.c \
    client/connection.c \
    client/commands.c \
    common/net.c \
    common/log.c \
    -o /tmp/client-test