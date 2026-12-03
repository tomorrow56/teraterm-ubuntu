#define _DEFAULT_SOURCE /* cfmakeraw */

#include "serial.h"
#include "session.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static speed_t baud_to_speed(guint baud)
{
    switch (baud) {
    case 300:    return B300;
    case 1200:   return B1200;
    case 2400:   return B2400;
    case 4800:   return B4800;
    case 9600:   return B9600;
    case 19200:  return B19200;
    case 38400:  return B38400;
    case 57600:  return B57600;
    case 115200: return B115200;
#ifdef B230400
    case 230400: return B230400;
#endif
#ifdef B460800
    case 460800: return B460800;
#endif
#ifdef B921600
    case 921600: return B921600;
#endif
    default:     return B0;
    }
}

int serial_open(const char *device, guint baud, guint data_bits,
                char parity, guint stop_bits, GError **err)
{
    int fd = open(device, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                    "%s を開けません: %s", device, g_strerror(errno));
        return -1;
    }

    struct termios tio;
    if (tcgetattr(fd, &tio) != 0) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                    "tcgetattr に失敗: %s", g_strerror(errno));
        close(fd);
        return -1;
    }

    cfmakeraw(&tio);

    speed_t sp = baud_to_speed(baud);
    if (sp == B0) {
        g_set_error(err, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "未対応のボーレート: %u", baud);
        close(fd);
        return -1;
    }
    cfsetispeed(&tio, sp);
    cfsetospeed(&tio, sp);

    tio.c_cflag &= (tcflag_t)~CSIZE;
    tio.c_cflag |= (data_bits == 7) ? CS7 : CS8;

    switch (parity) {
    case 'E': tio.c_cflag |= PARENB; tio.c_cflag &= (tcflag_t)~PARODD; break;
    case 'O': tio.c_cflag |= PARENB | PARODD; break;
    default:  tio.c_cflag &= (tcflag_t)~PARENB; break;
    }

    if (stop_bits == 2) {
        tio.c_cflag |= CSTOPB;
    } else {
        tio.c_cflag &= (tcflag_t)~CSTOPB;
    }

    tio.c_cflag |= CLOCAL | CREAD;
    tio.c_iflag &= (tcflag_t)~(IXON | IXOFF | IXANY);

    if (tcsetattr(fd, TCSANOW, &tio) != 0) {
        g_set_error(err, G_IO_ERROR, g_io_error_from_errno(errno),
                    "tcsetattr に失敗: %s", g_strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

gchar **serial_list_devices(void)
{
    static const char *const patterns[] = {
        "/dev/ttyUSB*", "/dev/ttyACM*", "/dev/ttyS*",
        "/dev/ttyAMA*", "/dev/ttyTHS*", "/dev/cu.*",
    };
    GPtrArray *arr = g_ptr_array_new();
    for (guint i = 0; i < G_N_ELEMENTS(patterns); i++) {
        glob_t g;
        if (glob(patterns[i], 0, NULL, &g) == 0) {
            for (gsize j = 0; j < g.gl_pathc; j++) {
                g_ptr_array_add(arr, g_strdup(g.gl_pathv[j]));
            }
        }
        globfree(&g);
    }
    g_ptr_array_add(arr, NULL);
    return (gchar **)g_ptr_array_free(arr, FALSE);
}
