#include "session.h"
#include "serial.h"
#include "tcp.h"

#include <locale.h>
#include <unistd.h>

typedef struct {
    GtkApplicationWindow *win;
    VteTerminal          *term;
    GtkLabel             *status;
    FdSession            *fd_sess;
    ConnParams            conn;
    gboolean              connected;
    gboolean              want_serial;   /* シリアル接続を維持したいか */
    guint                 reconnect_src; /* 再接続タイマー */
    guint                 reconnect_try;
} App;

static gboolean serial_reconnect_cb(gpointer data);

static void set_status(App *a, const char *msg)
{
    gtk_label_set_text(a->status, msg);
}

static void session_disconnect(App *a)
{
    /* 再接続タイマーと自動再接続を先に止めてから fd を閉じる */
    a->want_serial = FALSE;
    if (a->reconnect_src != 0) {
        g_source_remove(a->reconnect_src);
        a->reconnect_src = 0;
    }
    if (a->fd_sess != NULL) {
        fd_session_free(a->fd_sess);
        a->fd_sess = NULL;
    }
    a->connected = FALSE;
}

/* シリアルの fd が切れたとき: want_serial なら再接続タイマーを起動 */
static void on_fd_closed(gpointer data)
{
    App *a = data;
    if (a->want_serial && a->conn.type == CONN_SERIAL &&
        a->reconnect_src == 0) {
        a->reconnect_try = 0;
        set_status(a, "シリアル切断 — 再接続を待っています…");
        a->reconnect_src = g_timeout_add(500, serial_reconnect_cb, a);
    } else {
        a->connected = FALSE;
    }
}

static gboolean serial_reconnect_cb(gpointer data)
{
    App *a = data;
    if (!a->want_serial || a->conn.type != CONN_SERIAL) {
        a->reconnect_src = 0;
        return G_SOURCE_REMOVE;
    }
    int fd = serial_open(a->conn.device, a->conn.baud, a->conn.data_bits,
                         a->conn.parity, a->conn.stop_bits, NULL);
    if (fd >= 0) {
        a->fd_sess = fd_session_new(a->term, fd, fd, FALSE);
        fd_session_set_on_close(a->fd_sess, on_fd_closed, a);
        a->connected = TRUE;
        a->reconnect_src = 0;
        gchar *msg = g_strdup_printf("シリアル: %s (%u bps) — 再接続しました",
                                     a->conn.device, a->conn.baud);
        set_status(a, msg);
        g_free(msg);
        return G_SOURCE_REMOVE;
    }
    a->reconnect_try++;
    if (a->reconnect_try % 20 == 0) { /* 10 秒ごとに表示更新 */
        gchar *msg = g_strdup_printf("シリアル切断 — 再接続を待っています… (%u 秒)",
                                     a->reconnect_try / 2);
        set_status(a, msg);
        g_free(msg);
    }
    return G_SOURCE_CONTINUE;
}

static void show_error(App *a, const char *msg)
{
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(a->win),
        GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
        "%s", msg);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    set_status(a, "接続に失敗しました");
}

/* ---- SSH / Telnet は外部コマンドを pty で起動する ---------------- */

static void spawn_cb(VteTerminal *term, GPid pid, GError *err, gpointer data)
{
    (void)pid;
    App *a = data;
    if (err != NULL) {
        show_error(a, err->message);
        return;
    }
    a->connected = TRUE;
    gtk_widget_grab_focus(GTK_WIDGET(term));
}

static gboolean connect_spawn(App *a, char **argv)
{
    vte_terminal_spawn_async(a->term, VTE_PTY_DEFAULT,
        g_get_home_dir(), argv, NULL,
        G_SPAWN_SEARCH_PATH, NULL, NULL,
        NULL, -1, NULL, spawn_cb, a);
    return TRUE;
}

static gboolean connect_ssh(App *a, const ConnParams *p)
{
    gchar port[8];
    g_snprintf(port, sizeof(port), "%u", p->port);
    char *argv[10];
    int i = 0;
    argv[i++] = (char *)"ssh";
    if (p->user != NULL) {
        argv[i++] = (char *)"-l";
        argv[i++] = p->user;
    }
    argv[i++] = (char *)"-p";
    argv[i++] = port;
    if (p->keyfile != NULL) {
        argv[i++] = (char *)"-i";
        argv[i++] = p->keyfile;
    }
    argv[i++] = p->host;
    argv[i] = NULL;
    return connect_spawn(a, argv);
}

/* ---- メニュー / ボタン ------------------------------------------ */

static void on_new_connection(GtkButton *b, gpointer data)
{
    (void)b;
    App *a = data;
    ConnParams p;
    conn_params_init(&p);
    if (!connect_dialog_run(GTK_WINDOW(a->win), &p)) {
        conn_params_clear(&p);
        return;
    }
    config_save_last(&p);

    session_disconnect(a);
    conn_params_clear(&a->conn);
    a->conn = p;

    vte_terminal_reset(a->term, TRUE, TRUE);
    GError *err = NULL;
    gchar *msg = NULL;

    switch (p.type) {
    case CONN_SSH:
        msg = g_strdup_printf("SSH: %s@%s:%u",
                              p.user != NULL ? p.user : "",
                              p.host, p.port);
        set_status(a, msg);
        connect_ssh(a, &p);
        break;
    case CONN_TELNET:
    case CONN_TCP: {
        int fd = tcp_connect(p.host, p.port, &err);
        if (fd < 0) {
            show_error(a, err->message);
            g_error_free(err);
        } else {
            a->fd_sess = fd_session_new(a->term, fd, fd,
                                        p.type == CONN_TELNET);
            fd_session_set_on_close(a->fd_sess, on_fd_closed, a);
            a->connected = TRUE;
            msg = g_strdup_printf("%s: %s:%u",
                p.type == CONN_TELNET ? "Telnet" : "TCP", p.host, p.port);
            set_status(a, msg);
        }
        break;
    }
    case CONN_SERIAL: {
        int fd = serial_open(p.device, p.baud, p.data_bits,
                             p.parity, p.stop_bits, &err);
        if (fd < 0) {
            show_error(a, err->message);
            g_error_free(err);
        } else {
            a->fd_sess = fd_session_new(a->term, fd, fd, FALSE);
            fd_session_set_on_close(a->fd_sess, on_fd_closed, a);
            a->connected = TRUE;
            a->want_serial = TRUE;
            msg = g_strdup_printf("シリアル: %s (%u bps)",
                                  p.device, p.baud);
            set_status(a, msg);
        }
        break;
    }
    }
    g_free(msg);
    gtk_widget_grab_focus(GTK_WIDGET(a->term));
}

static void on_disconnect(GtkButton *b, gpointer data)
{
    (void)b;
    App *a = data;
    session_disconnect(a);
    vte_terminal_reset(a->term, TRUE, TRUE);
    set_status(a, "切断しました");
}

static void on_child_exited(VteTerminal *term, int status, gpointer data)
{
    (void)term;
    App *a = data;
    a->connected = FALSE;
    gchar *msg = g_strdup_printf("接続が終了しました (status=%d)", status);
    set_status(a, msg);
    g_free(msg);
}

static gboolean on_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    (void)data;
    VteTerminal *term = VTE_TERMINAL(w);
    if ((ev->state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) ==
        (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
        if (ev->keyval == GDK_KEY_C || ev->keyval == GDK_KEY_c) {
            vte_terminal_copy_clipboard_format(term, VTE_FORMAT_TEXT);
            return TRUE;
        }
        if (ev->keyval == GDK_KEY_V || ev->keyval == GDK_KEY_v) {
            vte_terminal_paste_clipboard(term);
            return TRUE;
        }
    }
    return FALSE;
}

static void on_activate(GtkApplication *gapp, gpointer data)
{
    (void)data;
    App *a = g_new0(App, 1);
    conn_params_init(&a->conn);
    a->status = NULL;

    GtkWidget *win = gtk_application_window_new(gapp);
    a->win = GTK_APPLICATION_WINDOW(win);
    gtk_window_set_title(GTK_WINDOW(win), "Tera Term Ubuntu");
    gtk_window_set_default_size(GTK_WINDOW(win), 800, 520);

    GtkWidget *header = gtk_header_bar_new();
    gtk_header_bar_set_title(GTK_HEADER_BAR(header), "Tera Term Ubuntu");
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(header), TRUE);
    gtk_window_set_titlebar(GTK_WINDOW(win), header);

    GtkWidget *btn_new = gtk_button_new_with_label("新しい接続");
    g_signal_connect(btn_new, "clicked", G_CALLBACK(on_new_connection), a);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), btn_new);

    GtkWidget *btn_disc = gtk_button_new_with_label("切断");
    g_signal_connect(btn_disc, "clicked", G_CALLBACK(on_disconnect), a);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(header), btn_disc);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *term = vte_terminal_new();
    a->term = VTE_TERMINAL(term);
    gtk_box_pack_start(GTK_BOX(hbox), term, TRUE, TRUE, 0);
    GtkWidget *vbar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL,
        gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(term)));
    gtk_box_pack_start(GTK_BOX(hbox), vbar, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), hbox, TRUE, TRUE, 0);

    vte_terminal_set_scrollback_lines(a->term, 10000);
    vte_terminal_set_scroll_on_output(a->term, FALSE);
    vte_terminal_set_scroll_on_keystroke(a->term, TRUE);
    vte_terminal_set_mouse_autohide(a->term, TRUE);
    vte_terminal_set_font(a->term,
        pango_font_description_from_string("Monospace 11"));

    g_signal_connect(term, "child-exited", G_CALLBACK(on_child_exited), a);
    g_signal_connect(term, "key-press-event", G_CALLBACK(on_key_press), a);

    GtkWidget *status = gtk_label_new("未接続 —「新しい接続」から接続してください");
    a->status = GTK_LABEL(status);
    gtk_widget_set_halign(status, GTK_ALIGN_START);
    gtk_container_set_border_width(GTK_CONTAINER(status), 4);
    gtk_box_pack_start(GTK_BOX(vbox), status, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(win), vbox);
    gtk_widget_show_all(win);

    g_object_set_data_full(G_OBJECT(win), "app", a,
                           (GDestroyNotify)g_free);
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    GtkApplication *app = gtk_application_new(
        "com.github.teraterm.Ubuntu", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
