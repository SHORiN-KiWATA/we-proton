# 0077：缺少 GetOwnerModuleFromUdpEntry 和 GetOwnerModuleFromUdp6Entry

补丁：`patches/wine/0077-iphlpapi-Implement-GetOwnerModuleFromUdpEntry-and-Ge.patch`（`dlls/iphlpapi/`、`include/iphlpapi.h`）。

由 Xunflash 在 [PR #3](https://github.com/SHORiN-KiWATA/we-proton/pull/3) 里报告，实现方法和 PR 相同。

## 现象

加速器用这两个函数查 UDP 端口属于哪个程序。Wine 只有 TCP 版，UDP 版没有导出。

## 修复

和 TCP 版一样，用表项里的 PID 调用已有的 `get_owner_module_from_pid()`。

## 验证

`we/tests/net_config_probe.c` 打开自己的 IPv4、IPv6 UDP socket，在 `GetExtendedUdpTable` 里找到对应的表项再查询。返回值、需要的长度、模块名都和 Windows 11 一致，包括这些情况：表项为 NULL、长度为 NULL、缓冲区差一个字节、不支持的类别、PID 为 0、PID 不存在。32 位、64 位都跑过。

Wine 自带的 `iphlpapi:iphlpapi`（64 位）修复后 0 失败。
