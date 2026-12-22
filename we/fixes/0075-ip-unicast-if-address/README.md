# 0075：IP_UNICAST_IF 传接口的 IPv4 地址时失败

补丁：`patches/wine/0075-ntdll-Accept-a-local-address-for-IP_UNICAST_IF.patch`（`dlls/ntdll/unix/socket.c`，在 0017 的基础上）。

问题由 Xunflash 在 [PR #3](https://github.com/SHORiN-KiWATA/we-proton/pull/3) 里报告，补丁是我们对照 Windows 重新写的。

## 现象

TUN 模式的加速器要让自己的直连流量走物理网卡，调用 `setsockopt(IP_UNICAST_IF)` 时传的是物理网卡的 IPv4 地址，而不是接口索引。我们返回 10022，直连流量又被路由表送回隧道。

## Windows 的行为

微软文档只写了接口索引。`we/tests/net_config_probe.c` 在 Windows 11 上实测（UDP、TCP，32 位、64 位相同）：

| 传入的值 | 结果 |
|---|---|
| 网络字节序的索引（`0.x.x.x`） | 成功 |
| 不存在的索引 | 10022（`WSAEINVAL`） |
| 本机某个网卡的 IPv4 地址 | 成功，读回那个网卡的索引 |
| 不是本机的地址 | 10049（`WSAEADDRNOTAVAIL`） |

`getsockopt` 读回的索引是**主机字节序**，和设置时不同。

## 修复

第一个字节不是 0 时当作地址，用 `getifaddrs()` 找到对应的接口，再按索引设置。错误码和读回的字节序也改成和 Windows 一致。

## 验证

同一个探针在 we-proton-ge11-14-36、加上本补丁的构建和 Windows 上各跑一遍：返回值、错误码、读回值全部和 Windows 一致，指定网卡地址后 UDP 的源地址是那块网卡的。

Wine 自带的 `ws2_32:sock`（64 位）修复前后都是 32 处失败，在同样的行。

## 已知差异

- 传 `127.0.0.1` 后再连外部地址，Windows 返回 10051（网络不可达），Linux 上 UDP 的 `connect` 会成功

## 没有验证的部分

- 没有在加速器里实际跑过
- `IPV6_UNICAST_IF` 没有动
