#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <linux/i2c-dev.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "ddc.h"

#define DDC_ADDRESS      0x37 // The monitor's DDC/CI address
#define EDID_ADDRESS     0x50
#define HOST_ADDRESS     0x51
#define DEST_CHECKSUM    0x6E // Write address of the monitor, for checksums
#define REPLY_CHECKSUM   0x50

#define OP_GET_VCP       0x01
#define OP_GET_VCP_REPLY 0x02
#define OP_SET_VCP       0x03

#define GET_REPLY_LENGTH 11
#define WAIT_AFTER_GET   (50 * 1000)
#define WAIT_AFTER_SET   (60 * 1000)
#define TRIES            3

G_DEFINE_QUARK(autodim-ddc-error-quark, autodim_ddc_error)

//
// PACKETS
//
static guint8 checksum(
    guint8        start,
    const guint8* bytes,
    gsize         length
)
{
    guint8 sum = start;

    for (gsize i = 0; i < length; i++)
    {
        sum ^= bytes[i];
    }

    return sum;
}

gsize autodim_ddc_build_get(
    guint8  vcp,
    guint8* buffer
)
{
    buffer[0] = HOST_ADDRESS;
    buffer[1] = 0x80 | 2;
    buffer[2] = OP_GET_VCP;
    buffer[3] = vcp;
    buffer[4] = checksum(DEST_CHECKSUM, buffer, 4);

    return 5;
}

gsize autodim_ddc_build_set(
    guint8  vcp,
    guint   value,
    guint8* buffer
)
{
    buffer[0] = HOST_ADDRESS;
    buffer[1] = 0x80 | 4;
    buffer[2] = OP_SET_VCP;
    buffer[3] = vcp;
    buffer[4] = (value >> 8) & 0xFF;
    buffer[5] = value & 0xFF;
    buffer[6] = checksum(DEST_CHECKSUM, buffer, 6);

    return 7;
}

gboolean autodim_ddc_parse_get_reply(
    const guint8* reply,
    gsize         length,
    guint8        vcp,
    guint*        current,
    guint*        maximum
)
{
    if (
        length < GET_REPLY_LENGTH           ||
        reply[0] != DEST_CHECKSUM           ||
        reply[1] != (0x80 | 8)              ||
        reply[2] != OP_GET_VCP_REPLY        ||
        reply[3] != 0x00                    || // Result: no error
        reply[4] != vcp                     ||
        checksum(REPLY_CHECKSUM, reply, 10) != reply[10]
    )
    {
        return FALSE;
    }

    *maximum = (reply[6] << 8) | reply[7];
    *current = (reply[8] << 8) | reply[9];

    return *maximum > 0;
}

//
// I2C
//
static gboolean has_edid(
    gint fd
)
{
    static const guint8 header[8] =
        { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };

    guint8 offset = 0;
    guint8 edid[8];

    return
        ioctl(fd, I2C_SLAVE, EDID_ADDRESS) == 0 &&
        write(fd, &offset, 1) == 1 &&
        read(fd, edid, sizeof(edid)) == sizeof(edid) &&
        memcmp(edid, header, sizeof(header)) == 0;
}

// Only video cards' buses: the others (eg. the chipset's SMBus) have
// memory and sensors on them, which must not be written to
//
static gboolean is_video_bus(
    const gchar* dev_name
)
{
    gchar*   path = g_strdup_printf("/sys/class/i2c-dev/%s/name", dev_name);
    gchar*   name = NULL;
    gboolean ret  = FALSE;

    if (g_file_get_contents(path, &name, NULL, NULL))
    {
        ret =
            !strstr(name, "SMBus")      &&
            !strstr(name, "DesignWare") &&
            !strstr(name, "Synopsys")   &&
            !strstr(name, "smbus");
    }

    g_free(name);
    g_free(path);

    return ret;
}

gint autodim_ddc_open_monitor(
    GError** error
)
{
    GDir*        dir       = g_dir_open("/sys/class/i2c-dev", 0, NULL);
    const gchar* entry;
    gboolean     no_access = FALSE;
    gint         found     = -1;

    while (dir && found < 0 && (entry = g_dir_read_name(dir)))
    {
        if (!is_video_bus(entry))
        {
            continue;
        }

        gchar* path = g_build_filename("/dev", entry, NULL);
        gint   fd   = open(path, O_RDWR | O_CLOEXEC);

        g_free(path);

        if (fd < 0)
        {
            no_access = no_access || errno == EACCES;
            continue;
        }

        guint current;
        guint maximum;

        if (
            has_edid(fd) &&
            autodim_ddc_get(
                fd, AUTODIM_VCP_BRIGHTNESS, &current, &maximum, NULL
            )
        )
        {
            found = fd;
        }
        else
        {
            close(fd);
        }
    }

    if (dir)
    {
        g_dir_close(dir);
    }

    if (found < 0)
    {
        if (no_access)
        {
            g_set_error_literal(
                error, AUTODIM_DDC_ERROR, AUTODIM_DDC_ERROR_NO_ACCESS,
                "Not allowed to use the I2C devices (join the i2c group)."
            );
        }
        else
        {
            g_set_error_literal(
                error, AUTODIM_DDC_ERROR, AUTODIM_DDC_ERROR_NO_MONITOR,
                "No monitor answered over DDC/CI."
            );
        }
    }

    return found;
}

gboolean autodim_ddc_get(
    gint     fd,
    guint8   vcp,
    guint*   current,
    guint*   maximum,
    GError** error
)
{
    guint8 request[8];
    guint8 reply[GET_REPLY_LENGTH + 4];
    gsize  length = autodim_ddc_build_get(vcp, request);

    for (gint i = 0; i < TRIES; i++)
    {
        if (
            ioctl(fd, I2C_SLAVE, DDC_ADDRESS) == 0 &&
            write(fd, request, length) == (gssize) length
        )
        {
            g_usleep(WAIT_AFTER_GET);

            if (
                read(fd, reply, GET_REPLY_LENGTH) == GET_REPLY_LENGTH &&
                autodim_ddc_parse_get_reply(
                    reply, GET_REPLY_LENGTH, vcp, current, maximum
                )
            )
            {
                return TRUE;
            }
        }

        g_usleep(WAIT_AFTER_GET);
    }

    g_set_error_literal(
        error, AUTODIM_DDC_ERROR, AUTODIM_DDC_ERROR_FAILED,
        "The monitor didn't answer."
    );

    return FALSE;
}

gboolean autodim_ddc_set(
    gint     fd,
    guint8   vcp,
    guint    value,
    GError** error
)
{
    guint8 request[8];
    gsize  length = autodim_ddc_build_set(vcp, value, request);

    for (gint i = 0; i < TRIES; i++)
    {
        if (
            ioctl(fd, I2C_SLAVE, DDC_ADDRESS) == 0 &&
            write(fd, request, length) == (gssize) length
        )
        {
            g_usleep(WAIT_AFTER_SET);
            return TRUE;
        }

        g_usleep(WAIT_AFTER_SET);
    }

    g_set_error_literal(
        error, AUTODIM_DDC_ERROR, AUTODIM_DDC_ERROR_FAILED,
        "The monitor didn't take the brightness."
    );

    return FALSE;
}
