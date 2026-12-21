# 0073：每次打开文件，wineserver 漏掉一份路径

补丁：`patches/wine/0073-server-Don-t-leak-the-file-name-when-opening-a-file.patch`（`server/fd.c`）。

## 现象

GE-Proton 的 [issue #1152](https://github.com/GloriousEggroll/proton-ge-custom/issues/1152) 报告 GE-Proton11-16、11-19 的 wineserver 内存随打开文件的次数增长，不释放。我们基于的 GE-Proton11-14 也一样：同一个文件打开、关闭 20 万次，wineserver 的常驻内存多约 25 MB。漏掉的大小随路径长度变化。程序全部退出、wineserver 结束后才会还给系统。

## 根因

wine-staging 的 `ws2_32-af_unix/0003-server-Allow-for-deletion-of-socket-files.patch` 要在打不开 socket 文件时也能删掉它，所以在 `open_fd()` 里提前用 `realpath()` 算了一次 `fd->unix_name`。后面处理普通文件、目录和 socket 的分支里原有的那次计算还在，直接覆盖了指针，前一份没有释放。

## 修复

去掉后面那次重复计算，以及跟着重复的三个 `closed_fd` 赋值。两次算的是同一个路径，前一次的结果已经填进 `closed_fd`。

## 验证

`we/tests/file_open_loop_probe.sh`，Steam Linux Runtime 4.0、新前缀，同一个会话里依次打开 1000、20 万、20 万次后 wineserver 的常驻内存：

| | 1000 次 | 再 20 万次 | 再 20 万次 |
|---|---|---|---|
| we-proton-ge11-14-35 | 18144 KiB | 43148 KiB | 68152 KiB |
| we-proton-ge11-14-36 | 17916 KiB | 17920 KiB | 17936 KiB |

Wine 自带测试（64 位），we-proton-ge11-14-35 和 we-proton-ge11-14-36 各跑一遍，没有新增失败：

- `kernel32:file`、`kernel32:change`、`kernelbase:file`：两边都是 0 失败（`change` 在机器很忙时旧版有过一次 3 处失败，重跑为 0）
- `ntdll:file` 49 处、`ntdll:directory` 1 处、`kernel32:path` 21 处、`ws2_32:sock`（含删除 socket 文件）32 处失败，两边是同样的行。`sock` 用固定端口，两份同时跑会互相占用

## 没有验证的部分

- 没有在 WeGame 和游戏里长时间运行、观察内存
- 32 位的 Wine 自带测试没有跑（改动只在 wineserver，和程序的位数无关）
