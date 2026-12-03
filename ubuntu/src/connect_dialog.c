#include "session.h"
#include "serial.h"

typedef struct {
    GtkWidget *stack;
    /* SSH / Telnet 共通 */
    GtkWidget *host[2];
    GtkWidget *port[2];
    GtkWidget *user;
    GtkWidget *keyfile;
    /* Serial */
    GtkWidget *device;    /* GtkEntry + 検出メニュー */
    GtkWidget *baud;      /* Pick */
    GtkWidget *data_bits; /* Pick */
    GtkWidget *parity;    /* Pick */
    GtkWidget *stop_bits; /* Pick */
} Dlg;

/* ---- クリックで開いて、もう一度クリックで確定するメニューボタン ---- */

/* リストを高さ制限付きのスクロールウインドウで包む */
static GtkWidget *scroll_wrap(GtkWidget *list)
{
    GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw),
        GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(sw), 300);
    gtk_scrolled_window_set_propagate_natural_height(
        GTK_SCROLLED_WINDOW(sw), TRUE);
    gtk_container_add(GTK_CONTAINER(sw), list);
    return sw;
}

/* GtkLabel に GtkContainer の border_width は使えないのでマージンで余白を取る */
static void label_pad(GtkWidget *l)
{
    gtk_widget_set_margin_start(l, 6);
    gtk_widget_set_margin_end(l, 6);
    gtk_widget_set_margin_top(l, 4);
    gtk_widget_set_margin_bottom(l, 4);
}

typedef struct {
    GtkLabel   *label;
    GtkPopover *pop;
    int         idx;
    GPtrArray  *texts;
} Pick;

static void on_pick_row(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void)box;
    Pick *p = data;
    p->idx = gtk_list_box_row_get_index(row);
    GtkWidget *child = gtk_bin_get_child(GTK_BIN(row));
    gtk_label_set_text(p->label, gtk_label_get_text(GTK_LABEL(child)));
    gtk_popover_popdown(p->pop);
}

static void pick_free(gpointer data)
{
    Pick *p = data;
    g_ptr_array_free(p->texts, TRUE);
    g_free(p);
}

/* items: 表示文字列の配列。戻り値のボタンからは pick_index() で選択番号を取る。 */
static GtkWidget *pick_new(const char *const *items, int n, int active)
{
    Pick *p = g_new0(Pick, 1);
    p->idx = active;
    p->texts = g_ptr_array_new_with_free_func(g_free);

    GtkWidget *btn = gtk_menu_button_new();
    gtk_widget_set_hexpand(btn, TRUE);

    GtkWidget *inbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *label = gtk_label_new(items[active]);
    p->label = GTK_LABEL(label);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_pack_start(GTK_BOX(inbox), label, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(inbox),
        gtk_image_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_MENU),
        FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(btn), inbox);

    GtkWidget *pop = gtk_popover_new(btn);
    p->pop = GTK_POPOVER(pop);
    GtkWidget *list = gtk_list_box_new();
    for (int i = 0; i < n; i++) {
        g_ptr_array_add(p->texts, g_strdup(items[i]));
        GtkWidget *l = gtk_label_new(items[i]);
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        label_pad(l);
        GtkWidget *row = gtk_list_box_row_new();
        gtk_container_add(GTK_CONTAINER(row), l);
        gtk_list_box_insert(GTK_LIST_BOX(list), row, -1);
    }
    GtkWidget *wrapped = scroll_wrap(list);
    gtk_container_add(GTK_CONTAINER(pop), wrapped);
    gtk_widget_show_all(wrapped);
    g_signal_connect(list, "row-activated", G_CALLBACK(on_pick_row), p);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(btn), pop);

    g_object_set_data_full(G_OBJECT(btn), "pick", p, pick_free);
    return btn;
}

static int pick_index(GtkWidget *btn)
{
    Pick *p = g_object_get_data(G_OBJECT(btn), "pick");
    return p->idx;
}

/* ---- シリアルデバイス: 入力欄 + 検出メニュー ---- */

static void on_device_pick(GtkListBox *box, GtkListBoxRow *row, gpointer data)
{
    (void)box;
    GtkEntry *e = GTK_ENTRY(data);
    GtkWidget *child = gtk_bin_get_child(GTK_BIN(row));
    gtk_entry_set_text(e, gtk_label_get_text(GTK_LABEL(child)));
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(box), GTK_TYPE_POPOVER);
    if (pop != NULL) {
        gtk_popover_popdown(GTK_POPOVER(pop));
    }
}

static GtkWidget *device_row(const char *initial)
{
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(e), initial);
    gtk_widget_set_hexpand(e, TRUE);
    gtk_box_pack_start(GTK_BOX(hbox), e, TRUE, TRUE, 0);

    GtkWidget *btn = gtk_menu_button_new();
    gtk_button_set_image(GTK_BUTTON(btn),
        gtk_image_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_MENU));
    GtkWidget *pop = gtk_popover_new(btn);
    GtkWidget *list = gtk_list_box_new();
    gchar **devs = serial_list_devices();
    for (gchar **p = devs; *p != NULL; p++) {
        GtkWidget *l = gtk_label_new(*p);
        gtk_widget_set_halign(l, GTK_ALIGN_START);
        label_pad(l);
        GtkWidget *row = gtk_list_box_row_new();
        gtk_container_add(GTK_CONTAINER(row), l);
        gtk_list_box_insert(GTK_LIST_BOX(list), row, -1);
    }
    g_strfreev(devs);
    GtkWidget *wrapped = scroll_wrap(list);
    gtk_container_add(GTK_CONTAINER(pop), wrapped);
    gtk_widget_show_all(wrapped);
    g_signal_connect(list, "row-activated", G_CALLBACK(on_device_pick), e);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(btn), pop);
    gtk_box_pack_start(GTK_BOX(hbox), btn, FALSE, FALSE, 0);

    g_object_set_data(G_OBJECT(hbox), "entry", e);
    return hbox;
}

static GtkWidget *add_row(GtkGrid *g, int row, const char *label, GtkWidget *w)
{
    GtkWidget *l = gtk_label_new(label);
    gtk_widget_set_halign(l, GTK_ALIGN_END);
    gtk_grid_attach(g, l, 0, row, 1, 1);
    gtk_grid_attach(g, w, 1, row, 1, 1);
    return w;
}

static GtkWidget *entry(const char *text)
{
    GtkWidget *e = gtk_entry_new();
    if (text != NULL) {
        gtk_entry_set_text(GTK_ENTRY(e), text);
    }
    gtk_widget_set_hexpand(e, TRUE);
    return e;
}

/* 秘密鍵ファイル選択 */
static void on_keyfile_browse(GtkButton *b, gpointer data)
{
    (void)b;
    GtkEntry *e = GTK_ENTRY(data);
    GtkWidget *d = gtk_file_chooser_dialog_new(
        "秘密鍵の選択", GTK_WINDOW(gtk_widget_get_toplevel(GTK_WIDGET(e))),
        GTK_FILE_CHOOSER_ACTION_OPEN,
        "_キャンセル", GTK_RESPONSE_CANCEL,
        "_開く", GTK_RESPONSE_ACCEPT, NULL);
    gtk_file_chooser_set_show_hidden(GTK_FILE_CHOOSER(d), TRUE);
    gchar *ssh_dir = g_build_filename(g_get_home_dir(), ".ssh", NULL);
    gtk_file_chooser_add_shortcut_folder(GTK_FILE_CHOOSER(d), ssh_dir, NULL);
    g_free(ssh_dir);
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, "SSH 秘密鍵");
    gtk_file_filter_add_pattern(f, "id_*");
    gtk_file_filter_add_pattern(f, "*.pem");
    gtk_file_filter_add_pattern(f, "*.key");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), f);
    GtkFileFilter *all = gtk_file_filter_new();
    gtk_file_filter_set_name(all, "すべてのファイル");
    gtk_file_filter_add_pattern(all, "*");
    gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(d), all);
    if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
        gchar *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
        gtk_entry_set_text(e, path);
        g_free(path);
    }
    gtk_widget_destroy(d);
}

static GtkWidget *keyfile_row(GtkEntry **entry_out)
{
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(e), "~/.ssh/id_ed25519 など");
    gtk_widget_set_hexpand(e, TRUE);
    gtk_box_pack_start(GTK_BOX(hbox), e, TRUE, TRUE, 0);
    GtkWidget *b = gtk_button_new_with_label("参照…");
    g_signal_connect(b, "clicked", G_CALLBACK(on_keyfile_browse), e);
    gtk_box_pack_start(GTK_BOX(hbox), b, FALSE, FALSE, 0);
    g_object_set_data(G_OBJECT(hbox), "entry", e);
    *entry_out = GTK_ENTRY(e);
    return hbox;
}

static GtkGrid *net_page(Dlg *d, int idx, guint16 defport, gboolean ssh,
                         const ConnParams *last)
{
    GtkGrid *g = GTK_GRID(gtk_grid_new());
    gtk_grid_set_row_spacing(g, 8);
    gtk_grid_set_column_spacing(g, 8);
    gtk_container_set_border_width(GTK_CONTAINER(g), 12);

    d->host[idx] = entry(last->host);
    add_row(g, 0, "ホスト:", d->host[idx]);

    d->port[idx] = gtk_spin_button_new_with_range(1, 65535, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(d->port[idx]),
                              last->port != 0 ? last->port : defport);
    add_row(g, 1, "ポート:", d->port[idx]);

    if (ssh) {
        d->user = entry(last->user);
        add_row(g, 2, "ユーザー名:", d->user);
        GtkEntry *ke;
        d->keyfile = keyfile_row(&ke);
        add_row(g, 3, "秘密鍵 (-i):", d->keyfile);
    }
    return g;
}

/* ローカルシェルページ: 設定項目は無く、ログインシェルをそのまま起動する */
static GtkGrid *local_page(Dlg *d)
{
    (void)d;
    GtkGrid *g = GTK_GRID(gtk_grid_new());
    gtk_container_set_border_width(GTK_CONTAINER(g), 12);
    GtkWidget *l = gtk_label_new(
        "このコンピュータのログインシェルを起動します。");
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    gtk_grid_attach(g, l, 0, 0, 1, 1);
    return g;
}

static GtkGrid *serial_page(Dlg *d, const ConnParams *last)
{
    GtkGrid *g = GTK_GRID(gtk_grid_new());
    gtk_grid_set_row_spacing(g, 8);
    gtk_grid_set_column_spacing(g, 8);
    gtk_container_set_border_width(GTK_CONTAINER(g), 12);

    d->device = device_row(last->device != NULL ? last->device
                                                : "/dev/ttyUSB0");
    add_row(g, 0, "デバイス:", d->device);

    static const char *const bauds[] = {
        "9600", "19200", "38400", "57600", "115200",
        "230400", "460800", "921600",
    };
    int active = 4;
    for (int i = 0; i < 8; i++) {
        if ((guint)g_ascii_strtoull(bauds[i], NULL, 10) == last->baud) {
            active = i;
        }
    }
    d->baud = pick_new(bauds, 8, active);
    add_row(g, 1, "ボーレート:", d->baud);

    static const char *const bits[] = {"8", "7"};
    d->data_bits = pick_new(bits, 2, last->data_bits == 7 ? 1 : 0);
    add_row(g, 2, "データ長:", d->data_bits);

    static const char *const par[] = {"なし", "偶数", "奇数"};
    d->parity = pick_new(par, 3, last->parity == 'E' ? 1 :
                                 last->parity == 'O' ? 2 : 0);
    add_row(g, 3, "パリティ:", d->parity);

    static const char *const stops[] = {"1", "2"};
    d->stop_bits = pick_new(stops, 2, last->stop_bits == 2 ? 1 : 0);
    add_row(g, 4, "ストップビット:", d->stop_bits);
    return g;
}

gboolean connect_dialog_run(GtkWindow *parent, ConnParams *out)
{
    ConnParams last;
    conn_params_init(&last);
    config_load_last(&last);

    GtkWidget *dlg = gtk_dialog_new_with_buttons(
        "新しい接続", parent, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
        "_キャンセル", GTK_RESPONSE_CANCEL,
        "_接続", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response(GTK_DIALOG(dlg), GTK_RESPONSE_OK);

    Dlg d;
    memset(&d, 0, sizeof(d));
    d.stack = gtk_stack_new();
    GtkWidget *sw = gtk_stack_switcher_new();
    gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(sw), GTK_STACK(d.stack));

    gtk_stack_add_titled(GTK_STACK(d.stack),
        GTK_WIDGET(net_page(&d, 0, 22, TRUE, &last)), "ssh", "SSH");
    gtk_stack_add_titled(GTK_STACK(d.stack),
        GTK_WIDGET(net_page(&d, 1, 23, FALSE, &last)), "telnet", "Telnet");
    gtk_stack_add_titled(GTK_STACK(d.stack),
        GTK_WIDGET(local_page(&d)), "local", "ローカル");
    gtk_stack_add_titled(GTK_STACK(d.stack),
        GTK_WIDGET(serial_page(&d, &last)), "serial", "シリアル");

    switch (last.type) {
    case CONN_TELNET: gtk_stack_set_visible_child_name(GTK_STACK(d.stack), "telnet"); break;
    case CONN_LOCAL:  gtk_stack_set_visible_child_name(GTK_STACK(d.stack), "local"); break;
    case CONN_SERIAL: gtk_stack_set_visible_child_name(GTK_STACK(d.stack), "serial"); break;
    default:          gtk_stack_set_visible_child_name(GTK_STACK(d.stack), "ssh"); break;
    }

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_pack_start(GTK_BOX(box), sw, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), d.stack, TRUE, TRUE, 0);
    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dlg));
    gtk_container_set_border_width(GTK_CONTAINER(content), 6);
    gtk_box_pack_start(GTK_BOX(content), box, TRUE, TRUE, 0);

    gtk_widget_show_all(dlg);
    gboolean ok = (gtk_dialog_run(GTK_DIALOG(dlg)) == GTK_RESPONSE_OK);
    if (ok) {
        const gchar *page = gtk_stack_get_visible_child_name(GTK_STACK(d.stack));
        if (g_strcmp0(page, "serial") == 0) {
            out->type = CONN_SERIAL;
            GtkWidget *de = g_object_get_data(G_OBJECT(d.device), "entry");
            out->device = g_strdup(gtk_entry_get_text(GTK_ENTRY(de)));
            static const guint baud_vals[] = {
                9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600,
            };
            out->baud = baud_vals[pick_index(d.baud)];
            out->data_bits = pick_index(d.data_bits) == 1 ? 7 : 8;
            int pi = pick_index(d.parity);
            out->parity = pi == 1 ? 'E' : pi == 2 ? 'O' : 'N';
            out->stop_bits = pick_index(d.stop_bits) == 1 ? 2 : 1;
        } else if (g_strcmp0(page, "local") == 0) {
            out->type = CONN_LOCAL;
        } else {
            int idx = g_strcmp0(page, "telnet") == 0 ? 1 : 0;
            out->type = idx == 1 ? CONN_TELNET : CONN_SSH;
            out->host = g_strdup(gtk_entry_get_text(GTK_ENTRY(d.host[idx])));
            out->port = (guint16)gtk_spin_button_get_value_as_int(
                GTK_SPIN_BUTTON(d.port[idx]));
            if (out->type == CONN_SSH) {
                const char *u = gtk_entry_get_text(GTK_ENTRY(d.user));
                GtkWidget *ke = g_object_get_data(G_OBJECT(d.keyfile), "entry");
                const char *k = gtk_entry_get_text(GTK_ENTRY(ke));
                out->user = (*u != '\0') ? g_strdup(u) : NULL;
                out->keyfile = (*k != '\0') ? g_strdup(k) : NULL;
            }
        }
    }
    gtk_widget_destroy(dlg);
    conn_params_clear(&last);
    return ok;
}
