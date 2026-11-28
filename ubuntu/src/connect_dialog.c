#include "session.h"
#include "serial.h"

typedef struct {
    GtkWidget *stack;
    /* SSH / Telnet / TCP 共通 */
    GtkWidget *host[3];
    GtkWidget *port[3];
    GtkWidget *user;
    GtkWidget *keyfile;
    /* Serial */
    GtkWidget *device;
    GtkWidget *baud;
    GtkWidget *data_bits;
    GtkWidget *parity;
    GtkWidget *stop_bits;
} Dlg;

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
        d->keyfile = entry(NULL);
        add_row(g, 3, "秘密鍵 (-i):", d->keyfile);
    }
    return g;
}

static GtkGrid *serial_page(Dlg *d, const ConnParams *last)
{
    GtkGrid *g = GTK_GRID(gtk_grid_new());
    gtk_grid_set_row_spacing(g, 8);
    gtk_grid_set_column_spacing(g, 8);
    gtk_container_set_border_width(GTK_CONTAINER(g), 12);

    d->device = gtk_combo_box_text_new_with_entry();
    gchar **devs = serial_list_devices();
    for (gchar **p = devs; *p != NULL; p++) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->device), *p);
    }
    g_strfreev(devs);
    GtkWidget *de = gtk_bin_get_child(GTK_BIN(d->device));
    gtk_entry_set_text(GTK_ENTRY(de),
                       last->device != NULL ? last->device : "/dev/ttyUSB0");
    add_row(g, 0, "デバイス:", d->device);

    d->baud = gtk_combo_box_text_new();
    static const char *const bauds[] = {
        "9600", "19200", "38400", "57600", "115200",
        "230400", "460800", "921600",
    };
    int active = 4;
    for (int i = 0; i < 8; i++) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->baud), bauds[i]);
        if ((guint)g_ascii_strtoull(bauds[i], NULL, 10) == last->baud) {
            active = i;
        }
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(d->baud), active);
    add_row(g, 1, "ボーレート:", d->baud);

    d->data_bits = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->data_bits), "8");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->data_bits), "7");
    gtk_combo_box_set_active(GTK_COMBO_BOX(d->data_bits),
                             last->data_bits == 7 ? 1 : 0);
    add_row(g, 2, "データ長:", d->data_bits);

    d->parity = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->parity), "なし");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->parity), "偶数");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->parity), "奇数");
    gtk_combo_box_set_active(GTK_COMBO_BOX(d->parity),
                             last->parity == 'E' ? 1 :
                             last->parity == 'O' ? 2 : 0);
    add_row(g, 3, "パリティ:", d->parity);

    d->stop_bits = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->stop_bits), "1");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(d->stop_bits), "2");
    gtk_combo_box_set_active(GTK_COMBO_BOX(d->stop_bits),
                             last->stop_bits == 2 ? 1 : 0);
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
        GTK_WIDGET(net_page(&d, 2, 23, FALSE, &last)), "tcp", "TCP (生)");
    gtk_stack_add_titled(GTK_STACK(d.stack),
        GTK_WIDGET(serial_page(&d, &last)), "serial", "シリアル");

    switch (last.type) {
    case CONN_TELNET: gtk_stack_set_visible_child_name(GTK_STACK(d.stack), "telnet"); break;
    case CONN_TCP:    gtk_stack_set_visible_child_name(GTK_STACK(d.stack), "tcp"); break;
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
            out->device = g_strdup(gtk_entry_get_text(
                GTK_ENTRY(gtk_bin_get_child(GTK_BIN(d.device)))));
            gchar *b = gtk_combo_box_text_get_active_text(
                GTK_COMBO_BOX_TEXT(d.baud));
            out->baud = (guint)g_ascii_strtoull(b, NULL, 10);
            g_free(b);
            out->data_bits =
                gtk_combo_box_get_active(GTK_COMBO_BOX(d.data_bits)) == 1 ? 7 : 8;
            int pi = gtk_combo_box_get_active(GTK_COMBO_BOX(d.parity));
            out->parity = pi == 1 ? 'E' : pi == 2 ? 'O' : 'N';
            out->stop_bits =
                gtk_combo_box_get_active(GTK_COMBO_BOX(d.stop_bits)) == 1 ? 2 : 1;
        } else {
            int idx = g_strcmp0(page, "telnet") == 0 ? 1 :
                      g_strcmp0(page, "tcp") == 0 ? 2 : 0;
            out->type = idx == 1 ? CONN_TELNET :
                        idx == 2 ? CONN_TCP : CONN_SSH;
            out->host = g_strdup(gtk_entry_get_text(GTK_ENTRY(d.host[idx])));
            out->port = (guint16)gtk_spin_button_get_value_as_int(
                GTK_SPIN_BUTTON(d.port[idx]));
            if (out->type == CONN_SSH) {
                const char *u = gtk_entry_get_text(GTK_ENTRY(d.user));
                const char *k = gtk_entry_get_text(GTK_ENTRY(d.keyfile));
                out->user = (*u != '\0') ? g_strdup(u) : NULL;
                out->keyfile = (*k != '\0') ? g_strdup(k) : NULL;
            }
        }
    }
    gtk_widget_destroy(dlg);
    conn_params_clear(&last);
    return ok;
}
