# TBox Remote Control Demo

这是一个最小化的 C 语言 TBox 远控代码骨架，包含：

- MQTT 数据接收入口：通过 `tbox_mqtt_ops_t` 适配真实 MQTT SDK。
- CAN 报文转发：Linux 下通过 SocketCAN 写入 CAN 总线。
- 业务通知接口：通过 `tbox_business_notify_fn` 通知其他业务模块。
- 异常处理流程：覆盖网络异常、CAN 回复异常、NAD 侧业务回复异常，以及常见输入和状态异常。

## MQTT Payload 格式

当前示例支持一种简单格式：

```text
CAN:<hex_can_id>:<hex_data>
```

示例：

```text
CAN:123:1122334455667788
CAN:18DAF110:0210010000000000
```

`can_id` 最多 8 个十六进制字符，`hex_data` 最多 8 字节。

## 主数据流

```text
MQTT SDK 收到消息
    -> on_mqtt_message()
        -> tbox_remote_handle_mqtt_payload()
            -> 校验 topic、payload 长度、是否有未完成请求
            -> notify_event(TBOX_EVENT_MQTT_MESSAGE)
            -> parse_can_payload()
                -> parse_u32_hex()
                -> parse_hex_byte()
            -> can_ops->send()
                -> socketcan_send()
            -> notify_event(TBOX_EVENT_CAN_FORWARD_OK)
            -> start_reply_watch()
```

如果配置了 `can_reply_timeout_ms`，CAN 转发成功后会进入等待 CAN 回复状态。

如果配置了 `nad_reply_timeout_ms`，CAN 回复成功后会进入等待 NAD 侧业务回复状态；如果不等待 CAN 回复，则 CAN 转发成功后直接等待 NAD 业务回复。

## 异常处理流程

### 网络异常

网络异常主要来自 MQTT 连接、订阅和网络循环：

- `tbox_remote_start()` 中 `connect()` 失败
- `tbox_remote_start()` 中 `subscribe()` 失败
- `tbox_remote_poll()` 中 `loop_once()` 返回失败

模块会上报：

```c
TBOX_EVENT_MQTT_NETWORK_ERROR
```

对应错误码：

```c
TBOX_ERR_NETWORK
```

业务侧可在通知回调里执行重连、降级、告警或状态上报。

### CAN 回复异常

CAN 回复由外部 CAN 接收线程或驱动适配层输入：

```c
tbox_remote_handle_can_reply(remote, &frame);
```

异常场景：

- 没有待处理远控请求，却收到了 CAN 回复：`TBOX_EVENT_CAN_REPLY_INVALID`
- 配置了 `expected_can_reply_id`，但回复 ID 不匹配：`TBOX_EVENT_CAN_REPLY_INVALID`
- 超过 `can_reply_timeout_ms` 未收到回复：`TBOX_EVENT_CAN_REPLY_TIMEOUT`

正常场景会上报：

```c
TBOX_EVENT_CAN_REPLY_OK
```

### NAD 侧业务回复异常

NAD 侧业务处理完成后调用：

```c
tbox_remote_handle_nad_reply(remote, status, message);
```

异常场景：

- 没有待处理 NAD 请求，却收到了 NAD 回复：`TBOX_EVENT_NAD_REPLY_ERROR`
- NAD 业务返回非 `TBOX_OK`：`TBOX_EVENT_NAD_REPLY_ERROR`
- 超过 `nad_reply_timeout_ms` 未收到业务回复：`TBOX_EVENT_NAD_REPLY_TIMEOUT`

正常场景会上报：

```c
TBOX_EVENT_NAD_REPLY_OK
```

### 其他已覆盖异常场景

- 入参为空：返回 `TBOX_ERR_INVALID_ARG`
- 内存申请失败：返回 `TBOX_ERR_NO_MEMORY`
- MQTT topic 不匹配：上报 `TBOX_ERR_TOPIC_MISMATCH`
- payload 为空或超过最大长度：上报 `TBOX_ERR_PAYLOAD_TOO_LARGE`
- payload 格式错误：上报 `TBOX_ERR_PARSE`
- CAN 发送失败：上报 `TBOX_ERR_IO` 或适配器返回的错误码
- 当前仍有未完成 CAN/NAD 请求时又收到新远控指令：上报 `TBOX_ERR_BUSY`
- 非 Linux 平台调用 SocketCAN 发送：返回 `TBOX_ERR_NOT_SUPPORTED`

## 集成真实 MQTT

当前 `src/mqtt_client_stub.c` 是本地演示适配器。车端集成时实现一组 `tbox_mqtt_ops_t`：

- `create`
- `destroy`
- `connect`
- `subscribe`
- `set_message_callback`
- `loop_once`

真实 MQTT SDK 收到消息后调用注册的 `tbox_mqtt_message_fn`，核心模块会解析 payload 并调用 CAN 转发。

## 集成 CAN 回复

SocketCAN 文件目前只实现发送。真实项目中通常会有独立 CAN 接收线程，收到目标 ECU/NAD 的回复帧后调用：

```c
tbox_remote_handle_can_reply(remote, &reply_frame);
```

如果需要等待指定 ID，在配置中设置：

```c
config.expected_can_reply_id = 0x456;
config.can_reply_timeout_ms = 1000;
```

## 集成 NAD 侧业务回复

如果 CAN 回复后还需要等待 NAD 内部业务处理结果，在配置中设置：

```c
config.nad_reply_timeout_ms = 1000;
```

业务完成时调用：

```c
tbox_remote_handle_nad_reply(remote, TBOX_OK, "ok");
```

业务失败时调用：

```c
tbox_remote_handle_nad_reply(remote, TBOX_ERR_NAD_REPLY, "business failed");
```

## 构建

```sh
cmake -S . -B build
cmake --build build
```

## Linux SocketCAN 运行前准备

示例默认使用 `can0`：

```sh
sudo ip link set can0 up type can bitrate 500000
```

如果没有真实 CAN，可以在 Linux 上用 `vcan0`：

```sh
sudo modprobe vcan
sudo ip link add dev vcan0 type vcan
sudo ip link set up vcan0
```

然后把 `examples/main.c` 里的 `can0` 改为 `vcan0`。
