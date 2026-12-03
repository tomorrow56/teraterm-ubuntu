#define _DEFAULT_SOURCE /* usleep */

#include "session.h"

#include <errno.h>
#include <unistd.h>

/* Telnet プロトコル (RFC 854) */
#define TEL_SE   240
#define TEL_SB   250
#define TEL_WILL 251
#define TEL_WONT 252
#define TEL_DO   253
#define TEL_DONT 254
#define TEL_IAC  255

typedef enum {
    TEL_DATA,
    TEL_IAC_SEEN,
    TEL_NEG,        /* WILL/WONT/DO/DONT のオプション待ち */
    TEL_SB_SKIP,    /* SB ... SE の中 */
    TEL_SB_IAC,     /* SB の中で IAC を読んだ */
} TelState;

struct FdSession {
    VteTerminal *term;
    int          read_fd;
    int          write_fd;
    guint        watch_id;
    gulong       commit_handler;
    gboolean     closed;
    gboolean     telnet;
    TelState     tel_state;
    guint8       tel_cmd;
    FdCloseCb    on_close;
    gpointer     on_close_data;
    FILE        *logf;
};

static void fd_write_all(FdSession *s, const void *buf, gsize len)
{
    const char *p = buf;
    gsize left = len;
    while (left > 0) {
        ssize_t w = write(s->write_fd, p, left);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                usleep(1000);
                continue;
            }
            return;
        }
        p += w;
        left -= (gsize)w;
    }
}

/* ネゴシエーションは全部拒否する (WILL→DONT, DO→WONT)。 */
static void telnet_refuse(FdSession *s, guint8 cmd, guint8 opt)
{
    guint8 reply[3] = {TEL_IAC, 0, opt};
    if (cmd == TEL_WILL) {
        reply[1] = TEL_DONT;
    } else if (cmd == TEL_DO) {
        reply[1] = TEL_WONT;
    } else {
        return; /* DONT/WONT には応答しない (ループ防止) */
    }
    fd_write_all(s, reply, sizeof(reply));
}

/* 受信バッファから Telnet 制御シーケンスを取り除き、表示分だけ端末へ流す。 */
static void telnet_feed(FdSession *s, const gchar *buf, gsize n)
{
    gchar out[8192];
    gsize out_len = 0;
    for (gsize i = 0; i < n; i++) {
        guint8 c = (guint8)buf[i];
        switch (s->tel_state) {
        case TEL_DATA:
            if (c == TEL_IAC) {
                s->tel_state = TEL_IAC_SEEN;
            } else if (out_len < sizeof(out)) {
                out[out_len++] = (gchar)c;
            }
            break;
        case TEL_IAC_SEEN:
            if (c == TEL_IAC) {          /* エスケープされた 0xFF */
                if (out_len < sizeof(out)) {
                    out[out_len++] = (gchar)c;
                }
                s->tel_state = TEL_DATA;
            } else if (c >= TEL_WILL && c <= TEL_DONT) {
                s->tel_cmd = c;
                s->tel_state = TEL_NEG;
            } else if (c == TEL_SB) {
                s->tel_state = TEL_SB_SKIP;
            } else {
                s->tel_state = TEL_DATA; /* その他の 2 バイトコマンド */
            }
            break;
        case TEL_NEG:
            telnet_refuse(s, s->tel_cmd, c);
            s->tel_state = TEL_DATA;
            break;
        case TEL_SB_SKIP:
            if (c == TEL_IAC) {
                s->tel_state = TEL_SB_IAC;
            }
            break;
        case TEL_SB_IAC:
            s->tel_state = (c == TEL_SE) ? TEL_DATA : TEL_SB_SKIP;
            break;
        }
    }
    if (out_len > 0) {
        vte_terminal_feed(s->term, out, (gssize)out_len);
    }
}

static gboolean on_readable(GIOChannel *ch, GIOCondition cond, gpointer data)
{
    FdSession *s = data;
    if (s->closed) {
        return G_SOURCE_REMOVE;
    }
    if (cond & (G_IO_IN | G_IO_PRI)) {
        gchar buf[8192];
        gsize n = 0;
        GIOStatus st;
        do {
            GError *e = NULL;
            st = g_io_channel_read_chars(ch, buf, sizeof(buf), &n, &e);
            if (n > 0 && s->logf != NULL) {
                fwrite(buf, 1, n, s->logf);
                fflush(s->logf);
            }
            if (n > 0) {
                if (s->telnet) {
                    telnet_feed(s, buf, n);
                } else {
                    vte_terminal_feed(s->term, buf, (gssize)n);
                }
            }
            if (e != NULL) {
                g_error_free(e);
            }
        } while (st == G_IO_STATUS_NORMAL && n == sizeof(buf));
    }
    if (cond & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)) {
        fd_session_close(s);
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void on_commit(VteTerminal *term, gchar *text, guint size, gpointer data)
{
    (void)term;
    FdSession *s = data;
    if (s->closed || text == NULL) {
        return;
    }
    fd_write_all(s, text, size);
}

FdSession *fd_session_new(VteTerminal *term, int read_fd, int write_fd,
                          gboolean telnet)
{
    FdSession *s = g_new0(FdSession, 1);
    s->term = term;
    s->read_fd = read_fd;
    s->write_fd = write_fd;
    s->telnet = telnet;
    s->tel_state = TEL_DATA;

    GIOChannel *ch = g_io_channel_unix_new(read_fd);
    g_io_channel_set_encoding(ch, NULL, NULL);
    g_io_channel_set_buffered(ch, FALSE);
    s->watch_id = g_io_add_watch(ch, G_IO_IN | G_IO_PRI | G_IO_HUP | G_IO_ERR | G_IO_NVAL,
                                 on_readable, s);
    g_io_channel_unref(ch);

    s->commit_handler =
        g_signal_connect(term, "commit", G_CALLBACK(on_commit), s);
    return s;
}

void fd_session_close(FdSession *s)
{
    if (s == NULL || s->closed) {
        return;
    }
    s->closed = TRUE;
    if (s->commit_handler != 0) {
        g_signal_handler_disconnect(s->term, s->commit_handler);
        s->commit_handler = 0;
    }
    if (s->watch_id != 0) {
        g_source_remove(s->watch_id);
        s->watch_id = 0;
    }
    if (s->read_fd >= 0) {
        close(s->read_fd);
        s->read_fd = -1;
    }
    if (s->write_fd >= 0 && s->write_fd != s->read_fd) {
        close(s->write_fd);
    }
    s->write_fd = -1;
    if (s->on_close != NULL) {
        s->on_close(s->on_close_data);
    }
}

void fd_session_set_on_close(FdSession *s, FdCloseCb cb, gpointer data)
{
    s->on_close = cb;
    s->on_close_data = data;
}

void fd_session_set_log(FdSession *s, FILE *f)
{
    s->logf = f;
}

int fd_session_fd(FdSession *s)
{
    return s->write_fd;
}

void fd_session_free(FdSession *s)
{
    if (s == NULL) {
        return;
    }
    fd_session_close(s);
    g_free(s);
}
