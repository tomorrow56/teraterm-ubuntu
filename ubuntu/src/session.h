#ifndef SESSION_H
#define SESSION_H

#include <gtk/gtk.h>
#include <vte/vte.h>

typedef enum {
    CONN_SSH,
    CONN_TELNET,
    CONN_LOCAL,
    CONN_SERIAL,
} ConnType;

typedef struct {
    ConnType type;
    gchar   *host;
    guint16  port;
    gchar   *user;
    gchar   *keyfile;   /* SSH -i */
    gchar   *device;    /* serial: /dev/ttyUSB0 など */
    guint    baud;
    guint    data_bits; /* 7 or 8 */
    gchar    parity;    /* 'N', 'E', 'O' */
    guint    stop_bits; /* 1 or 2 */
    gchar   *name;      /* 接続リスト表示名 (省略可) */
} ConnParams;

void conn_params_init(ConnParams *p);
void conn_params_clear(ConnParams *p);

/* 接続ダイアログ。OK なら TRUE を返し out に結果を入れる。 */
gboolean connect_dialog_run(GtkWindow *parent, ConnParams *out);

/* ~/.config/tera-term-ubuntu/config.ini の読み書き */
void   config_load_last(ConnParams *p);
void   config_save_last(const ConnParams *p);
gchar *config_load_font(void);   /* NULL なら未設定 */
void   config_save_font(const char *font);

/* VTE に対して「手動フィード」型の fd セッションを貼る。
 * read_fd からの受信を端末に表示し、キー入力を write_fd に書く。
 * セッション終了時は fd を閉じる。 */
typedef struct FdSession FdSession;

FdSession *fd_session_new(VteTerminal *term, int read_fd, int write_fd,
                          gboolean telnet);
void       fd_session_close(FdSession *s);
void       fd_session_free(FdSession *s);

/* 切断時コールバック (fd_session_close 内から呼ばれる) */
typedef void (*FdCloseCb)(gpointer data);
void       fd_session_set_on_close(FdSession *s, FdCloseCb cb, gpointer data);

/* 受信データをそのままファイルに記録 (NULL で停止) */
void       fd_session_set_log(FdSession *s, FILE *f);
int        fd_session_fd(FdSession *s);

#endif /* SESSION_H */
