#include "ap3216c.h"
#include "timestamp.h"
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

int ap_open(const char *path)
{
    /* 21_iic 的 open 会复位芯片，整个会话只执行一次。 */
    return open(path, O_RDWR | O_CLOEXEC);
}

int ap_read(int fd, SensorSample *sample)
{
    /* 原驱动无视 cnt，必须提供完整的 6 字节。IR 和 PS 最多 10 位，
     * 用非法初值识别真正的 EOF 或未复制数据，不能把全零正常样本丢掉。 */
    uint16_t data[3] = { UINT16_MAX, 0, UINT16_MAX };
    ssize_t n;
    do {
        n = read(fd, data, sizeof(data));
    } while (n < 0 && errno == EINTR);
    if (n < 0)
        return -1;
    sample->ts_ns = mono_ns();
    /* 兼容 21_iic 成功返回 0 和修正后返回 6 的两种驱动。 */
    if ((n != 0 && n != (ssize_t)sizeof(data)) ||
        data[0] > 1023 || data[2] > 1023) {
        errno = EIO;
        return -1;
    }
    sample->ir = data[0];
    sample->als = data[1];
    sample->ps = data[2];
    return 0;
}
