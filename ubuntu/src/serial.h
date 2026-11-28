#ifndef SERIAL_H
#define SERIAL_H

#include <glib.h>

/* シリアルポートを開いて termios を設定する。
 * 成功時は fd (>=0)、失敗時は -1 を返し err をセットする。 */
int serial_open(const char *device, guint baud, guint data_bits,
                char parity, guint stop_bits, GError **err);

/* 接続ダイアログのデバイス候補用: /dev/ttyUSB*, /dev/ttyACM*, /dev/ttyS* を列挙。
 * 返り値は g_free で解放する NULL 終端の配列。 */
gchar **serial_list_devices(void);

#endif /* SERIAL_H */
