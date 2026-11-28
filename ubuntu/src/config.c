#include "session.h"

static gchar *config_path(void)
{
    return g_build_filename(g_get_user_config_dir(),
                            "tera-term-ubuntu", "config.ini", NULL);
}

void conn_params_init(ConnParams *p)
{
    memset(p, 0, sizeof(*p));
    p->type = CONN_SSH;
    p->port = 22;
    p->baud = 115200;
    p->data_bits = 8;
    p->parity = 'N';
    p->stop_bits = 1;
}

void conn_params_clear(ConnParams *p)
{
    g_free(p->host);
    g_free(p->user);
    g_free(p->keyfile);
    g_free(p->device);
    g_free(p->name);
    p->host = p->user = p->keyfile = p->device = p->name = NULL;
}

void config_load_last(ConnParams *p)
{
    gchar *path = config_path();
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        p->type = (ConnType)g_key_file_get_integer(kf, "last", "type", NULL);
        g_free(p->host);
        p->host = g_key_file_get_string(kf, "last", "host", NULL);
        p->port = (guint16)g_key_file_get_integer(kf, "last", "port", NULL);
        g_free(p->user);
        p->user = g_key_file_get_string(kf, "last", "user", NULL);
        g_free(p->device);
        p->device = g_key_file_get_string(kf, "last", "device", NULL);
        guint b = (guint)g_key_file_get_integer(kf, "last", "baud", NULL);
        if (b != 0) {
            p->baud = b;
        }
        if (p->port == 0) {
            p->port = 22;
        }
    }
    g_key_file_free(kf);
    g_free(path);
}

gchar *config_load_font(void)
{
    gchar *path = config_path();
    GKeyFile *kf = g_key_file_new();
    gchar *font = NULL;
    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        font = g_key_file_get_string(kf, "ui", "font", NULL);
    }
    g_key_file_free(kf);
    g_free(path);
    return font;
}

void config_save_font(const char *font)
{
    gchar *path = config_path();
    GKeyFile *kf = g_key_file_new();
    g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL);
    g_key_file_set_string(kf, "ui", "font", font);
    gchar *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    gchar *data = g_key_file_to_data(kf, NULL, NULL);
    g_file_set_contents(path, data, -1, NULL);
    g_free(data);
    g_free(dir);
    g_free(path);
    g_key_file_free(kf);
}

void config_save_last(const ConnParams *p)
{
    /* 既存の設定 (フォント等) を消さないよう、まず読み込んでから更新する */
    gchar *path = config_path();
    GKeyFile *kf = g_key_file_new();
    g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL);
    g_key_file_set_integer(kf, "last", "type", (int)p->type);
    if (p->host != NULL) {
        g_key_file_set_string(kf, "last", "host", p->host);
    }
    g_key_file_set_integer(kf, "last", "port", (int)p->port);
    if (p->user != NULL) {
        g_key_file_set_string(kf, "last", "user", p->user);
    }
    if (p->device != NULL) {
        g_key_file_set_string(kf, "last", "device", p->device);
    }
    g_key_file_set_integer(kf, "last", "baud", (int)p->baud);

    gchar *dir = g_path_get_dirname(path);
    g_mkdir_with_parents(dir, 0700);
    gchar *data = g_key_file_to_data(kf, NULL, NULL);
    g_file_set_contents(path, data, -1, NULL);
    g_free(data);
    g_free(dir);
    g_free(path);
    g_key_file_free(kf);
}
