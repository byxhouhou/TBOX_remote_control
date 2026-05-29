#include "tbox_remote.h"

#include <stdio.h>

/* 示例业务通知回调：打印远控模块上报的 MQTT、CAN、NAD 和异常事件。 */
static void business_notify(const tbox_event_t *event, void *user_data)
{
    (void)user_data;

    switch (event->type) {
    case TBOX_EVENT_MQTT_CONNECTED:
        puts("[notify] mqtt connected");
        break;
    case TBOX_EVENT_MQTT_MESSAGE:
        printf("[notify] mqtt message topic=%s len=%lu\n",
            event->topic ? event->topic : "",
            (unsigned long)event->payload_len);
        break;
    case TBOX_EVENT_MQTT_NETWORK_ERROR:
        printf("[notify] mqtt network error status=%d message=%s\n",
            event->status,
            event->message ? event->message : "");
        break;
    case TBOX_EVENT_CAN_FORWARD_OK:
        printf("[notify] can forwarded id=0x%X dlc=%u\n",
            event->can_frame->can_id,
            event->can_frame->dlc);
        break;
    case TBOX_EVENT_CAN_REPLY_OK:
        printf("[notify] can reply ok id=0x%X dlc=%u\n",
            event->can_frame->can_id,
            event->can_frame->dlc);
        break;
    case TBOX_EVENT_CAN_REPLY_TIMEOUT:
    case TBOX_EVENT_CAN_REPLY_INVALID:
        printf("[notify] can reply error status=%d message=%s\n",
            event->status,
            event->message ? event->message : "");
        break;
    case TBOX_EVENT_NAD_REPLY_OK:
        printf("[notify] nad reply ok message=%s\n",
            event->message ? event->message : "");
        break;
    case TBOX_EVENT_NAD_REPLY_TIMEOUT:
    case TBOX_EVENT_NAD_REPLY_ERROR:
        printf("[notify] nad reply error status=%d message=%s\n",
            event->status,
            event->message ? event->message : "");
        break;
    case TBOX_EVENT_ERROR:
        printf("[notify] error status=%d message=%s\n",
            event->status,
            event->message ? event->message : "");
        break;
    default:
        break;
    }
}

/* 示例程序入口：初始化远控模块，并注入一条模拟 MQTT 远控 CAN 指令。 */
int main(void)
{
    tbox_remote_t *remote = NULL;
    tbox_remote_config_t config = {
        "127.0.0.1",
        1883,
        "tbox/remote/can",
        "can0",
        tbox_mqtt_stub_ops(),
        tbox_socketcan_ops(),
        business_notify,
        NULL,
        TBOX_DEFAULT_MAX_PAYLOAD_LEN,
        0x456,
        1000,
        1000
    };

    if (tbox_remote_init(&remote, &config) != TBOX_OK) {
        puts("init failed");
        return 1;
    }

    if (tbox_remote_start(remote) != TBOX_OK) {
        puts("start failed");
        tbox_remote_deinit(remote);
        return 1;
    }

    (void)tbox_mqtt_stub_inject(remote, "tbox/remote/can", "CAN:123:1122334455667788");

    tbox_remote_deinit(remote);
    return 0;
}
