# wine 0071：IP_UNICAST_IF 传入本地 IPv4 地址时按地址反查接口

## 现象

部分 TUN 模式程序（本次在中国移动智能加速器的 `WintunSocks.exe` 中复现）在将默认路由接管到虚拟网卡后，为了让自己直连出口或代理节点的 socket 绕开虚拟网卡，调用 `setsockopt(s, IPPROTO_IP, IP_UNICAST_IF, &val, sizeof(val))`，但传入的 `val` 是宿主机物理出口网卡的 **IPv4 地址**（网络字节序 `in_addr`），而不是网络字节序的接口索引（`0.0.0.x`）。

在已有补丁 `0017` 的实现中，`set_unicast_if()` 直接执行 `if_indextoname(ntohl(val), name)`。由于 `ntohl(ipv4_addr)` 不对应任何有效接口索引，`if_indextoname()` 返回 `NULL`，整个调用直接返回 `STATUS_INVALID_PARAMETER`，既没有设置 `IP_UNICAST_IF` 也没有绑定 `SO_BINDTODEVICE`，导致出站直连/隧道包被路由表重新送入虚拟网卡形成回环。

## 根因

`dlls/ntdll/unix/socket.c` 的 `set_unicast_if()`（由 `0017` 引入）仅支持将 4 字节参数解释为网络字节序接口索引，未在 `if_indextoname()` 失败时回退按本地 IPv4 地址匹配接口。

由于 `0.0.0.0/8` 为保留地址段，正常本地 IPv4 地址的第一个字节均非零（`ntohl(addr) >= 0x01000000`），不会与真实 Linux 接口索引冲突；仅在 `if_indextoname()` 查不到索引时才回退 `getifaddrs()` 匹配 `AF_INET` 的 `sin_addr.s_addr`，对按标准 `htonl(ifindex)` 调用的程序完全无影响。

## Windows 行为与依据

- Microsoft 文档说明 `IP_UNICAST_IF` 接受网络字节序接口索引（`0.0.0.x`），而 `IP_MULTICAST_IF` 明确支持在 `0.0.0.0/8` 之外传入接口的 IPv4 地址。
- 实机观察到中国移动智能加速器的 Windows 版 `WintunSocks.exe` 对直连出站 socket 传入了出口网卡的本地 IPv4 地址给 `IP_UNICAST_IF`。
- **未在原生 Windows 上单独编写探测程序验证 `tcpip.sys` 对 `IP_UNICAST_IF` 传入非 `0.0.0.x` IPv4 地址的返回码与绑定语义**；若维护者希望先在 Windows 实测后再决定是否合并，可将该项视为待实测验证。

## 修复

修改 `dlls/ntdll/unix/socket.c`（在 `0017` 之上）：

- 新增 `find_ipv4_ifname(UINT32 addr, char name[IFNAMSIZ])`（在 `HAVE_IFADDRS_H` 下遍历 `getifaddrs()`，匹配 `AF_INET` 且 `sin_addr.s_addr == addr` 的接口并拷贝其接口名）。
- 在 `set_unicast_if()` 中：当 `index != 0` 且 `if_indextoname(index, name)` 失败时，调用 `find_ipv4_ifname(val, name)`；命中后再通过 `if_nametoindex(name)` 换算出真正的网络字节序索引 `optval = htonl(index)`，依次传给 Linux 的 `setsockopt(IP_UNICAST_IF)` 与 `setsockopt(SO_BINDTODEVICE)`。
- 使用 `memcpy` 读取 `in_buffer`，避免严格别名与未对齐访问风险。

## 排查过程与弯路

最初以为 `0017` 已经完全覆盖 `IP_UNICAST_IF`，但抓包与调试显示代理出站连接仍然不断掉进 `wt_*`。检查传入 `IOCTL_AFD_WINE_SET_IP_UNICAST_IF` 的参数值才发现该程序传入的是物理网卡 IPv4 地址而非接口索引，从而命中了 `if_indextoname() == NULL` 的直接失败分支。

## 验证

- **源码补丁检查**：在 WE-Proton 当前基线（`ValveSoftware/wine` `a47c73f5` + `0017`）上 `git apply --check` 零偏移通过。
- **运行期行为验证**：在 `we-proton-ge11-14-33` 环境下对 `x86_64-unix/ntdll.so` 应用等价 `getifaddrs()` IPv4 回退补丁后实测，代理出站 TCP/UDP 流量稳定绑定至命名空间出口网卡（`enp5s0`），不再回环进入虚拟网卡 `wt_*`。

## 未验证

- 未在原生 Windows 上用独立探测程序验证 `setsockopt(IPPROTO_IP, IP_UNICAST_IF, &ipv4_addr, 4)` 的确切行为与 `getsockopt` 读回值。
- 尚未在 Steam Linux Runtime 4.0 SDK 容器中以 `--enable-werror` 完整重编并运行 `ws2_32:sock` 回归测试。
- 尚未测试 IPv6 对应选项 `IPV6_UNICAST_IF` 或同一 IPv4 地址配置在多块网卡上的边界情况。
