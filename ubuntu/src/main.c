#include "session.h"
#include "serial.h"
#include "tcp.h"

#include <locale.h>
#include <pwd.h>
#include <termios.h>
#include <unistd.h>

typedef struct App App;
typedef struct Session Session;

/* ウインドウ全体で共有する状態 */
struct App {
    GtkApplicationWindow  *win;
    GtkNotebook           *notebook;
    GtkLabel              *status;
    GtkWidget             *menu_log;      /* ログ記録チェック */
    GtkWidget             *menu_break;    /* Break 送信 */
    GtkWidget             *menu_disc;     /* 切断 */
    GtkWidget             *menu_close;    /* タブを閉じる */
    PangoFontDescription  *font;
    gboolean               updating_menu; /* メニュー状態の反映中 */
};

/* タブ (接続) ごとの状態 */
struct Session {
    App         *app;
    GtkWidget   *page;       /* 端末 + スクロールバーの hbox */
    GtkWidget   *tab_label;  /* タブ見出しの GtkLabel */
    VteTerminal *term;
    FdSession   *fd_sess;
    VtePty      *pty;        /* SSH / ローカル用の自前 pty */
    GPid         child_pid;
    ConnParams   conn;
    gboolean     has_conn;     /* 一度でも接続を開始したか */
    gboolean     connected;
    gboolean     want_serial;  /* シリアル接続を維持したいか */
    guint        reconnect_src;
    guint        reconnect_try;
    FILE        *logf;
    gchar       *status_text;
};

static gboolean serial_reconnect_cb(gpointer data);
static void session_disconnect(Session *s);
static Session *session_new_tab(App *a);

static Session *current_session(App *a)
{
    int n = gtk_notebook_get_current_page(a->notebook);
    if (n < 0) {
        return NULL;
    }
    GtkWidget *page = gtk_notebook_get_nth_page(a->notebook, n);
    return g_object_get_data(G_OBJECT(page), "session");
}

static void set_status(Session *s, const char *msg)
{
    g_free(s->status_text);
    s->status_text = g_strdup(msg);
    if (s == current_session(s->app)) {
        gtk_label_set_text(s->app->status, msg);
    }
}

static void update_menu_state(App *a, Session *s)
{
    gtk_widget_set_sensitive(a->menu_disc,
        s != NULL && s->connected);
    gtk_widget_set_sensitive(a->menu_break,
        s != NULL && s->connected && s->conn.type == CONN_SERIAL);
    gtk_widget_set_sensitive(a->menu_close, s != NULL);
    /* ログ記録チェックは現在のタブの状態に合わせる */
    a->updating_menu = TRUE;
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(a->menu_log),
        s != NULL && s->logf != NULL);
    a->updating_menu = FALSE;
}

/* タブ見出しとウインドウタイトル用の接続名 */
static gchar *conn_title(const ConnParams *p)
{
    switch (p->type) {
    case CONN_SSH:
        return g_strdup_printf("SSH: %s%s%s",
                               p->user != NULL ? p->user : "",
                               p->user != NULL ? "@" : "",
                               p->host);
    case CONN_TELNET:
        return g_strdup_printf("Telnet: %s", p->host);
    case CONN_LOCAL:
        return g_strdup("ローカル");
    case CONN_SERIAL:
        return g_strdup_printf("シリアル: %s", p->device);
    }
    return g_strdup("接続");
}

static void set_tab_title(Session *s)
{
    gchar *title = s->has_conn ? conn_title(&s->conn)
                               : g_strdup("未接続");
    gtk_label_set_text(GTK_LABEL(s->tab_label), title);
    if (s == current_session(s->app)) {
        gchar *wt = g_strdup_printf("Tera Term Ubuntu — %s", title);
        gtk_window_set_title(GTK_WINDOW(s->app->win), wt);
        g_free(wt);
    }
    g_free(title);
}

/* タブ切替・タブ削除後に、見出し・ステータス・メニュー状態を指定タブへ合わせる。
   GTK3 の switch-page は RUN_LAST なのでハンドラ内で get_current_page を
   呼ぶと切替前のページが返る。ページは引数から受け取ること。 */
static void refresh_ui_for(App *a, Session *s)
{
    gtk_label_set_text(a->status,
        s != NULL && s->status_text != NULL ? s->status_text
                                            : "未接続");
    if (s != NULL && s->has_conn) {
        gchar *title = conn_title(&s->conn);
        gchar *wt = g_strdup_printf("Tera Term Ubuntu — %s", title);
        gtk_window_set_title(GTK_WINDOW(a->win), wt);
        g_free(wt);
        g_free(title);
    } else {
        gtk_window_set_title(GTK_WINDOW(a->win), "Tera Term Ubuntu");
    }
    update_menu_state(a, s);
}

static void refresh_ui(App *a)
{
    refresh_ui_for(a, current_session(a));
}

static void session_disconnect(Session *s)
{
    /* 再接続タイマーと自動再接続を先に止めてから fd を閉じる */
    s->want_serial = FALSE;
    if (s->reconnect_src != 0) {
        g_source_remove(s->reconnect_src);
        s->reconnect_src = 0;
    }
    if (s->child_pid > 0) {
        kill(s->child_pid, SIGHUP);
        g_spawn_close_pid(s->child_pid);
        s->child_pid = 0;
    }
    if (s->fd_sess != NULL) {
        /* 破棄中に on_close が走ると UI を触りに行くので外しておく */
        fd_session_set_on_close(s->fd_sess, NULL, NULL);
        fd_session_free(s->fd_sess);
        s->fd_sess = NULL;
    }
    g_clear_object(&s->pty);
    s->connected = FALSE;
}

/* シリアルの fd が切れたとき: want_serial なら再接続タイマーを起動 */
static void on_fd_closed(gpointer data)
{
    Session *s = data;
    if (s->want_serial && s->conn.type == CONN_SERIAL &&
        s->reconnect_src == 0) {
        s->reconnect_try = 0;
        set_status(s, "シリアル切断 — 再接続を待っています…");
        s->reconnect_src = g_timeout_add(500, serial_reconnect_cb, s);
    } else {
        s->connected = FALSE;
        if (s->conn.type == CONN_SSH || s->conn.type == CONN_LOCAL) {
            set_status(s, "接続が終了しました");
        }
    }
    update_menu_state(s->app, s);
}

static gboolean serial_reconnect_cb(gpointer data)
{
    Session *s = data;
    if (!s->want_serial || s->conn.type != CONN_SERIAL) {
        s->reconnect_src = 0;
        return G_SOURCE_REMOVE;
    }
    int fd = serial_open(s->conn.device, s->conn.baud, s->conn.data_bits,
                         s->conn.parity, s->conn.stop_bits, NULL);
    if (fd >= 0) {
        /* 切断済みの旧セッションを解放してから貼り直す */
        if (s->fd_sess != NULL) {
            fd_session_free(s->fd_sess);
        }
        s->fd_sess = fd_session_new(s->term, fd, fd, FALSE);
        fd_session_set_on_close(s->fd_sess, on_fd_closed, s);
        fd_session_set_log(s->fd_sess, s->logf);
        s->connected = TRUE;
        s->reconnect_src = 0;
        gchar *msg = g_strdup_printf("シリアル: %s (%u bps) — 再接続しました",
                                     s->conn.device, s->conn.baud);
        set_status(s, msg);
        g_free(msg);
        update_menu_state(s->app, s);
        return G_SOURCE_REMOVE;
    }
    s->reconnect_try++;
    if (s->reconnect_try % 20 == 0) { /* 10 秒ごとに表示更新 */
        gchar *msg = g_strdup_printf("シリアル切断 — 再接続を待っています… (%u 秒)",
                                     s->reconnect_try / 2);
        set_status(s, msg);
        g_free(msg);
    }
    return G_SOURCE_CONTINUE;
}

static void show_error(Session *s, const char *msg)
{
    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(s->app->win),
        GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
        "%s", msg);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    set_status(s, "接続に失敗しました");
}

static void attach_fd_session(Session *s, int fd, gboolean telnet)
{
    s->fd_sess = fd_session_new(s->term, fd, fd, telnet);
    fd_session_set_on_close(s->fd_sess, on_fd_closed, s);
    fd_session_set_log(s->fd_sess, s->logf);
    s->connected = TRUE;
    update_menu_state(s->app, s);
}

/* ---- pty spawn: SSH とローカルシェル共通 ---------------------------- */

static void child_watch_cb(GPid pid, int status, gpointer data)
{
    Session *s = data;
    s->child_pid = 0;
    g_spawn_close_pid(pid);
    (void)status;
}

static void pty_spawn_cb(GObject *src, GAsyncResult *res, gpointer data)
{
    VtePty *pty = VTE_PTY(src);
    Session *s = data;
    GError *err = NULL;
    GPid pid = 0;
    if (!vte_pty_spawn_finish(pty, res, &pid, &err)) {
        show_error(s, err->message);
        g_error_free(err);
        g_clear_object(&s->pty);
        return;
    }
    s->child_pid = pid;
    g_child_watch_add(pid, child_watch_cb, s);
    gtk_widget_grab_focus(GTK_WIDGET(s->term));
}

/* 自前の VtePty を作って argv を起動し、fd セッション化する */
static gboolean spawn_in_pty(Session *s, char **argv)
{
    GError *err = NULL;
    s->pty = vte_pty_new_sync(VTE_PTY_DEFAULT, NULL, &err);
    if (s->pty == NULL) {
        show_error(s, err->message);
        g_error_free(err);
        return FALSE;
    }
    /* pty は VTE に渡さない (渡すと VTE 側も書き込み入力が二重になる)。
       入出力は FdSession 一本にする。 */
    vte_pty_set_size(s->pty,
        vte_terminal_get_row_count(s->term),
        vte_terminal_get_column_count(s->term), NULL);

    /* 自前 pty では TERM が自動設定されない (GUI 起動では環境に無い) ので
       明示する。無いと相手側が dumb 端末扱いになり表示が壊れる。 */
    char **envv = g_get_environ();
    envv = g_environ_setenv(envv, "TERM", "xterm-256color", TRUE);
    envv = g_environ_setenv(envv, "COLORTERM", "truecolor", TRUE);

    attach_fd_session(s, vte_pty_get_fd(s->pty), FALSE);
    vte_pty_spawn_async(s->pty, g_get_home_dir(), argv, envv,
        G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD,
        NULL, NULL, NULL, -1, NULL,
        pty_spawn_cb, s);
    g_strfreev(envv);
    return TRUE;
}

static gboolean connect_ssh(Session *s, const ConnParams *p)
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

    gboolean ok = spawn_in_pty(s, argv);
    g_free(keyfile);
    return ok;
}

static gboolean connect_local(Session *s)
{
    const char *shell = g_getenv("SHELL");
    if (shell == NULL || *shell == '\0') {
        struct passwd *pw = getpwuid(getuid());
        shell = (pw != NULL && pw->pw_shell != NULL) ? pw->pw_shell
                                                   : "/bin/bash";
    }
    char *argv[] = {(char *)shell, NULL};
    return spawn_in_pty(s, argv);
}

/* ---- 接続 -------------------------------------------------------- */

static void start_connection(Session *s, const ConnParams *p)
{
    vte_terminal_reset(s->term, TRUE, TRUE);
    GError *err = NULL;
    gchar *msg = NULL;

    switch (p->type) {
    case CONN_SSH:
        msg = conn_title(p);
        set_status(s, msg);
        connect_ssh(s, p);
        break;
    case CONN_LOCAL:
        set_status(s, "ローカルシェル");
        connect_local(s);
        break;
    case CONN_TELNET: {
        int fd = tcp_connect(p->host, p->port, &err);
        if (fd < 0) {
            show_error(s, err->message);
            g_error_free(err);
        } else {
            attach_fd_session(s, fd, TRUE);
            msg = g_strdup_printf("Telnet: %s:%u", p->host, p->port);
            set_status(s, msg);
        }
        break;
    }
    case CONN_SERIAL: {
        int fd = serial_open(p->device, p->baud, p->data_bits,
                             p->parity, p->stop_bits, &err);
        if (fd < 0) {
            show_error(s, err->message);
            g_error_free(err);
        } else {
            attach_fd_session(s, fd, FALSE);
            s->want_serial = TRUE;
            msg = g_strdup_printf("シリアル: %s (%u bps)",
                                  p->device, p->baud);
            set_status(s, msg);
        }
        break;
    }
    }
    g_free(msg);
    update_menu_state(s->app, s);
    gtk_widget_grab_focus(GTK_WIDGET(s->term));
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

    /* 未接続のタブは再利用し、接続中なら新しいタブを足す */
    Session *s = current_session(a);
    if (s == NULL || s->connected) {
        s = session_new_tab(a);
    } else {
        session_disconnect(s);
    }
    conn_params_clear(&s->conn);
    s->conn = p;
    s->has_conn = TRUE;
    set_tab_title(s);
    start_connection(s, &s->conn);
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
    Session *s = current_session(data);
    if (s == NULL) {
        return;
    }
    session_disconnect(s);
    s->has_conn = FALSE;
    conn_params_clear(&s->conn);
    conn_params_init(&s->conn);
    vte_terminal_reset(s->term, TRUE, TRUE);
    set_tab_title(s);
    set_status(s, "切断しました");
    update_menu_state(s->app, s);
}

static void on_close_tab(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    Session *s = current_session(a);
    if (s == NULL) {
        return;
    }
    int n = gtk_notebook_page_num(a->notebook, s->page);
    gtk_notebook_remove_page(a->notebook, n);
    refresh_ui(a);
}

static void on_quit(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    gtk_window_close(GTK_WINDOW(a->win));
}

static void stop_logging(Session *s)
{
    if (s->logf != NULL) {
        fclose(s->logf);
        s->logf = NULL;
    }
    if (s->fd_sess != NULL) {
        fd_session_set_log(s->fd_sess, NULL);
    }
}

static void on_log_toggled(GtkCheckMenuItem *item, gpointer data)
{
    App *a = data;
    if (a->updating_menu) {
        return;
    }
    Session *s = current_session(a);
    if (s == NULL) {
        a->updating_menu = TRUE;
        gtk_check_menu_item_set_active(item, FALSE);
        a->updating_menu = FALSE;
        return;
    }
    if (!gtk_check_menu_item_get_active(item)) {
        stop_logging(s);
        set_status(s, "ログ記録を停止しました");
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
        s->logf = fopen(path, "ab");
        if (s->logf == NULL) {
            show_error(s, "ログファイルを開けません");
            a->updating_menu = TRUE;
            gtk_check_menu_item_set_active(item, FALSE);
            a->updating_menu = FALSE;
        } else {
            if (s->fd_sess != NULL) {
                fd_session_set_log(s->fd_sess, s->logf);
            }
            gchar *msg = g_strdup_printf("ログ記録中: %s", path);
            set_status(s, msg);
            g_free(msg);
        }
        g_free(path);
    } else {
        a->updating_menu = TRUE;
        gtk_check_menu_item_set_active(item, FALSE);
        a->updating_menu = FALSE;
    }
    gtk_widget_destroy(d);
}

/* ---- 編集メニュー ------------------------------------------------- */

static void on_copy(GtkWidget *w, gpointer data)
{
    (void)w;
    Session *s = current_session(data);
    if (s != NULL) {
        vte_terminal_copy_clipboard_format(s->term, VTE_FORMAT_TEXT);
    }
}

static void on_paste(GtkWidget *w, gpointer data)
{
    (void)w;
    Session *s = current_session(data);
    if (s != NULL) {
        vte_terminal_paste_clipboard(s->term);
    }
}

static void on_select_all(GtkWidget *w, gpointer data)
{
    (void)w;
    Session *s = current_session(data);
    if (s != NULL) {
        vte_terminal_select_all(s->term);
    }
}

static void on_clear_screen(GtkWidget *w, gpointer data)
{
    (void)w;
    Session *s = current_session(data);
    if (s != NULL) {
        /* CUP + ED: 表示中の画面だけ消す (スクロールバックは残る) */
        vte_terminal_feed(s->term, "\033[H\033[2J", -1);
    }
}

static void on_clear_scrollback(GtkWidget *w, gpointer data)
{
    (void)w;
    Session *s = current_session(data);
    if (s != NULL) {
        vte_terminal_reset(s->term, TRUE, TRUE);
    }
}

/* ---- 設定メニュー ------------------------------------------------- */

static void on_font(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    GtkWidget *d = gtk_font_chooser_dialog_new("フォントの選択",
                                               GTK_WINDOW(a->win));
    Session *cur = current_session(a);
    const PangoFontDescription *fdesc =
        cur != NULL ? vte_terminal_get_font(cur->term) : a->font;
    if (fdesc != NULL) {
        gtk_font_chooser_set_font_desc(GTK_FONT_CHOOSER(d), fdesc);
    }
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
        gchar *name = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(d));
        pango_font_description_free(a->font);
        a->font = pango_font_description_from_string(name);
        /* すべてのタブの端末に適用する */
        int n = gtk_notebook_get_n_pages(a->notebook);
        for (int i = 0; i < n; i++) {
            GtkWidget *page = gtk_notebook_get_nth_page(a->notebook, i);
            Session *s = g_object_get_data(G_OBJECT(page), "session");
            vte_terminal_set_font(s->term, a->font);
        }
        config_save_font(name);
        g_free(name);
    }
    gtk_widget_destroy(d);
}

/* ---- コントロールメニュー ----------------------------------------- */

static void on_break(GtkWidget *w, gpointer data)
{
    (void)w;
    Session *s = current_session(data);
    if (s != NULL && s->fd_sess != NULL) {
        int fd = fd_session_fd(s->fd_sess);
        if (fd >= 0 && isatty(fd)) {
            tcsendbreak(fd, 0);
        }
    }
}

static void on_term_reset(GtkWidget *w, gpointer data)
{
    (void)w;
    Session *s = current_session(data);
    if (s != NULL) {
        vte_terminal_reset(s->term, TRUE, TRUE);
    }
}

/* ---- ヘルプメニュー ----------------------------------------------- */

static void on_about(GtkWidget *w, gpointer data)
{
    (void)w;
    App *a = data;
    GtkWidget *d = gtk_about_dialog_new();
    gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(d), "Tera Term Ubuntu");
    gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(d), "0.2.1");
    gtk_about_dialog_set_comments(GTK_ABOUT_DIALOG(d),
        "GTK + VTE で実装した Ubuntu 向け端末エミュレータ。\n"
        "シリアル / SSH / Telnet / ローカルシェルに対応。\n"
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

static GtkWidget *build_menubar(App *a, GtkAccelGroup *accel)
{
    GtkWidget *bar = gtk_menu_bar_new();

    /* ファイル */
    GtkWidget *m_file = gtk_menu_new();
    GtkWidget *mi;
    mi = menu_item("新しい接続(_N)...", G_CALLBACK(on_new_connection), a, m_file);
    gtk_widget_add_accelerator(mi, "activate", accel,
        GDK_KEY_N, GDK_CONTROL_MASK | GDK_SHIFT_MASK, GTK_ACCEL_VISIBLE);
    a->menu_log = gtk_check_menu_item_new_with_mnemonic("ログ記録(_L)...");
    g_signal_connect(a->menu_log, "toggled", G_CALLBACK(on_log_toggled), a);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), a->menu_log);
    a->menu_disc = menu_item("切断(_D)", G_CALLBACK(on_disconnect), a, m_file);
    gtk_menu_shell_append(GTK_MENU_SHELL(m_file), gtk_separator_menu_item_new());
    /* Ctrl+W は端末の readline (word 削除) と衝突するのでアクセラレータは付けない */
    a->menu_close = menu_item("タブを閉じる(_W)",
                              G_CALLBACK(on_close_tab), a, m_file);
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

/* ---- タブ / セッション -------------------------------------------- */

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

/* VTE の "resize-window" シグナル: 行・列数が変わったときに pty へ伝える */
static void on_window_size_changed(VteTerminal *term, guint w, guint h,
                                   gpointer data)
{
    (void)w; (void)h;
    Session *s = data;
    if (s->pty != NULL) {
        vte_pty_set_size(s->pty,
            vte_terminal_get_row_count(term),
            vte_terminal_get_column_count(term), NULL);
    }
}

static void session_free(gpointer data)
{
    Session *s = data;
    session_disconnect(s);
    stop_logging(s);
    conn_params_clear(&s->conn);
    g_free(s->status_text);
    g_free(s);
}

static void on_tab_close_clicked(GtkButton *b, gpointer data)
{
    (void)b;
    Session *s = data;
    int n = gtk_notebook_page_num(s->app->notebook, s->page);
    gtk_notebook_remove_page(s->app->notebook, n);
    refresh_ui(s->app);
}

static Session *session_new_tab(App *a)
{
    Session *s = g_new0(Session, 1);
    s->app = a;
    conn_params_init(&s->conn);

    /* ページ: 端末 + スクロールバー */
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    s->page = hbox;
    GtkWidget *term = vte_terminal_new();
    s->term = VTE_TERMINAL(term);
    gtk_box_pack_start(GTK_BOX(hbox), term, TRUE, TRUE, 0);
    GtkWidget *vbar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL,
        gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(term)));
    gtk_box_pack_start(GTK_BOX(hbox), vbar, FALSE, FALSE, 0);

    vte_terminal_set_scrollback_lines(s->term, 10000);
    vte_terminal_set_scroll_on_output(s->term, FALSE);
    vte_terminal_set_scroll_on_keystroke(s->term, TRUE);
    vte_terminal_set_mouse_autohide(s->term, TRUE);
    vte_terminal_set_font(s->term, a->font);

    g_signal_connect(term, "key-press-event", G_CALLBACK(on_key_press), s);
    g_signal_connect(term, "resize-window",
                     G_CALLBACK(on_window_size_changed), s);

    /* タブ見出し: ラベル + 閉じるボタン */
    GtkWidget *tab = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    s->tab_label = gtk_label_new("未接続");
    gtk_box_pack_start(GTK_BOX(tab), s->tab_label, TRUE, TRUE, 0);
    GtkWidget *x = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(x), GTK_RELIEF_NONE);
    gtk_widget_set_focus_on_click(x, FALSE);
    gtk_container_add(GTK_CONTAINER(x),
        gtk_image_new_from_icon_name("window-close-symbolic",
                                     GTK_ICON_SIZE_MENU));
    gtk_widget_set_tooltip_text(GTK_WIDGET(x), "タブを閉じる");
    g_signal_connect(x, "clicked",
                     G_CALLBACK(on_tab_close_clicked), s);
    gtk_box_pack_start(GTK_BOX(tab), x, FALSE, FALSE, 0);
    gtk_widget_show_all(tab);

    g_object_set_data_full(G_OBJECT(hbox), "session", s, session_free);
    gtk_notebook_append_page(a->notebook, hbox, tab);
    gtk_notebook_set_tab_reorderable(a->notebook, hbox, TRUE);
    gtk_widget_show_all(hbox);
    gtk_notebook_set_current_page(a->notebook,
        gtk_notebook_page_num(a->notebook, hbox));
    return s;
}

static void on_switch_page(GtkNotebook *nb, GtkWidget *page, guint n,
                           gpointer data);

static void app_free(gpointer data)
{
    App *a = data;
    pango_font_description_free(a->font);
    g_free(a);
}

static void on_activate(GtkApplication *gapp, gpointer data)
{
    (void)data;
    App *a = g_new0(App, 1);

    GtkWidget *win = gtk_application_window_new(gapp);
    a->win = GTK_APPLICATION_WINDOW(win);
    gtk_window_set_title(GTK_WINDOW(win), "Tera Term Ubuntu");
    gtk_window_set_default_size(GTK_WINDOW(win), 800, 520);

    gchar *font = config_load_font();
    a->font = pango_font_description_from_string(
        font != NULL ? font : "Monospace 11");
    g_free(font);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(win), vbox);

    /* メニューバー (Tera Term 風) */
    GtkAccelGroup *accel = gtk_accel_group_new();
    gtk_window_add_accel_group(GTK_WINDOW(win), accel);
    GtkWidget *menubar = build_menubar(a, accel);
    gtk_box_pack_start(GTK_BOX(vbox), menubar, FALSE, FALSE, 0);

    /* 接続タブ */
    GtkWidget *nb = gtk_notebook_new();
    a->notebook = GTK_NOTEBOOK(nb);
    gtk_notebook_set_scrollable(a->notebook, TRUE);
    g_signal_connect(nb, "switch-page",
                     G_CALLBACK(on_switch_page), a);
    gtk_box_pack_start(GTK_BOX(vbox), nb, TRUE, TRUE, 0);

    GtkWidget *status = gtk_label_new("未接続 —「新しい接続」から接続してください");
    a->status = GTK_LABEL(status);
    gtk_widget_set_halign(status, GTK_ALIGN_START);
    gtk_widget_set_margin_start(status, 6);
    gtk_widget_set_margin_end(status, 6);
    gtk_widget_set_margin_top(status, 4);
    gtk_widget_set_margin_bottom(status, 4);
    gtk_box_pack_start(GTK_BOX(vbox), status, FALSE, FALSE, 0);

    g_object_set_data_full(G_OBJECT(win), "app", a, app_free);

    /* 最初の空タブを作る */
    Session *s = session_new_tab(a);
    set_status(s, "未接続 —「新しい接続」から接続してください");
    update_menu_state(a, s);
    gtk_widget_show_all(win);
}

/* switch-page ハンドラ: 切替先のページは引数で受け取る
   (この時点では get_current_page はまだ切替前を指す) */
static void on_switch_page(GtkNotebook *nb, GtkWidget *page, guint n,
                           gpointer data)
{
    (void)nb; (void)n;
    Session *s = g_object_get_data(G_OBJECT(page), "session");
    refresh_ui_for(data, s);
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
