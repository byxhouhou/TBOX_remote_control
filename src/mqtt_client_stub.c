#include "tbox_remote.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct tbox_mqtt_client {
    tbox_mqtt_message_fn callback;
    void *user_data;
    char topic[TBOX_MQTT_TOPIC_MAX];
};

/* 创建 MQTT stub 客户端对象，保存回调和订阅主题等测试状态。 */
static tbox_mqtt_client_t *stub_create(void)
{
    return (tbox_mqtt_client_t *)calloc(1, sizeof(tbox_mqtt_client_t));
}

/* 销毁 MQTT stub 客户端对象并释放内存。 */
static void stub_destroy(tbox_mqtt_client_t *client)
{
    free(client);
}

/* 模拟 MQTT 连接动作，仅校验主机和端口参数是否合法。 */
static int stub_connect(tbox_mqtt_client_t *client, const char *host, uint16_t port)
{
    if (!client || !host || port == 0) {
        return TBOX_ERR_INVALID_ARG;
    }
    return TBOX_OK;
}

/* 记录 stub 订阅主题，真实 MQTT 适配器应在这里调用 broker 订阅接口。 */
static int stub_subscribe(tbox_mqtt_client_t *client, const char *topic)
{
    if (!client || !topic || strlen(topic) >= sizeof(client->topic)) {
        return TBOX_ERR_INVALID_ARG;
    }

    strcpy(client->topic, topic);
    return TBOX_OK;
}

/* 保存 MQTT 消息回调，后续 stub 注入消息时会间接触发该回调。 */
static int stub_set_message_callback(
    tbox_mqtt_client_t *client,
    tbox_mqtt_message_fn callback,
    void *user_data)
{
    if (!client || !callback) {
        return TBOX_ERR_INVALID_ARG;
    }

    client->callback = callback;
    client->user_data = user_data;
    return TBOX_OK;
}

/* stub 的网络循环占位函数，真实适配器应在这里驱动 MQTT 收发。 */
static int stub_loop_once(tbox_mqtt_client_t *client, int timeout_ms)
{
    (void)client;
    (void)timeout_ms;
    return TBOX_OK;
}

/* 返回 MQTT stub 操作表，供远控核心按统一 MQTT 接口调用。 */
const tbox_mqtt_ops_t *tbox_mqtt_stub_ops(void)
{
    static const tbox_mqtt_ops_t ops = {
        stub_create,
        stub_destroy,
        stub_connect,
        stub_subscribe,
        stub_set_message_callback,
        stub_loop_once
    };
    return &ops;
}

/* 向远控模块注入一条模拟 MQTT 消息，用于本地测试接收处理链路。 */
int tbox_mqtt_stub_inject(
    tbox_remote_t *remote,
    const char *topic,
    const char *payload)
{
    if (!remote || !topic || !payload) {
        return TBOX_ERR_INVALID_ARG;
    }

    return tbox_remote_handle_mqtt_payload(
        remote,
        topic,
        (const uint8_t *)payload,
        strlen(payload));
}
