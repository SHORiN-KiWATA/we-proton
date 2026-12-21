# 0072：RPC 服务端崩溃重启后，客户端一直连不上

补丁：`patches/wine/0072-rpcrt4-Reconnect-to-a-server-that-was-restarted.patch`（`dlls/rpcrt4/rpc_assoc.c`、`rpc_message.c`）。

## 现象

[issue #4](https://github.com/SHORiN-KiWATA/we-proton/issues/4)（Xunflash）：中国移动智能加速器的主程序 `GameAcc.exe` 通过命名管道 RPC（`ncacn_np`）和自己拉起的 `WintunSocks.exe` 通信。`WintunSocks.exe` 崩溃或被强杀、重新拉起之后，主程序的每次绑定都被拒绝，只有重启主程序才恢复。报告者在 we-proton-ge11-14-33 上查到，客户端一直带着旧服务端分配的 `assoc_group_id`，把那条旧的 `RpcAssoc` 从链表里摘掉就立即恢复。

报告里把 `0x6e5` 写成 `RPC_S_CALL_FAILED_DNE`。`0x6e5`（1765）是 `RPC_S_NO_CONTEXT_AVAILABLE`，是服务端查不到 group id 时内部的错误；客户端收到 `BIND_NAK` 后报的是 `RPC_S_CALL_FAILED_DNE`，即 1727（`0x6bf`）。

## 根因

客户端第一次绑定后，服务端分配一个 group id，之后的新连接都带着它。`RpcAssoc_ConnectionReleased()` 在最后一个连接释放时把它清零，所以单纯的「崩溃、重启、再调用」在 Wine 上是好的。下面几种情况清不掉：

1. **连接计数会变成负数（主因）**。`RpcAssoc_GetClientConnection()` 在打开连接之前就设了 `NewConnection->assoc`，绑定成功之后才给 `connection_cnt` 加一。连接打不开或绑定被拒时，`RPCRT4_ReleaseConnection()` 看到有 `assoc` 就减一，于是没加过也减了。只要失败过一次（例如服务端还没起来就先去连），计数就再也不会正好回到 0，下一次服务端重启后 group id 一直是旧的。每次被拒又再减一次，所以是永久失败
2. **别的接口留下的空闲连接**。同一个端点上用两个接口时，空闲连接按接口分开放。服务端重启后，调用接口 A 只会丢掉 A 的死连接，B 的死连接还占着计数，A 的新绑定带着旧 group id 被拒
3. **binding 的引用泄漏**。`I_RpcGetBuffer()` 给 binding 加一个引用，`I_RpcFreeBuffer()` 只在消息上还有连接时才还。`I_RpcSend()` 重连失败、`I_RpcReceive()` 失败时连接已经摘掉，引用就漏了。程序把所有 binding 都释放之后，旧的 `RpcAssoc` 仍在链表里，新建的 binding 又会用上它。报告里「`refs = 2`，引用没有归零」有一部分可能来自这里
4. **重连时丢掉异步调用的状态**。异步调用的完成通知靠连接上的 `async_state`，`I_RpcSend()` 换新连接时没有带过去，调用其实完成了，程序却永远等不到通知。普通的「崩溃、重启、异步调用」本来就有这个问题；只修前三条的话，原来报 1727 的情况会变成一直等

Wine 上游 master（2026-12-22）的 `rpc_assoc.c`、`rpc_message.c` 和我们用的相同，也有这些问题。没有向上游提交。

## Windows 的行为（实测）

Windows 11（`10.0.26300`，`rpcrt4.dll` 文件版本 10.0.26100.9949），`we/tests/rpc_reconnect_probe`，32 位和 64 位，输出见 `rpc_reconnect_probe{,32}.windows.txt`。服务端没运行时调用报 1722，调用途中服务端被杀报 1726，除此之外，每个场景里服务端重启后的第一次调用就成功，异步调用（场景 6、7）也一样，完成事件正常触发。

## 修复

- 连接一归到 `RpcAssoc` 名下就计数，和释放时的减一对上
- 带着非 0 的 group id 绑定、得到 `RPC_S_CALL_FAILED_DNE` 时，把 group id 清零，换新连接用 0 重试一次。没有带 group id 的绑定失败不重试
- `I_RpcSend()` 重连失败、`I_RpcReceive()` 失败时，还掉 binding 的引用
- `I_RpcSend()` 换新连接时，把 `async_state` 带过去

## 验证

2026-12-22。对照的是 we-proton-ge11-14-35，和发布构建 we-proton-ge11-14-36；注明「测试版」的，是在 ge11-14-35 上只重编 `rpcrt4`、还没有带上异步状态那处修改的版本。

- `rpc_reconnect_probe`，Steam Linux Runtime 4.0、WoW64、新前缀。32 位和 64 位结果相同，修复后的输出和 Windows 逐行一致（`.ge35.txt`、`.ge36.txt`）：

  | 场景 | 修复前 | 修复后、Windows |
  |---|---|---|
  | 1 崩溃、重启 | 正常 | 正常 |
  | 2 服务端运行前先调用过一次，之后崩溃、重启 | 1727，重试 5 次仍是 1727 | 正常 |
  | 2 之后释放所有 binding 再新建 | 1727 | 正常 |
  | 3 崩溃后调用过一次，重启，再崩溃、重启 | 第二次重启后 1727 | 正常 |
  | 4 两个接口，崩溃、重启 | 第一个接口 1727 | 正常 |
  | 5 两个调用途中崩溃，重启 | 正常 | 正常 |
  | 6 异步调用，崩溃、重启 | 重启后第一次等不到通知 | 正常 |
  | 7 服务端运行前先调用过一次，异步调用，崩溃、重启 | 1727 | 正常 |

- 各处修改分别起什么作用：只改计数，场景 2、3 恢复，场景 4 仍是 1727；只加重试，场景 2、3、4 都恢复（这两项是在 we-proton-ge11-14-33 上用早一版的 64 位探针测的，不在容器里）。只修引用泄漏，场景 2 仍是 1727，但释放所有 binding 后新建的能用了。没有带上异步状态时（测试版），场景 7 从 1727 变成一直等不到通知
- Wine 自带测试（64 位），ge11-14-35 和 ge11-14-36 各跑一遍：`rpcrt4` 的 cstub、generated、ndr_marshall、rpc、rpc_async、server，`ole32` 的 marshal、compobj，`combase:roapi`，`oleaut32:tmarshal`，都是 0 失败
- 测试版上还跑过：`rpcrt4` 的 cstub、generated、ndr_marshall、rpc、rpc_async、server，`ole32` 的 marshal、compobj、moniker，`combase:roapi`，`oleaut32:tmarshal`，`advapi32` 的 service、eventlog，没有新增失败。`advapi32:service` 两边都有同样的 2 处失败（`service.c:1445`、`1847`）
- `rpcrt4:server` 用固定的 TCP 端口，几份同时跑会互相干扰，新旧 runner 都会随机失败。一份一份地跑，ge11-14-35 和测试版各 6 次都是 2271 项、0 失败
- `we/tests/regress.sh` 和 we-proton-ge11-14-35 的基线逐项相同

## 没有处理的

几个线程在服务端重启后同时发出第一次调用，可能各自拿到不同的 group id，而空闲连接不区分 group；之后用 context handle 的调用有可能走到另一个 group 的连接上，服务端报句柄无效。第一次连接任何服务端时本来就有这个竞争，很少见，没有改。

## 没有验证的部分

- 没有用中国移动智能加速器测。它具体碰上的是上面哪一种情况，是从现象推断的，没有它的日志
- 只测了命名管道。改动的代码和协议无关，TCP、`ncalrpc` 没有单独测服务端重启
- 32 位的 Wine 自带测试没有跑
