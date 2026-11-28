#include "tcp.h"

#include <gio/gio.h>

int tcp_connect(const char *host, guint16 port, GError **err)
{
    GSocketClient *client = g_socket_client_new();
    g_socket_client_set_timeout(client, 15);
    GSocketConnection *conn =
        g_socket_client_connect_to_host(client, host, port, NULL, err);
    g_object_unref(client);
    if (conn == NULL) {
        return -1;
    }
    GSocket *sock = g_socket_connection_get_socket(conn);
    g_socket_set_blocking(sock, FALSE);
    g_socket_set_keepalive(sock, TRUE);
    int fd = g_socket_get_fd(sock);
    /* conn を手放すとソケットが閉じられるので、fd だけ dup 的に保持する:
       GSocket は conn の destroy で close される。ここでは conn を
       リークさせず、fd を dup して返す。 */
    int owned = dup(fd);
    g_object_unref(conn);
    return owned;
}
