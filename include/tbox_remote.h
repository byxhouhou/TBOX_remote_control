#ifndef TBOX_REMOTE_H
#define TBOX_REMOTE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TBOX_CAN_MAX_DLEN 8
#define TBOX_MQTT_TOPIC_MAX 128
#define TBOX_DEFAULT_MAX_PAYLOAD_LEN 128

typedef enum {
    TBOX_OK = 0,
    TBOX_ERR_INVALID_ARG = -1,
    TBOX_ERR_NO_MEMORY = -2,
    TBOX_ERR_IO = -3,
    TBOX_ERR_PARSE = -4,
    TBOX_ERR_NOT_SUPPORTED = -5,
    TBOX_ERR_NETWORK = -6,
    TBOX_ERR_TIMEOUT = -7,
    TBOX_ERR_CAN_REPLY = -8,
    TBOX_ERR_NAD_REPLY = -9,
    TBOX_ERR_TOPIC_MISMATCH = -10,
    TBOX_ERR_PAYLOAD_TOO_LARGE = -11,
    TBOX_ERR_BUSY = -12
} tbox_status_t;

typedef enum {
    TBOX_EVENT_MQTT_CONNECTED = 1,
    TBOX_EVENT_MQTT_DISCONNECTED,
    TBOX_EVENT_MQTT_MESSAGE,
    TBOX_EVENT_MQTT_NETWORK_ERROR,
    TBOX_EVENT_CAN_FORWARD_OK,
    TBOX_EVENT_CAN_REPLY_OK,
    TBOX_EVENT_CAN_REPLY_TIMEOUT,
    TBOX_EVENT_CAN_REPLY_INVALID,
    TBOX_EVENT_NAD_REPLY_OK,
    TBOX_EVENT_NAD_REPLY_TIMEOUT,
    TBOX_EVENT_NAD_REPLY_ERROR,
    TBOX_EVENT_ERROR
} tbox_event_type_t;

typedef struct {
    uint32_t can_id;
    uint8_t data[TBOX_CAN_MAX_DLEN];
    uint8_t dlc;
    uint8_t extended;
} tbox_can_frame_t;

typedef struct {
    tbox_event_type_t type;
    const char *topic;
    const uint8_t *payload;
    size_t payload_len;
    const tbox_can_frame_t *can_frame;
    int status;
    const char *message;
} tbox_event_t;

typedef void (*tbox_business_notify_fn)(const tbox_event_t *event, void *user_data);

typedef struct tbox_mqtt_client tbox_mqtt_client_t;
typedef struct tbox_can_bus tbox_can_bus_t;
typedef struct tbox_remote tbox_remote_t;

typedef void (*tbox_mqtt_message_fn)(
    const char *topic,
    const uint8_t *payload,
    size_t payload_len,
    void *user_data);

typedef struct {
    tbox_mqtt_client_t *(*create)(void);
    void (*destroy)(tbox_mqtt_client_t *client);
    int (*connect)(tbox_mqtt_client_t *client, const char *host, uint16_t port);
    int (*subscribe)(tbox_mqtt_client_t *client, const char *topic);
    int (*set_message_callback)(
        tbox_mqtt_client_t *client,
        tbox_mqtt_message_fn callback,
        void *user_data);
    int (*loop_once)(tbox_mqtt_client_t *client, int timeout_ms);
} tbox_mqtt_ops_t;

typedef struct {
    tbox_can_bus_t *(*open)(const char *ifname);
    void (*close)(tbox_can_bus_t *bus);
    int (*send)(tbox_can_bus_t *bus, const tbox_can_frame_t *frame);
} tbox_can_ops_t;

typedef struct {
    const char *mqtt_host;
    uint16_t mqtt_port;
    const char *mqtt_topic;
    const char *can_ifname;
    const tbox_mqtt_ops_t *mqtt_ops;
    const tbox_can_ops_t *can_ops;
    tbox_business_notify_fn notify;
    void *notify_user_data;

    /* 单条 MQTT payload 最大长度，传 0 时使用 TBOX_DEFAULT_MAX_PAYLOAD_LEN。 */
    size_t max_payload_len;

    /* 期望的 CAN 回复 ID；传 0 表示不校验回复 ID。 */
    uint32_t expected_can_reply_id;

    /* CAN 回复超时时间，传 0 表示不等待 CAN 回复。 */
    uint32_t can_reply_timeout_ms;

    /* NAD 侧业务回复超时时间，传 0 表示不等待 NAD 业务回复。 */
    uint32_t nad_reply_timeout_ms;
} tbox_remote_config_t;

/* 初始化远控上下文，保存 MQTT、CAN、业务通知和异常策略配置。 */
int tbox_remote_init(tbox_remote_t **remote, const tbox_remote_config_t *config);

/* 释放远控上下文，并关闭已创建的 MQTT 客户端和 CAN 总线句柄。 */
void tbox_remote_deinit(tbox_remote_t *remote);

/* 启动远控模块，创建适配器实例、连接 MQTT、订阅主题并打开 CAN。 */
int tbox_remote_start(tbox_remote_t *remote);

/* 驱动 MQTT 客户端处理一次网络循环，并同步检查 CAN/NAD 回复超时。 */
int tbox_remote_poll(tbox_remote_t *remote, int timeout_ms);

/* 处理一条 MQTT 下发数据，完成业务通知、CAN 报文解析和 CAN 转发。 */
int tbox_remote_handle_mqtt_payload(
    tbox_remote_t *remote,
    const char *topic,
    const uint8_t *payload,
    size_t payload_len);

/* 输入一条 CAN 回复，用于匹配远控请求并触发回复成功或异常通知。 */
int tbox_remote_handle_can_reply(tbox_remote_t *remote, const tbox_can_frame_t *frame);

/* 输入 NAD 侧业务处理结果，用于触发 NAD 回复成功或异常通知。 */
int tbox_remote_handle_nad_reply(tbox_remote_t *remote, int status, const char *message);

/* 主动检查 CAN/NAD 回复是否超时，now_ms 使用系统单调时间毫秒。 */
int tbox_remote_check_timeouts(tbox_remote_t *remote, uint64_t now_ms);

/* 获取示例 MQTT stub 适配器的操作表，用于本地测试或无真实 broker 的演示。 */
const tbox_mqtt_ops_t *tbox_mqtt_stub_ops(void);

/* 获取 SocketCAN 适配器的操作表，Linux 下用于向 can0/vcan0 等接口发帧。 */
const tbox_can_ops_t *tbox_socketcan_ops(void);

/* 向 MQTT stub 注入一条模拟消息，便于验证解析、转发和通知链路。 */
int tbox_mqtt_stub_inject(
    tbox_remote_t *remote,
    const char *topic,
    const char *payload);

#ifdef __cplusplus
}
#endif

#endif
