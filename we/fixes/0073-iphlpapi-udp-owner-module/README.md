# wine 0073：实现 GetOwnerModuleFromUdpEntry 与 GetOwnerModuleFromUdp6Entry

## 现象

需要按进程归属识别 UDP 流量的 Windows 网络代理/加速程序（本次在中国移动智能加速器的 `WintunSocks.exe` 中复现）在通过 `GetExtendedUdpTable(..., UDP_TABLE_OWNER_MODULE)` 枚举 UDP 端口表后，会导入或动态查找 `iphlpapi.dll` 的 `GetOwnerModuleFromUdpEntry` / `GetOwnerModuleFromUdp6Entry`。在当前 Wine 中，这两个导出在 `iphlpapi.spec` 中仍被注释为 stub，导致导入缺失或 `GetProcAddress` 失败。

## 根因

`dlls/iphlpapi/iphlpapi_main.c` 已经实现了完整的内部辅助函数 `get_owner_module_from_pid()`，并且已经导出实现了 TCP 对应的 `GetOwnerModuleFromTcpEntry` 和 `GetOwnerModuleFromTcp6Entry`，但尚未为其 UDP 对应项 `GetOwnerModuleFromUdpEntry` / `GetOwnerModuleFromUdp6Entry` 添加导出、声明和薄封装实现。

## Windows 行为与依据

依据 Microsoft Learn `GetOwnerModuleFromUdpEntry` / `GetOwnerModuleFromUdp6Entry` 文档及 Wine 既有 `GetOwnerModuleFromTcpEntry` / `GetOwnerModuleFromTcp6Entry` 的一致实现：

- 参数签名与行为同 TCP 对应项一致，仅输入结构体分别为 `PMIB_UDPROW_OWNER_MODULE` 与 `PMIB_UDP6ROW_OWNER_MODULE`（`include/udpmib.h` 均已定义，且包含 `dwOwningPid` 字段）；
- `entry == NULL` 时返回 `ERROR_INVALID_PARAMETER`，其余参数检查与进程路径查询完全复用 `get_owner_module_from_pid()`。

**未在原生 Windows 上单独编写 UDP 归属模块探测程序**，按公开文档与 Wine 现有 TCP 侧实现对齐。

## 修复

修改 `include/iphlpapi.h`、`dlls/iphlpapi/iphlpapi.spec` 与 `dlls/iphlpapi/iphlpapi_main.c`：

- 在 `include/iphlpapi.h` 中补充 `GetOwnerModuleFromUdpEntry` 与 `GetOwnerModuleFromUdp6Entry` 函数声明；
- 在 `dlls/iphlpapi/iphlpapi.spec` 中启用 `@ stdcall GetOwnerModuleFromUdp6Entry( ptr long ptr ptr )` 与 `@ stdcall GetOwnerModuleFromUdpEntry( ptr long ptr ptr )`；
- 在 `dlls/iphlpapi/iphlpapi_main.c` 中实现这两个函数，与 `GetOwnerModuleFromTcpEntry` / `GetOwnerModuleFromTcp6Entry` 一样校验 `entry != NULL` 后委托给 `get_owner_module_from_pid(class, buffer, size, entry->dwOwningPid)`。

## 排查过程与弯路

程序在加载或初始化 UDP 进程识别逻辑时找不到 `iphlpapi.dll!GetOwnerModuleFromUdpEntry` 导出。检查 Wine 源码发现 `get_owner_module_from_pid()` 及 `MIB_UDP[6]ROW_OWNER_MODULE` 结构定义均已齐备，仅缺两个转发导出。

## 验证

- **源码补丁检查**：在 WE-Proton 当前基线（`ValveSoftware/wine` `a47c73f5` + `0015` + `0053`）上 `git apply --check` 零偏移通过。
- **运行期行为验证**：在 `we-proton-ge11-14-33` 环境下对 `x86_64-windows/iphlpapi.dll` 补齐这两个导出并委托至内部 `get_owner_module_from_pid()` 后，`WintunSocks.exe` 正常解析导入并完成启动与运行。

## 未验证

- 尚未在 Steam Linux Runtime 4.0 SDK 容器中以 `--enable-werror` 完整重编并运行 `iphlpapi:iphlpapi` 回归测试（含 32 位 WoW64）。
- 未在原生 Windows 上逐项比对 `GetOwnerModuleFromUdpEntry` / `GetOwnerModuleFromUdp6Entry` 在所有异常入参（例如 `dwOwningPid == 0` 或无权限进程）下的返回码差异。
