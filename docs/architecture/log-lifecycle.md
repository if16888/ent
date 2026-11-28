# Log Lifecycle Architecture

`ent` 的日志模块现在同时支持 service-level 和 handle-level 生命周期语义。
这一层的目标是把“谁拥有日志服务”、“谁拥有日志句柄”、“close 时谁先退出”说清楚，而不是再引入一套新的返回码体系。

这篇文档只解释 **日志生命周期边界**，返回码速查请看 [docs/log-return-codes.md](../log-return-codes.md)，使用示例请看 [README.md](../../README.md)。

## 设计目标

- 对外明确区分日志 service 和日志 handle。
- 句柄 close 必须等待在途 writer 退出，再停止 buffer thread、flush/close 文件并释放资源。
- service close 只能在没有 live handle 或显式 context 时进行，不应强行回收仍在使用中的对象。
- context-owned handle 与 default handle 的 ownership 关系必须可审计。

## 生命周期状态

日志句柄使用显式状态机：

| 状态 | 含义 |
| --- | --- |
| `ACTIVE` | 允许写日志和更新配置。 |
| `CLOSING` | 拒绝新的 writer 和配置更新，并等待在途 writer 退出。 |
| `CLOSED` | 句柄已经失效，不可复用。 |

`ENT_LogCloseHandle()` 会把句柄从 `ACTIVE` 推进到 `CLOSING`，等待资源收口完成后再进入 `CLOSED`。

## Service-level / Handle-level

The log service mutex has process lifetime and is never destroyed by
`ENT_LogClose()`. Service init/close and direct context, default-handle and
explicit-handle registration use the same registry lock to decide service
state and publish successful registrations and counts. A live registered
object keeps the service open until release. `ENT_LogClose()` still rejects
live handles and contexts; callers must not treat service close as a forceful
reclamation operation.

This ordering applies to service state and registration, not to the start
time of calls or to other API ownership rules. Callers must still synchronize
object use and teardown; a released raw handle or context cannot be used.

### `ENT_LogInit()` / `ENT_LogClose()`

- 这一组操作管理的是日志 service 本身。
- `ENT_LogInit()` 负责把日志服务拉起，重复初始化返回 `ENT_LOG_NON_FATAL`，不会增加引用计数。
- `ENT_LogClose()` 负责把日志服务整体收口。
- 当仍有 live log handle 或显式 context 存在时，`ENT_LogClose()` 返回 `ENT_LOG_IN_USE`。
- 服务成功关闭后、再次初始化前，`ENT_LogCtxInit()` 和 `ENT_LogInitHandle()` 返回 `ENT_LOG_NOT_INITIALIZED`。

### `ENT_LogInitHandle()` / `ENT_LogCloseHandle()`

- 这一组操作管理的是单个日志句柄。
- `ENT_LogInitHandle()` 创建一个归 service 管理的句柄。
- `ENT_LogCloseHandle()` 会：
  1. 让句柄进入 `CLOSING`
  2. 拒绝新的 writer / option 更新
  3. 等待在途 writer 退出
  4. 停止 buffer thread
  5. flush / close 文件
  6. 释放句柄资源

### `ENT_LogCtx*()` / context ownership

- `ENT_LogCtxInit()` 创建 context。
- `ENT_LogCtxInitHandle()` 创建由该 context 直接拥有的句柄。
- `ENT_LogCtxCloseHandle()` 只关闭 context-owned handle，context 保留且可创建新句柄。
- `ENT_LogCtxClose()` 关闭所属句柄并释放 context。
- context API 不能越权操作 foreign handle 或 default handle。

三个句柄/context close 入口的 `ENT_SYS_NORMAL`、`ENT_LOG_PATH_FAILED` 和
`ENT_LOG_IO_FAILED` 均是对应对象已完成关闭的返回值。owner 必须清空已释放槽位并报告原错误；
`ENT_LOG_THREAD_FAILED` 保留对象待关闭重试。服务 close 不会代替句柄关闭或返回其历史 I/O/path 错误。
参见 [关闭返回契约](../log-return-codes.md#close-disposition)。

## Flush 语义

当前公开 API 没有单独的 `ENT_LogFlush()`。
flush 语义由内部 writer 线程、flush batch / interval 配置和 close 路径共同承担：

- 普通写入会按 batch / interval 触发刷新。
- `ENT_LOG_FLUSH_INTERVAL_E` 的参数为非负毫秒数。每次成功设置（包括重复设置相同值）从设置时刻重计周期；
  0 关闭定时刷新。对已被后台写入但尚未刷新的记录，运行期设置会唤醒等待线程并按新周期处理，
  不需要额外提交一条记录。新的周期不会被尚未执行的旧到期决定覆盖。
- `ENT_LOG_BUFFER_E` 重复设置为 true 保留待刷新记录数及计时起点；
  实际切换缓冲模式、batch 阈值、严重级别强刷及 close 的原有语义不变。
- 周期设置本身不是同步 flush；底层文件共享模式不变。
- `ENT_LogCloseHandle()` 会在退出前确保需要持久化的缓冲被刷出。
- `ENT_LogClose()` 不负责替代句柄 close 的 flush 责任。

## Bounded asynchronous queue

Buffered handles default to an 8 MiB queue budget. `ENT_LOG_BUFFER_LIMIT_E`
sets a positive `size_t` byte limit; the budget includes queued records and
records currently being written by the background worker. When a record would
exceed the budget, the write returns `ENT_LOG_QUEUE_FULL`, and
`ENT_LogGetBufferStats()` reports the pending bytes, limit, and cumulative
rejected-message count. Rejected records are not retried synchronously, so the
caller can observe overload and choose its own response.

Handle close changes the state to `CLOSING` under the service registry lock,
then releases that process-wide lock while it drains the handle's writers,
stops its worker, and closes its file. The handle remains registered until
cleanup finishes, so other handles can continue logging without resolving or
using the closing handle.

## 对调用方的建议

- 默认 handle 和 context-owned handle 不要混用。
- 不要在句柄进入 `CLOSING` 后继续写入或更新 option。
- 先 close 所有句柄及显式 context，再 close service。
- 若需要把日志作为嵌入式 SDK 使用，优先遵守 ownership 边界，不要自行缓存已关闭句柄的 raw copy。

## 相关文档

- [README.md](../../README.md)
- [docs/log-return-codes.md](../log-return-codes.md)
- [docs/architecture/handle-lifecycle.md](handle-lifecycle.md)
