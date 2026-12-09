# wine 0070：wintun 会话收发队列线程安全与 read_wait_thread 卡死

## 现象

多线程使用内置 `wintun.dll` 的程序（例如在独立工作线程调用 `WintunReleaseReceivePacket`、同时在读线程持续调用 `WintunReceivePacket` 的 TUN 转发引擎，本次在中国移动智能加速器的 `WintunSocks.exe` 驱动中复现）在建立隧道后短时间内（实测约 2,000 个数据包、1–2 分钟）彻底断流：

- 虚拟网卡（`wt_*`）的内核 TX 队列写满并持续出现 `tx_dropped`；
- 读循环不再收到任何数据包，即使内核 TUN 设备持续有待读数据。

## 根因

检查 `dlls/wintun/wintun.c`（由 `0016` 引入）和实机运行中的 `WintunSession` 内存状态，定位到三处并发问题：

1. **RX 链表、`rx_bytes` 计数器与 `scratch` 缓冲无锁竞态**：
   - `WintunReceivePacket` 在读线程修改 `rx_head`/`rx_tail` 并执行非原子的 `session->rx_bytes += params.ret`，同时读写共享的 `session->scratch` 缓冲区；
   - `WintunReleaseReceivePacket` 在其他工作线程遍历、摘链 `rx_head`/`rx_tail` 并执行非原子的 `session->rx_bytes -= packet->size`。
   - 并发读-改-写造成 `DWORD rx_bytes` 无符号下溢（实机在约 2,022 包后观测到 `rx_head == rx_tail == NULL`，但 `rx_bytes == 0xFFFFFA24`，即 `-1500`）。此后 `WintunReceivePacket` 入口的 `if (session->rx_bytes >= session->capacity)` 永久成立，一直返回 `ERROR_NO_MORE_ITEMS`，接收链路永久瘫痪。
2. **TX 链表与 `tx_bytes` 无锁竞态及过期 `prev` 指针**：
   - `WintunAllocateSendPacket` 与 `WintunSendPacket` 无锁操作 `tx_head`/`tx_tail`/`tx_bytes`；
   - `WintunSendPacket` 在调用 `unix_wintun_write_packet` 之前查找节点并记录 `prev`，写完 TUN 后才用该 `prev` 执行摘链。若期间并发发送或分配修改了前驱节点，会破坏链表或导致 `tx_bytes` 计数失真、下溢，从而持续返回 `ERROR_BUFFER_OVERFLOW`。
   - 此外 `session->tx_bytes + packet_size > session->capacity` 在极大 `packet_size` 下存在 32 位无符号加法溢出风险。
3. **`read_wait_thread` 丢失唤醒导致永久死锁**：
   - `consume_event` 由 `CreateEventW(NULL, FALSE, FALSE, NULL)` 创建，是 auto-reset 事件，`WaitForSingleObject` 返回时已自动复位；`read_wait_thread` 返回后又调用一次 `ResetEvent(session->consume_event)`，会抹掉唤醒与 `ResetEvent` 之间并发到达的 `SetEvent`。
   - 同时 `WintunReceivePacket` 在读到 `EAGAIN`（`ERROR_NO_MORE_ITEMS`）或容量满时不会触发 `consume_event`。若 `read_wait_thread` 在调用方排空 TUN 队列的竞态窗口内发起 `SetEvent(read_event)` 并进入 `WaitForSingleObject(consume_event, INFINITE)`，调用方醒来读到 `EAGAIN` 后回去等待 `read_event`，双方永久互等。

## Windows 行为与依据

Wintun 官方文档与参考驱动明确允许在不同的并发线程上调用收发与释放接口（例如读线程调用 `WintunReceivePacket`、工作线程异步调用 `WintunReleaseReceivePacket`，多个工作线程并发调用 `WintunAllocateSendPacket` / `WintunSendPacket`），并且读等待事件不会因非阻塞排空循环而永久停止触发。本报告基于 Wintun 公开接口契约与 Linux/Wine 实机复现，**未在原生 Windows 上单独编写并发压力探针**。

## 修复

修改 `dlls/wintun/wintun.c`：

- 在 `struct _WINTUN_SESSION` 中增加 `SRWLOCK rx_lock` 与 `SRWLOCK tx_lock`（在 `WintunStartSession` 中用 `InitializeSRWLock` 初始化），并将 `stopping` 改为 `volatile LONG`，使用 `InterlockedExchange` / `InterlockedCompareExchange` 读写。
- `WintunReceivePacket` 在 `rx_lock` 保护下检查 `rx_bytes >= capacity`、执行非阻塞 `unix_wintun_read_packet` 到 `scratch`、复制并尾插 `rx_head`/`rx_tail`、更新 `rx_bytes`；返回 `ERROR_NO_MORE_ITEMS` 时也会在放锁后 `SetEvent(consume_event)`。
- `WintunReleaseReceivePacket` 在 `rx_lock` 保护下查找、摘链并扣减 `rx_bytes`，放锁后再 `HeapFree`；若释放前处于满容量状态，立即触发 `consume_event`。
- `WintunAllocateSendPacket` 先做无溢出的容量检查，在 `tx_lock` 保护下校验 `session->tx_bytes > session->capacity - packet_size` 并入链。
- `WintunSendPacket` 在调用 `unix_wintun_write_packet` **之前**获取 `tx_lock` 完成查找、摘链与 `tx_bytes` 扣减，释放锁后再执行 Unix 写调用与 `HeapFree`，消除过期 `prev` 指针竞争。
- `read_wait_thread` 移除多余的 `ResetEvent(session->consume_event)`，并将 `WaitForSingleObject(session->consume_event, INFINITE)` 改为 `50` ms 有界等待，彻底避免排空竞态下的永久阻塞（空闲时 `poll` 仍为无限等待，不产生轮询开销）。

## 排查过程与弯路

初期现象表现为进入联机匹配后持续断连或超时。先怀疑是路由表、DNS 污染（Fake-IP）或 UDP NAT 类型问题，逐一排除后观察到虚拟网卡 `wt_*` 在启动 1–2 分钟后出现大量 `tx_dropped`，进一步读取运行中 `WintunSocks.exe` 进程内的 `WintunSession` 结构体，直接看到 `rx_head == rx_tail == 0` 而 `rx_bytes == 0xFFFFFA24`，才锁定 `wintun.dll` 并发下溢与 `read_wait_thread` 丢失唤醒两个根因。

## 验证

- **源码补丁检查**：在 WE-Proton 当前基线（`ValveSoftware/wine` `a47c73f5` + `0016` + `0048`）上 `git apply --check` 零偏移通过。
- **运行期行为验证**：在 `we-proton-ge11-14-33` 环境下对内置 `wintun.dll` 应用等价并发加锁与 `read_wait_thread` 修复后实测：
  - 修复前：约 2,022 包即触发 `rx_bytes` 下溢卡死，`wt_*` 停止收发并持续丢包；
  - 修复后：连续运行 26 分钟以上，虚拟网卡双向稳定收发 **134,285 TX / 133,958 RX 数据包**，**0 errors、0 dropped**。

## 未验证

- 尚未在本机通过 Steam Linux Runtime 4.0 SDK 容器完整重编 WE-Proton 并运行 `we/tests/` 回归或 Wine 自带测试（待维护者审阅合入时以 `we/build.sh` / `--enable-werror` 编译确认）。
- 未在原生 Windows 上对 Wintun 官方驱动运行独立并发压力测试，也未单独覆盖 32 位 WoW64 路径。
