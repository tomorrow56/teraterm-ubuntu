#ifndef TCP_H
#define TCP_H

#include <glib.h>

/* host:port に TCP 接続する。成功時はソケット fd、失敗時は -1。 */
int tcp_connect(const char *host, guint16 port, GError **err);

#endif /* TCP_H */
