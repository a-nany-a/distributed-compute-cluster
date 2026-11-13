
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>
#include "../common/net.h"

int main(void)
{
    int sockets[2];

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) < 0) {
        perror("socketpair");
        return 1;
    }

    // Close the receiving end.
    close(sockets[1]);

    // This should fail gracefully, not terminate the process.
    int result = send_msg(sockets[0], 1, "hello", 5);

    if (result < 0) {
        printf("PASS: send_msg failed safely after peer closed.\n");
    } else {
        printf("Unexpected: send_msg succeeded.\n");
    }

    close(sockets[0]);
    return 0;
}
