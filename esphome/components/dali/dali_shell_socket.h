#pragma once

/*
 * dali_shell_socket.h — what lwIP knows about a socket and its API does not say
 *
 * C, because lwIP's private socket header does not compile as C++.
 */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * After shutdown(fd, SHUT_WR): may the peer still send? False once it has closed
 * its own side, or when the connection is gone.
 *
 * It decides whether the socket may still be read. When the peer closed first, our
 * end of the data puts the connection in LAST_ACK. recv() then finds the peer's end
 * and shuts the receiving side as it returns, and from there lwIP takes the socket
 * for closed: the peer's last ACK frees the connection without telling the socket.
 * If that ACK arrives before close(), close() frees it a second time, and the heap
 * asserts. close() without the recv() is safe, whenever the ACK comes.
 */
bool dali_shell_socket_peer_open(int fd);

#ifdef __cplusplus
}
#endif
