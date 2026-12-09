# wine 0072：DnsQueryConfig 支持 DNS_CONFIG_FLAG_ALLOC

## 现象

调用 `DnsQueryConfig(DnsConfigDnsServerList, DNS_CONFIG_FLAG_ALLOC, NULL, NULL, &pServers, &len)` 的 Windows 程序（本次在中国移动智能加速器的 `WintunSocks.exe` 中复现）在查询系统 DNS 服务器列表时失败：Wine 忽略了 `flag = DNS_CONFIG_FLAG_ALLOC (0x1)`，直接将调用方传入的指针变量长度（64 位下为 `8` 字节，或 `0`）当作 `IP4_ARRAY` 输出缓冲区大小比较，返回 `ERROR_MORE_DATA` 且未分配结果缓冲区。

## 根因

1. `include/windns.h` 未定义 `DNS_CONFIG_FLAG_ALLOC` (`0x00000001`)；
2. `dlls/dnsapi/query.c` 的 `DnsQueryConfig()` 仅打印了 `flag` 参数，随后完全忽略它，直接按调用方自备扁平缓冲区的方式分发到 `get_dns_server_list()` 等内部函数。

## Windows 行为与依据

依据 Microsoft Learn `DnsQueryConfig` 文档：

- `Flag` 传入 `DNS_CONFIG_FLAG_ALLOC` (`0x00000001`) 时，由 `DnsQueryConfig` 自行分配结果缓冲区，`pBuffer` 指向一个接收指针的变量（`*(void **)pBuffer = ptr`），调用方随后使用 `LocalFree` 释放；
- 使用 `DNS_CONFIG_FLAG_ALLOC` 时忽略输入 `*pBufLen` 的值，并在成功返回时写入分配块大小。

**未在原生 Windows 上运行独立探测程序核对边缘情况**（例如 `pBuffer == NULL` 时的返回码、宽字符配置项 `*pBufLen` 返回字节数还是字符数，以及未识别 flag 位的处理）。

## 修复

修改 `include/windns.h` 与 `dlls/dnsapi/query.c`：

- 在 `include/windns.h` 中定义 `#define DNS_CONFIG_FLAG_ALLOC 0x00000001`。
- 将 `DnsQueryConfig()` 既有的 `switch (config)` 拆为内部函数 `query_config()`。
- 新增 `query_config_alloc()`：当 `flag & DNS_CONFIG_FLAG_ALLOC` 置位时，先以 `buffer = NULL` 探测所需长度，按结果类型（兼容 Wine 现有 `get_hostname_w()` 以 `WCHAR` 计数返回长度的语义）通过 `LocalAlloc(LMEM_FIXED, ...)` 分配内存，再次调用 `query_config()` 填充（若期间列表变长触发 `ERROR_MORE_DATA` / `ERROR_INSUFFICIENT_BUFFER` 且新长度严格增大则重分配重试），成功后写入 `*(void **)buffer = ptr` 与 `*len = size`。

## 排查过程与弯路

起初观察到加速器启动阶段读取本机 DNS 服务器列表失败；排查 `dnsapi.dll` 反汇编与 `DnsQueryConfig` 参数后发现调用方传入了 `flag = 1` (`DNS_CONFIG_FLAG_ALLOC`) 且 `len = 8`，而 Wine 的 `get_dns_server_list` 仍要求 `*len >= FIELD_OFFSET(IP4_ARRAY, AddrArray[num])`，导致直接返回 `ERROR_MORE_DATA`。

## 验证

- **源码补丁检查**：在 WE-Proton 当前基线（`ValveSoftware/wine` `a47c73f5` + `dwproton/0039,0040,0042,0044`）上 `git apply --check` 零偏移通过。
- **运行期行为验证**：在 `we-proton-ge11-14-33` 环境下对 `x86_64-windows/dnsapi.dll` 应用 `DNS_CONFIG_FLAG_ALLOC` 分配路径补丁后，`WintunSocks.exe` 通过 `DnsQueryConfig(DnsConfigDnsServerList, DNS_CONFIG_FLAG_ALLOC, ...)` 正常取得 DNS 服务器列表并继续初始化。

## 未验证

- 未在原生 Windows 上运行 `DnsQueryConfig` 探测程序核对 `DNS_CONFIG_FLAG_ALLOC` 在 `pBuffer == NULL`、空 DNS 列表、以及各 `DnsConfig*` 枚举项上的精确返回码和 `*pBufLen` 语义。
- 尚未在 Steam Linux Runtime 4.0 SDK 容器中完整重编并运行 `dnsapi:query` 回归测试（源码版使用 `LocalAlloc(LMEM_FIXED, ...)`，与微软文档的 `LocalFree` 约定一致，区别于热补丁阶段使用的 `HeapAlloc`）。
