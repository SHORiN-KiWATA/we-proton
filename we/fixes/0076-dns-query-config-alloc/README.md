# 0076：DnsQueryConfig 忽略 DNS_CONFIG_FLAG_ALLOC

补丁：`patches/wine/0076-dnsapi-Support-DNS_CONFIG_FLAG_ALLOC-in-DnsQueryConf.patch`（`dlls/dnsapi/query.c`、`include/windns.h`）。

问题由 Xunflash 在 [PR #3](https://github.com/SHORiN-KiWATA/we-proton/pull/3) 里报告，补丁是我们对照 Windows 重新写的。

## 现象

带 `DNS_CONFIG_FLAG_ALLOC` 调用 `DnsQueryConfig` 时，`pBuffer` 指向一个指针变量，应该由系统分配缓冲区再把指针写进去。我们忽略这个标志，把它当成普通缓冲区：

- 有多个 DNS 服务器时放不下，返回 `ERROR_MORE_DATA`
- 64 位程序、只有一个 DNS 服务器时正好放得下，返回成功，但指针变量里是服务器数量和 IP 地址，程序一用就崩溃

## Windows 的行为

`we/tests/net_config_probe.c` 在 Windows 11 上实测（32 位、64 位）：

- 传入的长度必须不小于一个指针，否则返回 `ERROR_MORE_DATA`，长度改成指针的大小，指针变量不动
- 成功时长度改成数据的字节数，缓冲区用 `LocalFree()` 释放
- `pBuffer` 为 NULL 时返回成功和数据的字节数
- 查询本身失败时返回原来的错误，指针变量不动

PR 的版本忽略传入的长度，和第一条不符。

## 修复

按上面的行为实现。`DnsQueryConfig` 原有的部分移到 `query_config()`，没有改动。

## 验证

DNS 服务器列表和主机名的分配模式，返回值、长度、释放方式全部和 Windows 一致，32 位、64 位都跑过。we-proton-ge11-14-36 上探针在这一步崩溃。

Wine 自带的 `dnsapi:query`（64 位）修复前后都是 0 失败。

## 已知差异

不带这个标志时，Wine 原有的几处和 Windows 不同，这次没有改：主机名查询缓冲区不够时返回 122（Windows 是 234），长度按字符算（Windows 按字节），没有域名时返回空字符串（Windows 返回 14）。
