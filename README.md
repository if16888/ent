# ent

`ent` 是一个跨平台 C 组件库，当前主要提供以下能力：

- handle-based 初始化与多实例管理
- 日志系统
- 线程 / 锁 / 条件变量 / 线程池 / 定时器 / socket 等基础设施
- 数据库访问封装（SQLite / MySQL / PostgreSQL，可通过构建配置选择启用，默认全开）
- Lua 脚本后端（可选）
- 基于 `msg/ent.msg` 的统一消息码生成

当前仓库已经接入：

- Linux (`ubuntu-24.04`) + Windows (`windows-2022`) 双平台 CI（x86、x64、x64-ASan）
- `ctest` 功能测试
- Linux ASan + UBSan、Linux TSan、Windows x64 ASan 动态检测
- 性能冒烟测试
- 安装后下游 `find_package(ent CONFIG REQUIRED)` 消费验证
- Release 阶段按平台 / 架构打包 runtime / devel 产物（含 LICENSE 和 THIRD_PARTY_NOTICES）

---

## 1. 快速构建

### Linux / macOS

构建 ent 和消费安装后的 CMake package 均要求 CMake 3.15 或更高版本。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

### Windows (Visual Studio)

```powershell
cmake -S . -B build -A Win32 -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

> 当前 Windows 主路径默认按 **Win32/32 位** 构建，便于和已有的 32 位第三方库一起链接。

---

## 2. Windows 32 位 / 64 位说明

Windows 下**不能在同一个最终目标里混用 32 位和 64 位库**。

这意味着：

- 如果某个第三方 `.lib/.dll` 是 **32 位**，那么 `ent`、其余依赖、最终 EXE / DLL 也都必须是 **Win32/32 位**。
- 如果最终目标是 **x64**，那么所有参与链接的库也必须全部是 **x64**。
- **Win32 库不能直接链接到 x64 目标**，反过来也不行。

当前仓库的 CI 同时验证 Windows **Win32（x86）**、**x64** 和 **x64 ASan** 三个配置：

| CI Job | 架构 | 说明 |
|---|---|---|
| build-windows (Win32) | x86 | 与 32 位第三方库链接场景 |
| build-windows (x64) | x64 | 标准 64 位构建 |
| Windows x64 ASan | x64 | AddressSanitizer 动态内存检测 |

如果你自己构建时需要指定架构，选择 `-A Win32` 或 `-A x64` 并保证所有依赖库（SQLite / MySQL / PostgreSQL 等）使用相同架构的版本。

---

## 3. 常用 CMake 开关

### 顶层开关

- `-DENT_ENABLE_SQLITE=ON|OFF`
  - 是否启用 SQLite 后端探测与编译（默认 ON）。
- `-DENT_ENABLE_MYSQL=ON|OFF`
  - 是否启用 MySQL 后端探测与编译（默认 ON）。
- `-DENT_ENABLE_PGSQL=ON|OFF`
  - 是否启用 PostgreSQL 后端探测与编译（默认 ON）。
- `-DENT_BUILD_EXAMPLES=ON|OFF`
  - 是否构建仓库内示例程序。
- `-DBUILD_TESTING=ON|OFF`
  - 是否构建 `test/` 下的测试目标。

### comm 子目录相关开关

- `-DENT_ENABLE_LUA=ON|OFF`
  - 是否启用 Lua 脚本后端（默认 OFF）。
- `-DENT_LUA_LINK_MODE=static|shared`
  - Lua 链接方式：vendored 静态库（默认）或外部 Lua 5.4 共享库。
- `-DENT_BUILD_STATIC=ON|OFF` / `-DENT_BUILD_SHARED=ON|OFF`
  - 控制 ent 本身的静态及共享库产物；至少启用一种。公开 API 测试优先链接静态产物，纯共享构建则链接共享产物。

示例：只构建库本体，不构建 example / test，且关闭 PostgreSQL 后端：

```bash
cmake -S . -B build \
  -DCMAKE_BUILD_TYPE=Release \
  -DENT_BUILD_EXAMPLES=OFF \
  -DBUILD_TESTING=OFF \
  -DENT_ENABLE_PGSQL=OFF
cmake --build build
```

---

## 4. 本地安装

安装到自定义目录：

```bash
cmake -S . -B build-install -DCMAKE_BUILD_TYPE=Release
cmake --build build-install
cmake --install build-install --prefix "$PWD/.local-install"
```

Windows：

```powershell
cmake -S . -B build-install -A Win32 -DCMAKE_BUILD_TYPE=Release
cmake --build build-install --config Release
cmake --install build-install --config Release --prefix "$PWD/.local-install"
```

安装后会导出 CMake package，可供下游通过 `find_package(ent CONFIG REQUIRED)` 使用。

如果你只想安装运行时，或只想安装开发包，也可以按组件安装：

```bash
cmake --install build-install --prefix "$PWD/.local-runtime" --component runtime
cmake --install build-install --prefix "$PWD/.local-devel" --component devel
```

---

## 5. 下游项目使用方式

安装完成后，下游工程可这样引用：

```cmake
find_package(ent CONFIG REQUIRED)
add_executable(app main.c)
```

### 链接共享库

```cmake
target_link_libraries(app PRIVATE ent::ent)
```

### 链接静态库

```cmake
target_link_libraries(app PRIVATE ent::ent_s)
```

当前仓库已补充安装后下游 sample：

- `test/downstream_consumer/CMakeLists.txt`
- `test/downstream_consumer/main.c`

CI 会先 `cmake --install`，再使用这个 sample 验证安装后的 `find_package` 与链接链路。

---

## 6. 示例：最小下游 `CMakeLists.txt`

```cmake
cmake_minimum_required(VERSION 3.15)
project(ent_downstream_consumer C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(ent CONFIG REQUIRED)

add_executable(ent_downstream_consumer main.c)
target_link_libraries(ent_downstream_consumer PRIVATE ent::ent_s)
```

如果 `ent` 安装在非系统目录，配置下游工程时传入：

```bash
cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/ent/install
```

---

## 7. CI 脚本

Linux：

- `./scripts/run-ci-linux.sh configure`
- `./scripts/run-ci-linux.sh build`
- `./scripts/run-ci-linux.sh test`
- `./scripts/run-ci-linux.sh install-consumer`
- `./scripts/run-ci-linux.sh perf`

Windows：

- `.\scripts\run-ci-windows.ps1 configure`
- `.\scripts\run-ci-windows.ps1 build`
- `.\scripts\run-ci-windows.ps1 test`
- `.\scripts\run-ci-windows.ps1 install-consumer`
- `.\scripts\run-ci-windows.ps1 perf`

`install-consumer` 阶段会执行：

1. 安装当前构建产物到 staging 目录
2. 使用 `test/downstream_consumer` 作为独立下游工程重新配置
3. 通过 `find_package(ent CONFIG REQUIRED)` 链接安装产物
4. 构建并运行 sample

---

## 8. Release 产物

Release workflow 现在会按平台 / 架构打包两类文件：

### Linux

- `ent-<tag>-linux-x86_64-runtime.tar.gz`
- `ent-<tag>-linux-x86_64-devel.tar.gz`

### Windows

- `ent-<tag>-windows-win32-runtime.zip`
- `ent-<tag>-windows-win32-devel.zip`

其中：

- `runtime`：仅用于部署，包含共享库 / DLL 和允许再分发的运行时依赖。
- `devel`：可独立解压使用的 SDK，包含 runtime 文件、头文件、静态库 / 导入库和 CMake package 文件；使用方不需要手工合并 runtime 包。

Windows 包不会再分发 MariaDB/MySQL 或 PostgreSQL client DLL。共享库对这些可选 backend 使用延迟加载；调用相应 DB API 前，应用仍需自行部署与构建配置兼容的 connector runtime。

devel SDK 对 ent 自身文件是完整的；使用静态库或默认全数据库后端配置时，消费环境仍需提供构建时已启用后端对应的 SQLite、MariaDB/MySQL 和 PostgreSQL 开发库。

这样使用方可以按需获取：

- 只部署运行环境时，拿 `runtime`
- 需要二次开发 / 编译接入时，拿 `devel`

---

## 9. 多实例 handle 使用示例

`ent` 现在通过 `ENT_HANDLE` 句柄管理多个隔离实例。典型流程如下：

```c
#include "ent_init.h"
#include "ent_log.h"
#include "ent_msg.h"

int main(void)
{
    ENT_HANDLE handleA = NULL;
    ENT_HANDLE handleB = NULL;
    MSG_ID_T sts = ENT_SYS_NORMAL;

    sts = ENT_Init(&handleA, "node_a", "./work_a", LOG_LEV_WARN_E, ENT_MODE_NORMAL_E);
    if(sts != ENT_SYS_NORMAL)
    {
        return 1;
    }

    sts = ENT_Init(&handleB, "node_b", "./work_b", LOG_LEV_WARN_E, ENT_MODE_NORMAL_E);
    if(sts != ENT_SYS_NORMAL)
    {
        ENT_Close(&handleA);
        return 1;
    }

    /* 可选：对单个 handle 设置 RT 属性 */
    sts = ENT_SetRtAttributes(handleA, -1, ENT_RT_POLICY_OTHER_E, 0);
    if(sts != ENT_SYS_NORMAL && sts != ENT_RT_NOTRT)
    {
        ENT_Close(&handleB);
        ENT_Close(&handleA);
        return 1;
    }

    /* 实际项目中通常把 ENT_Run() 放到各自 worker thread 里：
       workerA: ENT_Run(handleA);
       workerB: ENT_Run(handleB);
       main thread 负责 Stop -> join workers -> Close 收口。 */

    ENT_Stop(handleB);
    ENT_Stop(handleA);

    ENT_Close(&handleB);
    ENT_Close(&handleA);
    return 0;
}
```

### 9.1 `ENT_HANDLE` 的作用

`ENT_HANDLE` 是对外统一的实例句柄。它的作用是：

- 让每个实例持有独立的上下文
- 保持初始化、运行、关闭语义一致
- 避免一个实例的关闭直接覆盖另一个实例的状态

更完整的生命周期说明见 [docs/architecture/handle-lifecycle.md](docs/architecture/handle-lifecycle.md)。

### 9.2 什么时候应该用 `ENT_HANDLE`

更适合用 handle 接口的场景包括：

- 一个进程里同时管理多个逻辑节点 / 站点 / 对象
- 把 `ent` 当作 SDK 嵌入到更大的宿主程序中
- 测试 / 仿真 / 多租户场景下，希望不同实例各自持有独立状态

### 9.2.1 `ENT_HANDLE` 返回语义速查表

这张表只列最常见的返回语义，完整的返回码定义请参考 [docs/log-return-codes.md](docs/log-return-codes.md)。

| API | Typical success / expected return | Common reject cases |
| --- | --- | --- |
| `ENT_Init(&handle, ...)` | `ENT_SYS_NORMAL` | `ENT_INIT_INVALID_ARGUMENT` for NULL output pointer or invalid args; `ENT_SYS_ALREADY_INITIALIZED` when `*handle != NULL` |
| `ENT_Close(&handle)` | `ENT_SYS_NORMAL` | `ENT_INIT_INVALID_ARGUMENT` when the handle pointer itself is NULL; `ENT_SYS_CLOSE_UNINITIALIZED` when `*handle == NULL`; `ENT_SYS_BAD_HANDLE` for an invalid handle object / magic mismatch |
| `ENT_Run(handle)` | `ENT_SYS_NORMAL` when the instance is stopped normally by `ENT_Stop()` | `ENT_SYS_RUN_UNINITIALIZED` when `handle == NULL`; `ENT_SYS_BAD_HANDLE` for an invalid handle object / magic mismatch; `ENT_SYS_STOPPED` when stop was already requested |
| `ENT_Stop(handle)` | `ENT_SYS_NORMAL` | `ENT_SYS_INVALID_ARGUMENT` when `handle == NULL`; `ENT_SYS_BAD_HANDLE` for an invalid handle object / magic mismatch; `ENT_SYS_STOPPED` when the instance is already stopped |
| `ENT_SetRtAttributes(handle, ...)` | `ENT_SYS_NORMAL`; `ENT_RT_NOTRT` is the expected return when realtime mode is not available | `ENT_RT_NOT_INITIALIZED` when the runtime side is not initialized; `ENT_SYS_BAD_HANDLE` for an invalid handle object / magic mismatch |

成功 `ENT_Close(&handle)` 后，调用方变量会被置为 `NULL`，之前保存的 raw 复制值不再有可调用契约。
一旦 `ENT_Close()` 开始，调用方就不应再从其他线程并发发起新的 `ENT_Run()`、`ENT_Stop()` 或 `ENT_SetRtAttributes()`；
这类互斥应由上层 owner lock / lifecycle lock 自行保证。

### 9.3 它的边界

`ENT_HANDLE` 隔离的是**实例状态**，不是把库里所有东西都做成完全物理隔离。
当前实现更准确的理解是：

- `ENT_HANDLE` 负责隔离每个实例自己的 `ENT_CTX`
- 某些基础设施仍然可能由库内部统一管理，例如部分日志服务或公共子系统

因此，多实例设计既要保证：

- A、B 两个 handle 的上下文互不覆盖

也要保证：

- 共享基础设施不会因为某一个实例失败或关闭被误杀
- 不要把同一个 `ENT_HANDLE` 句柄重复 close
- 如果需要并发运行多个实例，建议把 `ENT_Run()` 放到各自 worker thread 中调度
- `ENT_Run()` 被 `ENT_Stop()` 正常唤醒后返回 `ENT_SYS_NORMAL`
- 如果需要让 `ENT_Run()` 提前退出，先调用 `ENT_Stop()`，join worker thread，再调用 `ENT_Close()`

当前仓库测试已覆盖：

- 多实例独立初始化
- 一个实例关闭后另一个实例仍可继续运行
- 第二个实例初始化失败不会破坏第一个实例
## 10. 当前测试覆盖概览

已接入 `ctest` 的测试目标包括：

- `test_ent_init`
- `test_ent_msg`
- `test_ent_script`
- `test_utl_dll`
- `test_utl_thread`
- `test_ent_thread`
- `test_utl_tpool`
- `test_utl_timer`
- `test_utl_socket`
- `test_ent_db`
- `test_ent_log`
- `test_security`

其中 `test_security` 重点覆盖：

- 输入校验
- 过长字符串防御
- NULL 参数拒绝
- SQL 注入场景
- 参数化数据库接口的安全行为

另外 `test_ent_init` 已补充多实例覆盖，包括：

- 双实例独立初始化 / 运行 / 关闭
- 第二实例在 lock 初始化阶段失败
- 第二实例在 log option 设置阶段失败
- 已成功实例在另一实例失败后仍可继续运行和关闭

---

## 11. PostgreSQL / MySQL / SQLite 说明

- SQLite / MySQL / PostgreSQL 都是**按构建结果启用**，不是运行时热插拔。
- PostgreSQL 现在有显式顶层开关 `ENT_ENABLE_PGSQL`。
- Windows CI 当前默认关闭 PostgreSQL 探测：
  - Windows CI also requires SQLite / MySQL / PostgreSQL to be available.
- 静态库 `ent_s` 已显式传播系统库和数据库库依赖，便于下游静态链接。

### 11.1 DB 并发与生命周期语义

如果把 `ent` 的 DB 模块当作**高并发 / 公共库接口**来用，建议按下面的语义理解，而不是把它当成“随时可重配、随时可硬关”的轻量封装。

#### 句柄生命周期状态机

每个 `DB_HANDLE` 现在都有显式生命周期状态机：

- `ENT_DB_HANDLE_CREATED_E`
- `ENT_DB_HANDLE_ACTIVE_E`
- `ENT_DB_HANDLE_CLOSING_E`
- `ENT_DB_HANDLE_CLOSED_E`

对外可以这样理解：

- `ACTIVE`：允许 `open/read/write/readParams/writeParams/begin/commit/rollback/sqliteOptions`
- `CLOSING`：拒绝新的 DB 操作进入，并等待在途操作退出
- `CLOSED`：句柄已经失效，不可再复用

主路径包括：

- `ENT_DbOpen`
- `ENT_DbRead`
- `ENT_DbWrite`
- `ENT_DbReadParams`
- `ENT_DbWriteParams`
- `ENT_DbBegin`
- `ENT_DbCommit`
- `ENT_DbRollback`
- `ENT_DbSetOptions`
- `ENT_DbCloseHandle`
- `iENT_DbReInit`

其中：

- 读写 / open 会登记活跃操作
- `ENT_DbCloseHandle()` 会先禁止新请求进入，再等待在途请求退出，然后才真正关闭后端连接并释放句柄
- `iENT_DbReInit()` 在句柄忙时不会在线热切换配置，而是直接拒绝

#### `ENT_DbCloseHandle()` 的语义

`ENT_DbCloseHandle()` 不再是“立即 free 句柄”的语义，而是：

1. 把 handle 状态切到 `CLOSING`
2. 拒绝新的 DB 操作进入
3. 等待当前已进入的活跃操作退出
4. 再关闭连接并释放资源

这意味着：

- 如果一个线程正在 `ENT_DbRead()` / `ENT_DbWrite()`
- 另一个线程调用 `ENT_DbCloseHandle()`

那么 close 会等待在途请求结束，而不是直接抢先释放句柄。

当 handle 已经处于 `CLOSING` 时：

- 新的 `ENT_DbOpen`
- 新的 `ENT_DbRead`
- 新的 `ENT_DbReadParams`
- 第二次 `ENT_DbCloseHandle`

都会返回：

- `ENT_DBS_IN_USE`

当 `ENT_DbCloseHandle()` 已经成功完成后，句柄就变成**无效句柄**，不能再继续复用。

#### `ENT_DbClose()` 的语义

`ENT_DbClose()` 关闭的是**DB 服务层**，不是单个 handle。

如果当前仍然存在 live handle，`ENT_DbClose()` 会返回：

- `ENT_DBS_IN_USE`

也就是说，推荐顺序是：

1. 先关闭所有 `DB_HANDLE`
2. 再调用 `ENT_DbClose()` 关闭 DB 服务

而不是反过来。

#### `iENT_DbReInit()` 的语义

`iENT_DbReInit()` 现在更适合理解为：

- 初始化期 / 停机期接口
- 非忙状态下的重配置接口

如果当前 handle 正在：

- 执行活跃 read/write
- 或已经进入 `CLOSING`

则 `iENT_DbReInit()` 会返回：

- `ENT_DBS_IN_USE`

因此它**不是**一个可随意在线热切换连接配置的接口。

#### 推荐的 API 使用方式

从安全和长期维护角度，推荐默认优先使用：

- `ENT_DbReadParams`
- `ENT_DbWriteParams`

而不是直接把外部输入拼到：

- `ENT_DbRead`
- `ENT_DbWrite`

中。

也就是说：

- raw SQL API 更适合固定 SQL、内部受控场景
- 带外部输入的查询 / 写入，优先走参数化接口

SQLite 的 `ENT_DbReadParams` 和 `ENT_DbWriteParams` 每次接受一条可准备的 SQL 语句，
允许正常的尾分号、空白和注释。无法按单语句准备时，返回 `ENT_DBS_PREPARE_FAILED`，
不进入参数绑定、语句步进或业务回调。需要执行多项操作的调用方，应将每项合法语句
分别调用，必要时自行按现有事务约定管理。raw API 和其他后端的既有行为不变。

三种数据库后端的参数化读写均将 `ENT_DB_PARAM_BLOB_E` 的长度 0 视为空 BLOB，
无论 `value.blob.data` 是否为 NULL。非零长度仍要求有效数据指针。需要绑定 SQL NULL
时应使用 `ENT_DB_PARAM_NULL_E`；此前以 NULL 数据指针和零长度 BLOB 表示 SQL NULL
的调用方应改用该类型。公开接口签名及结构布局不变。

#### 数据库结果回调约定

读取回调中的 SQL NULL 以空指针表示，空文本以非空指针指向长度为 0 的字符串表示。
PostgreSQL 的 raw 与参数化读取均采用此约定，与 SQLite/MySQL 一致；此前将 PostgreSQL
结果单元格直接当作非空字符串使用的调用方，需要先判断指针是否为 NULL。
字段名和结果单元格仅在回调期间有效，不能保存为长期借用指针。

SQLite 参数化单语句写入的完成回调与普通 raw 写入的受影响行数约定一致：连接的累计变化数
未改变时报告 0（如普通 CREATE INDEX、BEGIN、COMMIT、ROLLBACK），否则使用 SQLite
的直接影响行数，不再让上述普通控制语句继承前条 DML 的行数。回调的字段名和结果矩阵
均为 NULL、列数为 0；事务内的 DML 行数在语句执行时报告，不因之后的回滚而追溯改变。

#### 事务与 SQLite 会话选项

`ENT_DbBegin()` / `ENT_DbCommit()` / `ENT_DbRollback()` 提供跨后端的显式事务边界：

- SQLite 映射为 `BEGIN`、`BEGIN IMMEDIATE`、`BEGIN EXCLUSIVE`
- MySQL 使用 `START TRANSACTION`
- PostgreSQL 使用 `BEGIN`
- 嵌套 `Begin` 返回 `ENT_DBS_IN_USE`
- 没有活动事务时调用 `Commit/Rollback` 返回 `ENT_DBS_IN_USE`
- `Commit/Rollback` 失败时事务保持活动，调用方可以重试或显式回滚
- `ENT_DbCloseHandle()` 会在关闭连接前尝试回滚活动事务

事务范围由调用方串行化；ent 不替调用方隔离同一 handle 上的并发事务操作。
不要混用 raw `BEGIN/COMMIT/ROLLBACK` 和这组 API；ent 只跟踪由 `ENT_DbBegin()`
开启的事务。

`ENT_DbSetOptions()` 通过 `kind` 选择后端参数，函数名不绑定具体数据库。
当前支持 SQLite 文件库：

```c
ENT_DB_SQLITE_OPTIONS sqlite = {0};
sqlite.structSize = sizeof(sqlite);
sqlite.fields = ENT_DB_SQLITE_OPT_JOURNAL_MODE |
                ENT_DB_SQLITE_OPT_SYNCHRONOUS |
                ENT_DB_SQLITE_OPT_BUSY_TIMEOUT |
                ENT_DB_SQLITE_OPT_FOREIGN_KEYS;
sqlite.journalMode = ENT_DB_SQLITE_JOURNAL_WAL_E;
sqlite.synchronous = ENT_DB_SQLITE_SYNC_NORMAL_E;
sqlite.busyTimeoutMs = 3000;
sqlite.foreignKeys = 1;

ENT_DB_OPTIONS options = {0};
options.structSize = sizeof(options);
options.kind = ENT_DB_OPTION_SQLITE_E;
options.value = &sqlite;
ENT_DbSetOptions(handle, &options);
```

以后新增 MySQL/PostgreSQL 参数时，只需增加新的 `kind` 和 payload 类型，不需要
新增或重命名函数。`fields` 的每个 bit 对应一个 SQLite 字段；未被选中的字段不会
读取，选中的 `0` 是有效设置。事务活动期间返回 `ENT_DBS_IN_USE`；payload 与
handle 后端不匹配返回 `ENT_DBS_UNSUPPORTED`；未知 `kind`、结构大小或字段位返回
`ENT_DBS_BAD_PARAMS`；PRAGMA 失败返回 `ENT_DBS_EXEC_FAILED`。选项按调用顺序
应用，失败前已经生效的设置不会回滚。`journal_mode` 最后应用并校验实际返回值，
因此内存库请求 WAL 会按失败处理。

#### 推荐使用原则

如果你把 `ent` DB 模块作为公共组件使用，建议遵循这些原则：

- 不要在业务线程仍在使用 handle 时强行 close
- 不要把 `iENT_DbReInit()` 当成运行期热切换接口
- 先关所有 handle，再关 DB service
- 默认优先使用参数化接口
- 多线程共享同一 handle 时，明确由上层约束谁负责生命周期收尾
- `ENT_DbCloseHandle()` 成功返回后，句柄立即视为失效句柄，不能继续复用

当前测试已覆盖的生命周期风险点包括：

- `ENT_DbClose()` 在仍有 live handle 时必须返回 `ENT_DBS_IN_USE`
- `ENT_DbCloseHandle()` 在 active read 未退出时必须等待
- 句柄进入 `CLOSING` 后，新的 `open/read/readParams/close` 必须返回 `ENT_DBS_IN_USE`
- `iENT_DbReInit()` 在 active read 未退出时必须返回 `ENT_DBS_IN_USE`
- 事务提交保留写入、回滚丢弃写入、close 自动回滚未提交事务
- SQLite journal/synchronous/temp_store/foreign_keys/cache_size 选项可查询验证
- 事务活动期间应用 SQLite 会话选项必须返回 `ENT_DBS_IN_USE`

### 11.2 Log 并发与生命周期语义

日志模块现在也采用了显式句柄状态机，语义与 DB 模块保持一致的 service-level / handle-level 生命周期风格。

#### 日志句柄状态机

每个日志句柄都有明确状态：

- `ENT_LOG_HANDLE_CREATED_E`
- `ENT_LOG_HANDLE_ACTIVE_E`
- `ENT_LOG_HANDLE_CLOSING_E`
- `ENT_LOG_HANDLE_CLOSED_E`

其中：

- `ACTIVE`：允许写日志和更新配置
- `CLOSING`：拒绝新的 writer 进入、拒绝新的配置更新，并等待在途 writer 退出
- `CLOSED`：句柄失效，不可复用

#### `ENT_LogCloseHandle()` 的语义

`ENT_LogCloseHandle()` 现在是显式 close 流程：

1. `ACTIVE -> CLOSING`
2. 拒绝新 writer 进入
3. 等待 active writer 归零
4. 停止 buffer thread、flush/close 文件
5. 释放句柄资源并进入 `CLOSED`

如果第二次 close 命中 `CLOSING`，会返回 in-use/busy 风格错误（当前日志模块仍使用 `-3`）。

#### `ENT_LogClose()` 的 service-level 语义

`ENT_LogClose()` 关闭的是日志服务本身，不是单个句柄。

当仍有 live log handle 或显式 context 时会返回 `ENT_LOG_IN_USE`。推荐顺序是：

1. 先关闭所有日志句柄（包括默认和显式句柄）及显式 context
2. 再调用 `ENT_LogClose()` 关闭日志服务

`ENT_LogClose()` 只负责 service 级别资源收口，不会强行回收仍在使用中的对象。
成功关闭后，直接创建 context 或日志句柄会返回 `ENT_LOG_NOT_INITIALIZED`，直至再次 `ENT_LogInit()`。

更完整的日志生命周期说明见 [docs/architecture/log-lifecycle.md](docs/architecture/log-lifecycle.md)。

#### `ENT_LogCtx*()` 的 ownership 语义

显式 context API 只能操作同一个 context 创建的句柄：

- `ENT_LogCtxInitHandle(ctx, &handle, ...)` 创建由 `ctx` 拥有的句柄
- `ENT_LogCtxSetOption()`、`ENT_LogCtxCloseHandle()` 和 `ENT_LogCtxRaw/Fatal/Error/Warn/Print/Debug()` 只接受同一个 `ctx` 拥有的句柄
- 空 context 不能代理默认句柄，也不能操作其他 context 的句柄
- 将 foreign handle、非 context 显式句柄或默认句柄 `NULL` 传给 context API，会返回 `ENT_LOG_BAD_HANDLE`
- 默认句柄和 `ENT_LogInitHandle()` 创建的非 context 显式句柄，应使用非 context 的 `ENT_Log*()` API
- `ENT_LogCtxClose(ctx)` 会在释放 context 前自动关闭仍然 live 的 context-owned handle
- 三个句柄/context close 入口返回 `ENT_SYS_NORMAL`、`ENT_LOG_PATH_FAILED` 或 `ENT_LOG_IO_FAILED` 时，对应对象已完成关闭；owner 应清空槽位并报告原错误
- `ENT_LogCtxCloseHandle()` 只关闭句柄，context 可以创建新句柄；`ENT_LOG_THREAD_FAILED` 则保留未完成的关闭供 owner 重试。见 [返回契约](docs/log-return-codes.md#close-disposition) 和 [示例 helper](example/log_ctx_close.h)

#### closing 状态下的拒绝行为

日志句柄进入 `CLOSING` 后：

- 新写入（`raw/print/fatal/error/warn/debug`）会被拒绝
- 新配置（`ENT_LogSetOption`）会被拒绝

这可以避免 close 期间出现“边写边销毁”或“先释放旧配置后新配置校验失败”导致的状态破坏。

#### 当前日志返回值语义

日志模块的返回值已经切入 `msg/ent.msg` 生成链路，`ENT_LOG_*` 码来自新增的 `LOG` 子模块。公共 API 的成功路径继续使用 `ENT_SYS_NORMAL`，过滤 / no-op 场景使用 `ENT_LOG_NON_FATAL`，其余错误按具体原因返回更细的日志消息码。

---

## 12. Lua 说明

Lua 后端默认关闭：

```bash
cmake -S . -B build -DENT_ENABLE_LUA=ON -DENT_LUA_LINK_MODE=static
```

静态模式默认约定源码位于：

```text
3rd/lua/src
```

若源码树不完整，构建系统会给出 warning 并自动关闭 Lua 后端。

共享模式使用外部 Lua 5.4 的开发头文件及共享链接库（Windows 为 DLL 的 import library），
不会用 vendored 头文件替代外部依赖。构建与已安装的 ent CMake 包使用同一个依赖发现模块。
例如只构建 ent 共享产物：

```bash
cmake -S . -B build-lua -DENT_BUILD_STATIC=OFF -DENT_BUILD_SHARED=ON \
  -DENT_ENABLE_LUA=ON -DENT_LUA_LINK_MODE=shared \
  -DCMAKE_PREFIX_PATH=/path/to/lua-5.4
cmake --build build-lua
```

亦可显式设置 `EntLua_INCLUDE_DIR` 和 `EntLua_LIBRARY`。构建时如果没有找到兼容的
头文件及链接库，仍会发出 warning 并把 `ENT_ENABLE_LUA` 设置为 OFF；检查
CMakeCache.txt 确认实际配置。安装后使用该模式的 SDK 时，Lua 5.4 开发依赖须可被
CMake 找到，其共享运行库也须在应用的运行时搜索路径中。

`ENT_ScriptInit` 在初始化 Lua 库失败时返回 `ENT_SCR_LOAD_FAILED`，
释放未完成的状态，允许随后重新初始化。正常规则加载失败仍采用原有状态码；
保留普通字符串错误原因，其他错误对象使用固定诊断文本；成功的调用契约不变。

离线构建、链接和重定位 SDK 验证（需要新构建目录）：

```bash
python3 scripts/validate-lua-config.py --build-dir build-lua-config
```

该验证从仓库内现有 Lua 源码构建一个独立共享依赖，校验四种配置以及普通业务脚本、
初始化失败后重试、资源释放和已安装 SDK。无需下载额外 Lua 包。

---

## 13. 兼容性说明

老 README 中保留过较早期的 VS 工程使用痕迹；当前推荐方式已经统一到 **CMake + CI 脚本 + 安装后下游消费验证 + runtime/devel 打包**。

如果你要把 `ent` 当作对外发布的 SDK 来用，建议优先采用本 README 中的：

- CMake 选项控制
- `cmake --install`
- `find_package(ent CONFIG REQUIRED)`
- `ent::ent` / `ent::ent_s` 目标链接
- runtime / devel 分离分发
- 与目标位宽一致的第三方库集合（Win32 全链路 32 位 / x64 全链路 64 位）
## 14. Windows / Linux 依赖与构建

数据库后端统一优先使用系统安装包或 vcpkg 管理的依赖，不再从仓库内的 `3rd` 目录回退取二进制库。

### Windows

按架构分别建立构建目录，不要在同一个 build tree 里混用 x86 和 x64。

```powershell
cmake -S . -B build-win-x64 -G "Visual Studio 17 2022" -A x64 `
  -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake `
  -DVCPKG_TARGET_TRIPLET=x64-windows
cmake --build build-win-x64 --config Release

cmake -S . -B build-win-x86 -G "Visual Studio 17 2022" -A Win32 `
  -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake `
  -DVCPKG_TARGET_TRIPLET=x86-windows
cmake --build build-win-x86 --config Release
```

本地 vcpkg 验证记录（2026-05-02）：

- `x86-windows`：`build-win-x86-vcpkg` 使用 `-A Win32`、`-DVCPKG_TARGET_TRIPLET=x86-windows`、`-DENT_ENABLE_SQLITE=ON`、`-DENT_ENABLE_MYSQL=ON`、`-DENT_ENABLE_PGSQL=ON` 配置通过，`cmake --build build-win-x86-vcpkg --config Release` 构建通过。
- `x64-windows`：`build-win-x64-vcpkg` 使用 `-A x64`、`-DVCPKG_TARGET_TRIPLET=x64-windows`、`-DENT_ENABLE_SQLITE=ON`、`-DENT_ENABLE_MYSQL=ON`、`-DENT_ENABLE_PGSQL=ON` 配置通过，`cmake --build build-win-x64-vcpkg --config Release` 构建通过。
- vcpkg manifest 依赖为 `sqlite3`、`libmariadb`、`libpq`；两个架构均由 vcpkg 安装对应 triplet 的库，不再混用仓库内 `3rd/mysql` 或 `3rd/sqlite` 二进制。
- CMake 导出规则中，数据库后端的第三方 include 目录只作为库自身的 `PRIVATE` 编译输入；安装后的 `ent` / `ent_s` target 不应暴露 `vcpkg_installed/<triplet>/include` 这类 build-tree 路径。

### Linux

优先安装发行版开发包，再通过 `pkg-config` 发现库。

```bash
sudo apt install build-essential cmake pkg-config `
  libsqlite3-dev libmariadb-dev libpq-dev
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

### WSL

如果要把代码同步到当前 WSL 用户主目录下的 `workspace` 后再编译，直接使用仓库脚本：

```powershell
scripts\run-ci-wsl.ps1
```

脚本默认从 WSL 的 `$HOME` 动态解析目标目录，将当前仓库同步到
`$HOME/workspace/ent`，然后在 WSL 内执行 `cmake` 和 `ctest`。也可以通过
`-WorkspaceRoot` 显式指定其他绝对 WSL 路径；路径、仓库名和阶段参数都会在
进入 shell 前校验。

### 说明

- SQLite 对应 `sqlite3`
- MySQL / MariaDB 对应 `libmariadb` 或 `mysqlclient`
- PostgreSQL 对应 `libpq`
- Lua 默认关闭，静态模式使用仓库内的 `3rd/lua` 源码目录，共享模式使用兼容的外部 Lua 5.4。启用后只注册
  base/coroutine/table/string/math/utf8 白名单库，不提供 `require`、`package`、
  `io`、`os`、`debug`、`load`、`loadfile` 或 `dofile`。
- 规则文件只接受 Lua 文本源码，不接受预编译字节码；单个源码文件最大 1 MiB，
  脚本环境不暴露 `collectgarbage`。
- 每个 Lua 状态最多使用 16 MiB Lua 分配内存，每次加载或函数调用最多执行
  1,000,000 条 Lua 指令；超限返回运行错误。该后端用于执行受控业务规则，
  不是操作系统级隔离边界，仍不应运行来源不可信的脚本。
- Lua 5.4.8 的下游勘误补丁记录在 `3rd/lua/PATCHES.md`。

### Core quality and resource contracts

See [core quality contracts and validation](docs/core-quality.md) for database
resource budgets, handle ownership, compiler diagnostics, static analysis,
coverage, ABI comparison, parser fuzzing, and SDK archive acceptance.
