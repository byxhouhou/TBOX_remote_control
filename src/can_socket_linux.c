#include "tbox_remote.h"

#ifdef __linux__
#include <errno.h>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

struct tbox_can_bus {
    int fd;
};

/* 打开 Linux SocketCAN 接口，绑定到指定 CAN 网卡名称。 */
static tbox_can_bus_t *socketcan_open(const char *ifname)
{
    struct ifreq ifr;
    struct sockaddr_can addr;
    tbox_can_bus_t *bus;

    if (!ifname) {
        return NULL;
    }

    bus = (tbox_can_bus_t *)calloc(1, sizeof(*bus));
    if (!bus) {
        return NULL;
    }

    bus->fd = socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (bus->fd < 0) {
        free(bus);
        return NULL;
    }

    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, ifname, IFNAMSIZ - 1);
    if (ioctl(bus->fd, SIOCGIFINDEX, &ifr) < 0) {
        close(bus->fd);
        free(bus);
        return NULL;
    }

    memset(&addr, 0, sizeof(addr));
    addr.can_family = AF_CAN;
    addr.can_ifindex = ifr.ifr_ifindex;

    if (bind(bus->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(bus->fd);
        free(bus);
        return NULL;
    }

    return bus;
}

/* 关闭 SocketCAN 文件描述符并释放 CAN 总线对象。 */
static void socketcan_close(tbox_can_bus_t *bus)
{
    if (!bus) {
        return;
    }
    if (bus->fd >= 0) {
        close(bus->fd);
    }
    free(bus);
}

/* 将通用 CAN 帧转换为 Linux can_frame 并写入 SocketCAN。 */
static int socketcan_send(tbox_can_bus_t *bus, const tbox_can_frame_t *frame)
{
    struct can_frame out;
    ssize_t written;

    if (!bus || !frame || frame->dlc > TBOX_CAN_MAX_DLEN) {
        return TBOX_ERR_INVALID_ARG;
    }

    memset(&out, 0, sizeof(out));
    out.can_id = frame->can_id;
    if (frame->extended) {
        out.can_id |= CAN_EFF_FLAG;
    }
    out.can_dlc = frame->dlc;
    memcpy(out.data, frame->data, frame->dlc);

    written = write(bus->fd, &out, sizeof(out));
    return written == (ssize_t)sizeof(out) ? TBOX_OK : TBOX_ERR_IO;
}

#else
#include <stdlib.h>

struct tbox_can_bus {
    int unused;
};

/* 非 Linux 平台的占位打开函数，用于保持示例工程可编译。 */
static tbox_can_bus_t *socketcan_open(const char *ifname)
{
    (void)ifname;
    return (tbox_can_bus_t *)calloc(1, sizeof(tbox_can_bus_t));
}

/* 非 Linux 平台的占位关闭函数，释放占位 CAN 总线对象。 */
static void socketcan_close(tbox_can_bus_t *bus)
{
    free(bus);
}

/* 非 Linux 平台不支持 SocketCAN 发送，固定返回不支持错误码。 */
static int socketcan_send(tbox_can_bus_t *bus, const tbox_can_frame_t *frame)
{
    (void)bus;
    (void)frame;
    return TBOX_ERR_NOT_SUPPORTED;
}
#endif

/* 返回 SocketCAN 适配器操作表，供远控核心通过统一 CAN 接口调用。 */
const tbox_can_ops_t *tbox_socketcan_ops(void)
{
    static const tbox_can_ops_t ops = {
        socketcan_open,
        socketcan_close,
        socketcan_send
    };
    return &ops;
}
