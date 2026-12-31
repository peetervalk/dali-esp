/* See dali_shell_socket.h. */

#include "dali_shell_socket.h"

#include <lwip/api.h>
#include <lwip/priv/sockets_priv.h>
#include <lwip/priv/tcpip_priv.h>
#include <lwip/tcp.h>

typedef struct {
    struct tcpip_api_call_data call;  /* first: lwIP hands back a pointer to it */
    int  fd;
    bool peer_open;
} PeerOpenCall;

/* With lwIP's core lock held, or on its task, so the connection cannot be freed
 * while it is looked at. */
static err_t peer_open_call(struct tcpip_api_call_data *data)
{
    PeerOpenCall *call = (PeerOpenCall *) data;
    const struct lwip_sock *sock = lwip_socket_dbg_get_socket(call->fd);

    if (sock == NULL || sock->conn == NULL ||
        NETCONNTYPE_GROUP(netconn_type(sock->conn)) != NETCONN_TCP ||
        sock->conn->pcb.tcp == NULL) {
        return ERR_OK;
    }
    /* CLOSE_WAIT is LAST_ACK whose FIN is still to be queued, for want of memory. */
    const enum tcp_state state = sock->conn->pcb.tcp->state;
    call->peer_open = state != CLOSE_WAIT && state != LAST_ACK;
    return ERR_OK;
}

bool dali_shell_socket_peer_open(int fd)
{
    PeerOpenCall call = { .fd = fd, .peer_open = false };
    return tcpip_api_call(peer_open_call, &call.call) == ERR_OK && call.peer_open;
}
