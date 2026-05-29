#include "tbox_remote.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <time.h>
#endif

struct tbox_remote {
    tbox_remote_config_t config;
    tbox_mqtt_client_t *mqtt;
    tbox_can_bus_t *can;
    int started;
    int pending_can_reply;
    int pending_nad_reply;
    uint64_t can_reply_deadline_ms;
    uint64_t nad_reply_deadline_ms;
    tbox_can_frame_t last_request_frame;
};

/* 获取系统单调时间毫秒，用于回复超时判断。 */
static uint64_t monotonic_ms(void)
{
#if defined(_WIN32)
    return (uint64_t)GetTickCount64();
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return ((uint64_t)ts.tv_sec * 1000u) + ((uint64_t)ts.tv_nsec / 1000000u);
#endif
}

/* 向已注册的业务模块发送事件通知；未注册通知函数时直接忽略。 */
static void notify_event(tbox_remote_t *remote, const tbox_event_t *event)
{
    if (remote && remote->config.notify) {
        remote->config.notify(event, remote->config.notify_user_data);
    }
}

/* 构造并上报一个事件，减少各类异常分支的重复代码。 */
static void publish_event(
    tbox_remote_t *remote,
    tbox_event_type_t type,
    int status,
    const char *message,
    const tbox_can_frame_t *frame)
{
    tbox_event_t event;

    memset(&event, 0, sizeof(event));
    event.type = type;
    event.status = status;
    event.message = message;
    event.can_frame = frame;
    notify_event(remote, &event);
}

/* 统一封装通用错误事件，便于上层记录日志或触发降级处理。 */
static void publish_error(tbox_remote_t *remote, int status, const char *message)
{
    publish_event(remote, TBOX_EVENT_ERROR, status, message, NULL);
}

/* 将单个十六进制字符转换为数值，非法字符返回 -1。 */
static int hex_value(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

/* 解析两个十六进制字符为一个字节，用于 CAN 数据域解析。 */
static int parse_hex_byte(const char *text, uint8_t *value)
{
    int high = hex_value(text[0]);
    int low = hex_value(text[1]);

    if (high < 0 || low < 0) {
        return TBOX_ERR_PARSE;
    }

    *value = (uint8_t)((high << 4) | low);
    return TBOX_OK;
}

/* 解析最多 8 位十六进制字符串为 32 位 CAN ID。 */
static int parse_u32_hex(const char *text, size_t len, uint32_t *value)
{
    size_t i;
    uint32_t parsed = 0;

    if (!text || len == 0 || len > 8 || !value) {
        return TBOX_ERR_PARSE;
    }

    for (i = 0; i < len; ++i) {
        int digit = hex_value(text[i]);
        if (digit < 0) {
            return TBOX_ERR_PARSE;
        }
        parsed = (parsed << 4) | (uint32_t)digit;
    }

    *value = parsed;
    return TBOX_OK;
}

/* 将 MQTT payload 的 CAN:<id>:<data> 文本格式解析为 CAN 帧结构。 */
static int parse_can_payload(const uint8_t *payload, size_t len, tbox_can_frame_t *frame)
{
    const char *text = (const char *)payload;
    const char *id_start;
    const char *id_end;
    const char *data_start;
    size_t id_len;
    size_t data_len;
    size_t i;

    if (!payload || !frame || len < 6 || strncmp(text, "CAN:", 4) != 0) {
        return TBOX_ERR_PARSE;
    }

    id_start = text + 4;
    id_end = memchr(id_start, ':', len - 4);
    if (!id_end) {
        return TBOX_ERR_PARSE;
    }

    id_len = (size_t)(id_end - id_start);
    data_start = id_end + 1;
    data_len = len - (size_t)(data_start - text);

    if (parse_u32_hex(id_start, id_len, &frame->can_id) != TBOX_OK) {
        return TBOX_ERR_PARSE;
    }

    if (data_len % 2 != 0 || data_len / 2 > TBOX_CAN_MAX_DLEN) {
        return TBOX_ERR_PARSE;
    }

    memset(frame->data, 0, sizeof(frame->data));
    frame->dlc = (uint8_t)(data_len / 2);
    frame->extended = frame->can_id > 0x7FFu;

    for (i = 0; i < frame->dlc; ++i) {
        if (parse_hex_byte(data_start + (i * 2), &frame->data[i]) != TBOX_OK) {
            return TBOX_ERR_PARSE;
        }
    }

    return TBOX_OK;
}

/* 判断 MQTT topic 是否匹配配置主题，避免误处理其他业务消息。 */
static int topic_matches(tbox_remote_t *remote, const char *topic)
{
    if (!remote->config.mqtt_topic || !topic) {
        return 0;
    }
    return strcmp(remote->config.mqtt_topic, topic) == 0;
}

/* CAN 转发成功后启动后续回复等待状态，包含 CAN 回复和 NAD 业务回复。 */
static void start_reply_watch(tbox_remote_t *remote, const tbox_can_frame_t *frame)
{
    uint64_t now = monotonic_ms();

    remote->last_request_frame = *frame;

    if (remote->config.can_reply_timeout_ms > 0u) {
        remote->pending_can_reply = 1;
        remote->can_reply_deadline_ms = now + remote->config.can_reply_timeout_ms;
    } else if (remote->config.nad_reply_timeout_ms > 0u) {
        remote->pending_nad_reply = 1;
        remote->nad_reply_deadline_ms = now + remote->config.nad_reply_timeout_ms;
    }
}

/* MQTT 适配器收到消息后的回调入口，转交给远控核心处理。 */
static void on_mqtt_message(
    const char *topic,
    const uint8_t *payload,
    size_t payload_len,
    void *user_data)
{
    (void)tbox_remote_handle_mqtt_payload(
        (tbox_remote_t *)user_data,
        topic,
        payload,
        payload_len);
}

/* 初始化远控上下文，校验配置并保存适配器、通知接口和异常策略。 */
int tbox_remote_init(tbox_remote_t **remote, const tbox_remote_config_t *config)
{
    tbox_remote_t *instance;

    if (!remote || !config || !config->mqtt_ops || !config->can_ops ||
        !config->mqtt_host || !config->mqtt_topic || !config->can_ifname) {
        return TBOX_ERR_INVALID_ARG;
    }

    instance = (tbox_remote_t *)calloc(1, sizeof(*instance));
    if (!instance) {
        return TBOX_ERR_NO_MEMORY;
    }

    instance->config = *config;
    if (instance->config.max_payload_len == 0u) {
        instance->config.max_payload_len = TBOX_DEFAULT_MAX_PAYLOAD_LEN;
    }

    *remote = instance;
    return TBOX_OK;
}

/* 销毁远控上下文，按需释放 MQTT 客户端、CAN 句柄和自身内存。 */
void tbox_remote_deinit(tbox_remote_t *remote)
{
    if (!remote) {
        return;
    }

    if (remote->mqtt && remote->config.mqtt_ops->destroy) {
        remote->config.mqtt_ops->destroy(remote->mqtt);
    }

    if (remote->can && remote->config.can_ops->close) {
        remote->config.can_ops->close(remote->can);
    }

    free(remote);
}

/* 启动远控模块，完成 MQTT 连接订阅和 CAN 总线打开流程。 */
int tbox_remote_start(tbox_remote_t *remote)
{
    int rc;

    if (!remote) {
        return TBOX_ERR_INVALID_ARG;
    }

    remote->mqtt = remote->config.mqtt_ops->create();
    remote->can = remote->config.can_ops->open(remote->config.can_ifname);
    if (!remote->mqtt || !remote->can) {
        publish_error(remote, TBOX_ERR_IO, "failed to create mqtt client or open can bus");
        return TBOX_ERR_IO;
    }

    rc = remote->config.mqtt_ops->set_message_callback(remote->mqtt, on_mqtt_message, remote);
    if (rc != TBOX_OK) {
        publish_error(remote, rc, "failed to set mqtt callback");
        return rc;
    }

    rc = remote->config.mqtt_ops->connect(
        remote->mqtt,
        remote->config.mqtt_host,
        remote->config.mqtt_port);
    if (rc != TBOX_OK) {
        publish_event(remote, TBOX_EVENT_MQTT_NETWORK_ERROR, TBOX_ERR_NETWORK,
            "failed to connect mqtt broker", NULL);
        return TBOX_ERR_NETWORK;
    }

    publish_event(remote, TBOX_EVENT_MQTT_CONNECTED, TBOX_OK, "mqtt connected", NULL);

    rc = remote->config.mqtt_ops->subscribe(remote->mqtt, remote->config.mqtt_topic);
    if (rc != TBOX_OK) {
        publish_event(remote, TBOX_EVENT_MQTT_NETWORK_ERROR, TBOX_ERR_NETWORK,
            "failed to subscribe mqtt topic", NULL);
        return TBOX_ERR_NETWORK;
    }

    remote->started = 1;
    return TBOX_OK;
}

/* 执行一次 MQTT 网络循环，同时将 loop 异常转换为网络异常事件。 */
int tbox_remote_poll(tbox_remote_t *remote, int timeout_ms)
{
    int rc;

    if (!remote || !remote->started || !remote->mqtt) {
        return TBOX_ERR_INVALID_ARG;
    }

    rc = remote->config.mqtt_ops->loop_once(remote->mqtt, timeout_ms);
    if (rc != TBOX_OK) {
        publish_event(remote, TBOX_EVENT_MQTT_NETWORK_ERROR, TBOX_ERR_NETWORK,
            "mqtt network loop failed", NULL);
        remote->started = 0;
        return TBOX_ERR_NETWORK;
    }

    return tbox_remote_check_timeouts(remote, monotonic_ms());
}

/* 处理 MQTT 下发内容：校验 topic/payload，解析并转发 CAN 帧。 */
int tbox_remote_handle_mqtt_payload(
    tbox_remote_t *remote,
    const char *topic,
    const uint8_t *payload,
    size_t payload_len)
{
    int rc;
    tbox_can_frame_t frame;
    tbox_event_t event;

    if (!remote || !topic || !payload) {
        return TBOX_ERR_INVALID_ARG;
    }

    if (!topic_matches(remote, topic)) {
        publish_error(remote, TBOX_ERR_TOPIC_MISMATCH, "mqtt topic mismatch");
        return TBOX_ERR_TOPIC_MISMATCH;
    }

    if (payload_len == 0u || payload_len > remote->config.max_payload_len) {
        publish_error(remote, TBOX_ERR_PAYLOAD_TOO_LARGE, "mqtt payload length invalid");
        return TBOX_ERR_PAYLOAD_TOO_LARGE;
    }

    if (remote->pending_can_reply || remote->pending_nad_reply) {
        publish_error(remote, TBOX_ERR_BUSY, "previous remote command is still pending");
        return TBOX_ERR_BUSY;
    }

    memset(&event, 0, sizeof(event));
    event.type = TBOX_EVENT_MQTT_MESSAGE;
    event.topic = topic;
    event.payload = payload;
    event.payload_len = payload_len;
    event.status = TBOX_OK;
    notify_event(remote, &event);

    rc = parse_can_payload(payload, payload_len, &frame);
    if (rc != TBOX_OK) {
        publish_error(remote, rc, "mqtt payload parse failed, expected CAN:<hex_id>:<hex_data>");
        return rc;
    }

    rc = remote->config.can_ops->send(remote->can, &frame);
    if (rc != TBOX_OK) {
        publish_error(remote, rc, "failed to forward can frame");
        return rc;
    }

    memset(&event, 0, sizeof(event));
    event.type = TBOX_EVENT_CAN_FORWARD_OK;
    event.topic = topic;
    event.can_frame = &frame;
    event.status = TBOX_OK;
    notify_event(remote, &event);

    start_reply_watch(remote, &frame);
    return TBOX_OK;
}

/* 处理 CAN 回复：匹配请求、校验回复 ID，并启动 NAD 业务回复等待。 */
int tbox_remote_handle_can_reply(tbox_remote_t *remote, const tbox_can_frame_t *frame)
{
    if (!remote || !frame) {
        return TBOX_ERR_INVALID_ARG;
    }

    if (!remote->pending_can_reply) {
        publish_event(remote, TBOX_EVENT_CAN_REPLY_INVALID, TBOX_ERR_CAN_REPLY,
            "unexpected can reply", frame);
        return TBOX_ERR_CAN_REPLY;
    }

    if (remote->config.expected_can_reply_id != 0u &&
        frame->can_id != remote->config.expected_can_reply_id) {
        publish_event(remote, TBOX_EVENT_CAN_REPLY_INVALID, TBOX_ERR_CAN_REPLY,
            "can reply id mismatch", frame);
        return TBOX_ERR_CAN_REPLY;
    }

    remote->pending_can_reply = 0;
    remote->can_reply_deadline_ms = 0u;
    publish_event(remote, TBOX_EVENT_CAN_REPLY_OK, TBOX_OK, "can reply ok", frame);

    if (remote->config.nad_reply_timeout_ms > 0u) {
        remote->pending_nad_reply = 1;
        remote->nad_reply_deadline_ms = monotonic_ms() + remote->config.nad_reply_timeout_ms;
    }

    return TBOX_OK;
}

/* 处理 NAD 侧业务回复：非 TBOX_OK 视为 NAD 业务异常并上报。 */
int tbox_remote_handle_nad_reply(tbox_remote_t *remote, int status, const char *message)
{
    if (!remote) {
        return TBOX_ERR_INVALID_ARG;
    }

    if (!remote->pending_nad_reply) {
        publish_event(remote, TBOX_EVENT_NAD_REPLY_ERROR, TBOX_ERR_NAD_REPLY,
            "unexpected nad business reply", NULL);
        return TBOX_ERR_NAD_REPLY;
    }

    remote->pending_nad_reply = 0;
    remote->nad_reply_deadline_ms = 0u;

    if (status != TBOX_OK) {
        publish_event(remote, TBOX_EVENT_NAD_REPLY_ERROR, status,
            message ? message : "nad business reply error", NULL);
        return TBOX_ERR_NAD_REPLY;
    }

    publish_event(remote, TBOX_EVENT_NAD_REPLY_OK, TBOX_OK,
        message ? message : "nad business reply ok", NULL);
    return TBOX_OK;
}

/* 检查 CAN 回复和 NAD 业务回复是否超时，超时后清理挂起状态并通知业务。 */
int tbox_remote_check_timeouts(tbox_remote_t *remote, uint64_t now_ms)
{
    if (!remote) {
        return TBOX_ERR_INVALID_ARG;
    }

    if (remote->pending_can_reply &&
        remote->can_reply_deadline_ms > 0u &&
        now_ms >= remote->can_reply_deadline_ms) {
        remote->pending_can_reply = 0;
        remote->can_reply_deadline_ms = 0u;
        publish_event(remote, TBOX_EVENT_CAN_REPLY_TIMEOUT, TBOX_ERR_TIMEOUT,
            "can reply timeout", &remote->last_request_frame);
        return TBOX_ERR_TIMEOUT;
    }

    if (remote->pending_nad_reply &&
        remote->nad_reply_deadline_ms > 0u &&
        now_ms >= remote->nad_reply_deadline_ms) {
        remote->pending_nad_reply = 0;
        remote->nad_reply_deadline_ms = 0u;
        publish_event(remote, TBOX_EVENT_NAD_REPLY_TIMEOUT, TBOX_ERR_TIMEOUT,
            "nad business reply timeout", &remote->last_request_frame);
        return TBOX_ERR_TIMEOUT;
    }

    return TBOX_OK;
}
