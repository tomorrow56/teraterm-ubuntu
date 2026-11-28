#include "session.h"
#include "serial.h"
#include "tcp.h"

#include <locale.h>
#include <termios.h>
#include <unistd.h>

typedef struct {
    GtkApplicationWindow *win;
    VteTerminal          *term;
    GtkLabel             *status;
    GtkWidget            *menu_log;    /* ログ記録チェック */
    GtkWidget            *menu_break;  /* Break 送信 */
    GtkWidget            *menu_disc;   /* 切断 */
    FdSession            *fd_sess;
    VtePty               *pty;         /* SSH 用の自前 pty */
    GPid                  child_pid;
    ConnParams            conn;
    gboolean              connected;
    gboolean              want_serial;   /* シリアル接続を維持したいか */
    guint                 reconnect_src; /* 再接続タイマー */
    guint                 reconnect_try;
    FILE                 *logf;
} App;

static gboolean serial_reconnect_cb(gpointer data);
static void session_disconnect(App *a);

static void set_status(App *a, const char *msg)
{
    gtk_label_set_text(a->status, msg);
}

static void update_menu_state(App *a)
{
    gtk_widget_set_sensitive(a->menu_disc, a->connected);
    gtk_widget_set_sensitive(a->menu_break,
        a->connected && a->conn.type == CONN_SERIAL);
}

static void session_disconnect(App *a)
{
    /* 再接続タイマーと自動再接続を先に止めてから fd を閉じる */
    a->want_serial = FALSE;
    if (a->reconnect_src != 0) {
        g_source_remove(a->reconnect_src);
        a->reconnect_src = 0;
    }
    if (a->child_pid > 0) {
        kill(a->child_pid, SIGHUP);
        g_spawn_close_pid(a->child_pid);
        a->child_pid = 0;
    }
    if (a->fd_sess != NULL) {
        fd_session_free(a->fd_sess);
        a->fd_sess = NULL;
    }
    g_clear_object(&a->pty);
    a->connected = FALSE;
    update_menu_state(a);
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
        if (a->conn.type == CONN_SSH) {
            set_status(a, "接続が終了しました");
        }
        update_menu_state(a);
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
        fd_session_set_log(a->fd_sess, a->logf);
        a->connected = TRUE;
        a->reconnect_src = 0;
        gchar *msg = g_strdup_printf("シリアル: %s (%u bps) — 再接続しました",
                                     a->conn.device, a->conn.baud);
        set_status(a, msg);
        g_free(msg);
        update_menu_state(a);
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

static void attach_fd_session(App *a, int fd, gboolean telnet)
{
    a->fd_sess = fd_session_new(a->term, fd, fd, telnet);
    fd_session_set_on_close(a->fd_sess, on_fd_closed, a);
    fd_session_set_log(a->fd_sess, a->logf);
    a->connected = TRUE;
    update_menu_state(a);
}

/* ---- SSH: 自前の VtePty に ssh を spawn し、fd セッション化 -------- */

static void child_watch_cb(GPid pid, int status, gpointer data)
{
    App *a = data;
    a->child_pid = 0;
    g_spawn_close_pid(pid);
    (void)status;
}

static void pty_spawn_cb(GObject *src, GAsyncResult *res, gpointer data)
{
    VtePty *pty = VTE_PTY(src);
    App *a = data;
    GError *err = NULL;
    GPid pid = 0;
    if (!vte_pty_spawn_finish(pty, res, &pid, &err)) {
        show_error(a, err->message);
        g_error_free(err);
        g_clear_object(&a->pty);
        return;
    }
    a->child_pid = pid;
    g_child_watch_add(pid, child_watch_cb, a);
    gtk_widget_grab_focus(GTK_WIDGET(a->term));
}

static gboolean connect_ssh(App *a, const ConnParams *p)
{
    GError *err = NULL;
    a->pty = vte_pty_new_sync(VTE_PTY_DEFAULT, NULL, &err);
    if (a->pty == NULL) {
        show_error(a, err->message);
        g_error_free(err);
        return FALSE;
    }
    /* pty は VTE に渡さない (渡すと VTE 側も書き込み入力が二重になる)。
       入出力は FdSession 一本にする。 */
    vte_pty_set_size(a->pty,
        vte_terminal_get_row_count(a->term),
        vte_terminal_get_column_count(a->term), NULL);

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
    gchar *keyfile = NULL;
    if (p->keyfile != NULL) {
        argv[i++] = (char *)"-i";
        /* シェルを介さないので ~ や $HOME を自分で展開する */
        if (p->keyfile[0] == '~') {
            keyfile = g_build_filename(g_get_home_dir(),
                                       p->keyfile + 1, NULL);
        } else {
            keyfile = g_strdup(p->keyfile);
        }
        argv[i++] = keyfile;
    }
    argv[i++] = p->host;
    argv[i] = NULL;

    /* 自前 pty では TERM が自動設定されない (GUI 起動では環境に無い) ので
       明示する。無いとリモートが dumb 端末扱いになり表示が壊れる。 */
    char **envv = g_get_environ();
    envv = g_environ_setenv(envv, "TERM", "xterm-256color", TRUE);
    envv = g_environ_setenv(envv, "COLORTERM", "truecolor", TRUE);

    attach_fd_session(a, vte_pty_get_fd(a->pty), FALSE);
    vte_pty_spawn_async(a->pty, g_get_home_dir(), argv, envv,
        G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD,
        NULL, NULL, NULL, -1, NULL,
        pty_spawn_cb, a);
    g_strfreev(envv);
    g_free(keyfile);
    return TRUE;
}

/* ---- 接続 -------------------------------------------------------- */

static void start_connection(App *a, const ConnParams *p)
{
    vte_terminal_reset(a->term, TRUE, TRUE);
    GError *err = NULL;
    gchar *msg = NULL;

    switch (p->type) {
    case CONN_SSH:
        msg = g_strdup_printf("SSH: %s%s%s:%u",
                              p->user != NULL ? p->user : "",
                              p->user != NULL ? "@" : "",
                              p->host, p->port);
        set_status(a, msg);
        connect_ssh(a, p);
        break;
    case CONN_TELNET:
    case CONN_TCP: {
        int fd = tcp_connect(p->host, p->port, &err);
        if (fd < 0) {
            show_error(a, err->message);
            g_error_free(err);
        } else {
            attach_fd_session(a, fd, p->type == CONN_TELNET);
            msg = g_strdup_printf("%s: %s:%u",
                p->type == CONN_TELNET ? "Telnet" : "TCP", p->host, p->port);
            set_status(a, msg);
        }
        break;
    }
    case CONN_SERIAL: {
        int fd = serial_open(p->device, p->baud, p->data_bits,
                             p->parity, p->stop_bits, &err);
        if (fd < 0) {
            show_error(a, err->message);
            g_error_free(err);
        } else {
            attach_fd_session(a, fd, FALSE);
            a->want_serial = TRUE;
            msg = g_strdup_printf("シリアル: %s (%u bps)",
                                  p->device, p->baud);
            set_status(a, msg);
        }
        break;
    }
    }
    g_free(msg);
    update_menu_state(a);
    gtk_widget_grab_focus(GTK_WIDGET(a->term));
}

static void do_new_connection(App *a)
{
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
    start_connection(a, &a->conn);
}

/* ---- ファイルメニュー --------------------------------------------- */

static void on_new_connection(GtkWidget *w, gpointer data)
{
    (void)w;
    do_new_connection(data);
}

static void on_disconnect(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    session_disconnect(a);
    vte_terminal_reset(a->term, TRUE, TRUE);
    set_status(a, "切断しました");
}

static void on_quit(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    session_disconnect(a);
    gtk_window_close(GTK_WINDOW(a->win));
}

static void stop_logging(App *a)
{
    if (a->logf != NULL) {
        fclose(a->logf);
        a->logf = NULL;
    }
    if (a->fd_sess != NULL) {
        fd_session_set_log(a->fd_sess, NULL);
    }
}

static void on_log_toggled(GtkCheckMenuItem *item, gpointer data)
{
    App *a = data;
    if (!gtk_check_menu_item_get_active(item)) {
        stop_logging(a);
        set_status(a, "ログ記録を停止しました");
        return;
    }
    GtkWidget *d = gtk_file_chooser_dialog_new(
        "ログファイルの保存", GTK_WINDOW(a->win),
        GTK_FILE_CHOOSER_ACTION_SAVE,
        "_キャンセル", GTK_RESPONSE_CANCEL,
        "_保存", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d), "teraterm.log");
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        gchar *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        a->logf = fopen(path, "ab");
        if (a->logf == NULL) {
            show_error(a, "ログファイルを開けません");
            gtk_check_menu_item_set_active(item, FALSE);
        } else {
            if (a->fd_sess != NULL) {
                fd_session_set_log(a->fd_sess, a->logf);
            }
            gchar *msg = g_strdup_printf("ログ記録中: %s", path);
            set_status(a, msg);
            g_free(msg);
        }
        g_free(path);
    } else {
        gtk_check_menu_item_set_active(item, FALSE);
    }
    gtk_widget_destroy(d);
}

/* ---- 編集メニュー ------------------------------------------------- */

static void on_copy(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    vte_terminal_copy_clipboard_format(a->term, VTE_FORMAT_TEXT);
}

static void on_paste(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    vte_terminal_paste_clipboard(a->term);
}

static void on_select_all(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    vte_terminal_select_all(a->term);
}

static void on_clear_screen(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    /* CUP + ED: 表示中の画面だけ消す (スクロールバックは残る) */
    vte_terminal_feed(a->term, "\033[H\033[2J", -1);
}

static void on_clear_scrollback(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    vte_terminal_reset(a->term, TRUE, TRUE);
}

/* ---- 設定メニュー ------------------------------------------------- */

static void on_font(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    GtkWidget *d = gtk_font_chooser_dialog_new("フォントの選択",
                                               GTK_WINDOW(a->win));
    const PangoFontDescription *cur = vte_terminal_get_font(a->term);
    if (cur != NULL) {
        gtk_font_chooser_set_font_desc(GTK_FONT_CHOOSER(d), cur);
    }
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        gchar *name = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(d));
        vte_terminal_set_font(a->term,
            pango_font_description_from_string(name));
        config_save_font(name);
        g_free(name);
    }
    gtk_widget_destroy(d);
}

/* ---- コントロールメニュー ----------------------------------------- */

static void on_break(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    if (a->fd_sess != NULL) {
        int fd = fd_session_fd(a->fd_sess);
        if (fd >= 0 && isatty(fd)) {
            tcsendbreak(fd, 0);
        }
    }
}

static void on_term_reset(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    vte_terminal_reset(a->term, TRUE, TRUE);
}

/* ---- ヘルプメニュー ----------------------------------------------- */

static void on_about(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    GtkWidget *d = gtk_about_dialog_new();
    gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(d), "Tera Term Ubuntu");
    gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(d), "0.3.5");
    gtk_about_dialog_set_comments(GTK_ABOUT_DIALOG(d),
        "GTK + VTE で実装した Ubuntu 向け端末エミュレータ。\n"
        "シリアル / SSH / Telnet / TCP に対応。\n"
        "TeraTerm Project の製品ではありません。");
    gtk_about_dialog_set_license_type(GTK_ABOUT_DIALOG(d),
                                      GTK_LICENSE_BSD);
    gtk_about_dialog_set_logo_icon_name(GTK_ABOUT_DIALOG(d),
                                        "tera-term-ubuntu");
    gtk_window_set_transient_for(GTK_WINDOW(d), GTK_WINDOW(a->win));
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
}

/* ---- メニューバー構築 --------------------------------------------- */

static GtkWidget *menu_item(const char *label, GCallback cb, App *a,
                            GtkWidget *menu)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic(label);
    if (cb != NULL) {
        g_signal_connect(item, "activate", cb, a);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    return item;
}

static GtkWidget *build_menubar(App *a)
{
    GtkWidget *bar = gtk_menu_bar_new();

    /* ファイル */
    GtkWidget *m_file = gtk_menu_new();
    menu_item("新しい接続(_N)...", G_CALLBACK(on_new_connection), a, m_file);
    a->menu_log = gtk_check_menu_item_new_with_mnemonic("ログ記録(_L)...");
    g_signal_connect(a->menu_log, "toggled", G_CALLBACK(on_log_toggled), a);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), a->menu_log);
    a->menu_disc = menu_item("切断(_D)", G_CALLBACK(on_disconnect), a, m_file);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), gtk_separator_menu_item_new());
    menu_item("終了(_X)", G_CALLBACK(on_quit), a, m_file);

    /* 編集 */
    GtkWidget *m_edit = gtk_menu_new();
    menu_item("コピー(_C)", G_CALLBACK(on_copy), a, m_edit);
    menu_item("貼り付け(_P)", G_CALLBACK(on_paste), a, m_edit);
    menu_item("すべて選択(_A)", G_CALLBACK(on_select_all), a, m_edit);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_edit), gtk_separator_menu_item_new());
    menu_item("画面クリア(_E)", G_CALLBACK(on_clear_screen), a, m_edit);
    menu_item("スクロールバックを消去(_B)", G_CALLBACK(on_clear_scrollback), a, m_edit);

    /* 設定 */
    GtkWidget *m_setup = gtk_menu_new();
    menu_item("フォント(_F)...", G_CALLBACK(on_font), a, m_setup);

    /* コントロール */
    GtkWidget *m_ctrl = gtk_menu_new();
    a->menu_break = menu_item("Break 送信(_B)", G_CALLBACK(on_break), a, m_ctrl);
    menu_item("端末リセット(_R)", G_CALLBACK(on_term_reset), a, m_ctrl);

    /* ヘルプ */
    GtkWidget *m_help = gtk_menu_new();
    menu_item("Tera Term Ubuntu について(_A)", G_CALLBACK(on_about), a, m_help);

    const struct { const char *label; GtkWidget **menu; } tops[] = {
        {"ファイル(_F)", &m_file},
        {"編集(_E)", &m_edit},
        {"設定(_S)", &m_setup},
        {"コントロール(_C)", &m_ctrl},
        {"ヘルプ(_H)", &m_help},
    };
    for (gsize i = 0; i < G_N_ELEMENTS(tops); i++) {
        GtkWidget *t = gtk_menu_item_new_with_mnemonic(tops[i].label);
        gtk_menu_item_set_submenu(GTK_MENU_ITEM(t), *tops[i].menu);
        gtk_menu_shell_append(GTK_MENU_SHELL(bar), t);
    }
    return bar;
}

/* ---- ウインドウ --------------------------------------------------- */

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

static void on_window_size_changed(VteTerminal *term, gpointer data)
{
    App *a = data;
    if (a->pty != NULL) {
        vte_pty_set_size(a->pty,
            vte_terminal_get_row_count(term),
            vte_terminal_get_column_count(term), NULL);
    }
}

static void app_free(gpointer data)
{
    App *a = data;
    stop_logging(a);
    session_disconnect(a);
    conn_params_clear(&a->conn);
    g_free(a);
}

static void on_activate(GtkApplication *gapp, gpointer data)
{
    (void)data;
    App *a = g_new0(App, 1);
    conn_params_init(&a->conn);

    GtkWidget *win = gtk_application_window_new(gapp);
    a->win = GTK_APPLICATION_WINDOW(win);
    gtk_window_set_title(GTK_WINDOW(win), "Tera Term Ubuntu");
    gtk_window_set_default_size(GTK_WINDOW(win), 800, 520);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(win), vbox);

    /* メニューバー (Tera Term 風) */
    GtkWidget *menubar = build_menubar(a);
    gtk_box_pack_start(GTK_BOX(vbox), menubar, FALSE, FALSE, 0);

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

    gchar *font = config_load_font();
    vte_terminal_set_font(a->term,
        pango_font_description_from_string(font != NULL ? font
                                                        : "Monospace 11"));
    g_free(font);

    g_signal_connect(term, "key-press-event", G_CALLBACK(on_key_press), a);
    g_signal_connect(term, "window-size-changed",
                     G_CALLBACK(on_window_size_changed), a);

    GtkWidget *status = gtk_label_new("未接続 —「新しい接続」から接続してください");
    a->status = GTK_LABEL(status);
    gtk_widget_set_halign(status, GTK_ALIGN_START);
    gtk_container_set_border_width(GTK_CONTAINER(status), 4);
    gtk_box_pack_start(GTK_BOX(vbox), status, FALSE, FALSE, 0);

    update_menu_state(a);
    gtk_widget_show_all(win);
    g_object_set_data_full(G_OBJECT(win), "app", a, app_free);
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
    gtk_window_set_default_icon_name("tera-term-ubuntu");
    GtkApplication *app = gtk_application_new(
        "com.github.teraterm.Ubuntu", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
