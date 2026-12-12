# 0070　用 route print 查询 IPv4 活动路由

[Wine 补丁](../../../patches/wine/0070-route-Print-the-active-IPv4-routing-table.patch) 新增 `programs/route` 并在 `configure.ac` 注册该程序。

## 现象与定位

雷神加速器从 11.3.3.2 升级到 11.3.3.5 后，模式三在初始化隧道时失败。2026-12-12 在 we-proton-ge11-12-32 上复现，启动器已经启用独立网络命名空间和 `wintun=b`。更新日志记录了 `GateProxyEx.dll` 的替换。

最初怀疑内置 wintun。对照 SDK 日志，两次启动都先尝试打开已有的 utun233，找不到就新建。12 月 12 日的 `acc_2026-12-12.log` 第 136–155 行显示适配器就绪，172.21.0.2/24 校验通过，启动 64 MiB 会话后还完成了 DNS 和接口转发配置。12 月 11 日的成功记录下一步是 `add_default_ipv4_route`。升级后的日志停在第 156–157 行。

```text
16:29:47.585 DEBUG run command: "route print 0.0.0.0"
16:29:47.586 ERROR run command failed: "route print 0.0.0.0", error: program not found
```

Wine 没有提供该命令。单独调用新版 32 位引擎的默认网关查询函数（该版本 RVA 0x24ca60），缺命令时触发 Rust panic，位置为 `leaf/src/common/cmd_windows.rs:124:74`，报 `Failed to execute command`。第 125 行检查进程退出状态。用空输出、返回 0 的程序做对照，仍在第 143 行报 `can't find default route`。给出含默认路由的五列数据后函数成功返回网关。只补一个空程序无法解决问题。

## Windows 依据与实现范围

[Microsoft 的 route 文档](https://learn.microsoft.com/en-us/windows-server/administration/windows-commands/route_ws2008)说明了 PRINT 查询、目标地址及通配符。[MIB_IPFORWARD_ROW2 文档](https://learn.microsoft.com/en-us/windows/win32/api/netioapi/ns-netioapi-mib_ipforward_row2)说明总开销要加上接口 metric。本次没有在原生 Windows 上实测，输出兼容性用实际调用方及独立探针验证。

- `route print` 输出 IPv4 活动路由。`route print 0.0.0.0` 按目标地址筛选。支持 `-4`、`*` 和 `?`。未实现 IPv6、持久路由、主机名解析和增删改命令。未知动词返回非零并输出用法。
- 从 `GetIpForwardTable2` 获取当前命名空间的路由，用 `GetUnicastIpAddressTable` 按 LUID 和前缀选接口地址，用 `GetIpInterfaceTable` 合并 metric。同目标、同前缀的路由按总开销升序打印。没有默认路由时不合成网关。
- 内置 wintun 和 IP Helper 的写路由实现保持原样。程序随 Wine 一起构建，Proton 通过默认前缀向 System32 和 SysWOW64 提供对应架构的 route.exe。

## 验证

2026-12-12，测试基线为 ge11-14-33 加 0062、0063（test-pr1）。使用 Steam Linux Runtime 4.0 SDK，在完整构建目录的独立副本上重新生成 configure 和两个架构的 Makefile，构建 `programs/route/all` 并组装测试 runner。运行环境为 Steam Linux Runtime 4.0、WoW64、临时前缀。

1. 编译 [route_print_probe.c](../../tests/route_print_probe.c) 的 32 和 64 位版本。隔离网络用 dummy 接口 192.0.2.10/24、默认网关 192.0.2.1、metric 42。两个版本在基线上都报 `CreateProcessW` 错误 2，换用测试 runner 后，完整查询、默认路由筛选和无效命令检查都通过。记录在 `we/tests/route_print_probe{,32}.ge33{,-0070}.txt`。
2. 无默认路由时两个架构都读到 0 条。增加第二个出口 198.51.100.2/24、网关 198.51.100.1、metric 10，并加入 TUN 后，两个架构都读到 2 条，实际引擎选中 198.51.100.1。`route print 192.0.2.*` 只打印对应直连网段。记录见 [无网关](../../tests/route_print_probe.ge33-0070-empty.txt) 和 [双网关](../../tests/route_print_probe32.ge33-0070-multi.txt)。
3. 分别用 ge11-12-32 和 test-pr1 创建临时前缀，再切换到测试 runner，两个系统目录均自动补上命令。真实网络上的引擎查询返回与 Linux 路由表相同的网关。
4. 在独立命名空间中用 32 位探针创建 utun233，配置 172.21.0.2/24 并启动 67108864 字节的 Wintun 会话。会话中实际引擎查询得到 192.0.2.1。探针接着用 `CreateIpForwardEntry2` 添加 1.0.0.0/8，`route print 1.0.0.0` 读到下一跳 172.21.0.1、接口 172.21.0.2，最后删除路由成功。已有的 `wintun_probe32` 修复前后输出一致。
5. Wine 自带测试在修复前后用同一组测试程序。真实网络的 iphlpapi 各 3174 项、0 失败，nsi 各 4606 项、同一处失败。隔离网络的 iphlpapi 各 1064 项、0 失败、1 跳过，nsi 各 1724 项、同一处失败。既有失败均为 `nsi.c:1160: Test succeeded inside todo block: got 87.`，没有新增失败。

未重建完整发行包，未启动付费加速会话，未验证实际节点流量和游戏连接。上述引擎测试只调用读取网关的函数，后续路由增删由探针完成。
