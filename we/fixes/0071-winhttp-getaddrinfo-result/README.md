# 0071：WinHTTP 传给 GetAddrInfoW 的结果指针没有初始化

补丁：`patches/wine/0071-winhttp-Initialize-the-result-pointer-passed-to-GetA.patch`（`dlls/winhttp/net.c`）。

## 现象

YY 语音 9.61（32 位）在 we-proton-ge11-12-32 上运行十分钟左右，窗口自己消失。用户说长时间挂着时经常这样。

进程是自己退出的：退出码 0，没有 core dump，是 YY 的崩溃处理程序记下崩溃后结束了进程。YY 的崩溃记录里，出错的位置和调用链是：

```
gslb.dll+0x17218   ← 访问违例
gslb.dll+0x18a2d
WINHTTP.dll+0x15ec2
```

`WINHTTP.dll+0x15ec2` 在装着的 i386 `winhttp.dll` 里，正好是 `resolve_hostname()` 里 `call GetAddrInfoW`（`pServiceName` 为 NULL）之后的返回地址。

## 根因

Wine 的 `dlls/winhttp/net.c`：

```c
static DWORD resolve_hostname( const WCHAR *name, INTERNET_PORT port, struct sockaddr_storage *sa )
{
    ADDRINFOW *res, hints;
    ...
    ret = GetAddrInfoW( name, NULL, &hints, &res );
    if (ret != 0)
    {
        hints.ai_family = AF_INET6;
        ret = GetAddrInfoW( name, NULL, &hints, &res );
```

`res` 没有初始化，进 `GetAddrInfoW` 时是栈上留下的什么值就是什么。真正的 `GetAddrInfoW` 只写不读 `*ppResult`，所以平时没事。

YY 的 `gslb.dll`（它自己的 HTTP-DNS 模块）在进程里挂钩了 `GetAddrInfoW`。挂钩函数（RVA 0x16fb0，5 个参数，`ret 0x14`，第一个参数是一个对象，`+4` 处是真正的 `GetAddrInfoW`）的做法：

- `hints` 不为空且带 `AI_NUMERICHOST` 时直接转给真函数
- 否则对自己 HTTP-DNS 缓存里这个域名的每个 IP，用 `{ai_flags = AI_NUMERICHOST}` 调真函数得到一个节点 `tmp`，再接到列表后面：从 `tail = *ppResult` 开始，`tail->ai_next = tmp`（RVA 0x17218 的 `mov [edi+0x1c], eax`，0x1c 是 32 位下 `ai_next` 的偏移）

也就是说，它把调用方传进来的 `*ppResult` 当成一个已有的列表。Wine 传的是栈上的残留值：

- 残留值指向不可写的地址时，写 `残留值+0x1c` 触发访问违例，就是崩溃记录里的 `gslb.dll+0x17218`
- 残留值碰巧指向可写的内存（比如之前释放掉的堆块）时，不崩，悄悄写坏那块内存；WinHTTP 随后还会拿这个残留值当解析结果去连接，再对它调 `FreeAddrInfoW`

所以只有 YY 的 HTTP-DNS 缓存里有这个域名、又碰上不可写的残留值时才崩，表现为运行一段时间后才闪退。

## Windows 的行为（实测）

Windows 11（`10.0.26300`，`winhttp.dll`/`webio.dll` 文件版本 10.0.26100.9949），`we/tests/winhttp_addrinfo_probe`，32 位和 64 位。探针在进程里挂钩 `ws2_32!GetAddrInfoW`、`GetAddrInfoExW`、`getaddrinfo` 和 `dnsapi!DnsQuery_W`、`DnsQueryEx`（只在函数入口写跳转，不看微软二进制的代码），每次调 WinHTTP 前把下面的栈填满 0xcc，对 `localhost`、`example.com`、解析不了的 `nonexistent.invalid` 和 `127.0.0.1` 各发一次同步、一次异步（`WINHTTP_FLAG_ASYNC`）请求。输出见 `winhttp_addrinfo_probe{,32}.windows.txt`、`winhttp_addrinfo_probe{,32}.append.windows.txt`。

- **Windows 的 WinHTTP 根本不调 `GetAddrInfoW`**，`getaddrinfo`、`DnsQuery_W` 也不调。解析域名的是 `webio.dll`，它调 `GetAddrInfoExW`，带 `OVERLAPPED`（异步解析，立即返回 997 `WSA_IO_PENDING`），`hints` 是 `ai_flags 0x20002`、`AF_UNSPEC`；之后 `mswsock.dll` 调 `DnsQueryEx`
- 每次调用进来时 `*ppResult` 都是 **NULL**，同步、异步、32 位、64 位都一样
- 地址字面量 `127.0.0.1` 不经过任何一个被挂钩的函数
- `append` 模式（挂钩像 YY 那样往传入的列表后面接）在 Windows 上没有被调用到，请求结果和不挂钩时相同

Wine 和 Windows 的调用路径不一样：Wine 的 WinHTTP 直接同步调 `GetAddrInfoW`，先 `AF_INET`，失败再用 `AF_INET6` 重试。挂钩 `GetAddrInfoW` 的程序在 Windows 上看不到 WinHTTP 的调用，在 Wine 上看得到，而且看到的 `*ppResult` 是残留值。Windows 上 `GetAddrInfoExW` 进来的 `*ppResult` 是 NULL，所以修复让 Wine 也传 NULL，没有去改调用的函数。

## 修复

`resolve_hostname()` 里 `res` 声明时设成 NULL，用 `AF_INET6` 重试前再设成 NULL（第一次调用失败后，挂钩过的 `GetAddrInfoW` 不一定把它清掉）。

## 验证

- `winhttp_addrinfo_probe`，Steam Linux Runtime 4.0、WoW64、新前缀，we-proton-ge11-14-34 和只换了两个架构 `winhttp.dll` 的同一个 runner（`winhttp.dll` 用带这个补丁的 Wine 源码在本机编）：

  | | 修复前（`.ge34.txt`） | 修复后（`.ge34-0071.txt`） |
  |---|---|---|
  | 进 `GetAddrInfoW` 时的 `*ppResult`（不带参数） | 同步的 `example.com`、`nonexistent.invalid` 和异步的 `example.com`、`127.0.0.1` 是非 NULL 的残留值，32 位和 64 位相同；其余是 NULL。残留值是前面请求留下的堆指针，不是探针填的 0xcc：WinHTTP 自己更深的栈帧先写过这块栈。异步请求在 WinHTTP 的工作线程里，栈不归探针管，照样会碰上 | 全是 NULL |
  | `append`：挂钩往传入的列表后面接 | 同步的 `example.com`、`nonexistent.invalid`、`127.0.0.1` 进来的是残留值，挂钩把自己的节点接到了残留值指着的旧内存上，WinHTTP 拿旧内存当结果去连，请求超时（12002）；没有崩，是悄悄写坏了内存 | 每次都是「列表为空，放进自己的节点」，请求都去连 127.0.0.1:80，得到 12029（连接被拒），和不挂钩时一致 |

  探针在 Wine 上复现的是「残留值可写」那一种：写坏内存、请求结果错，但没有崩。残留值是什么取决于之前的栈内容，探针没能稳定构造出不可写的残留值，所以没有复现访问违例本身
- 发布构建 we-proton-ge11-14-35 上（`.ge35.txt`、`.append.ge35.txt`，32 位和 64 位）：36 次 `GetAddrInfoW` 调用进来时 `*ppResult` 都是 NULL，`append` 模式每次都是「列表为空」
- YY：2026-12-18，把用 ValveSoftware/wine `proton_11.0` 加上同样改动编出来的 i386 `winhttp.dll` 手工换进装着的 we-proton-ge11-12-32（不是这次的发布构建）。YY 从 21:42:08 运行到 22:26:55（约 45 分钟）没有崩溃，22:26:55 是用户自己关掉的。YY 的崩溃记录（`YYCefBrowserCreator_CrashCache.ini`）里仍然只有修复前 21:28:36 那一次，没有新的转储或 core dump。修复前观察到的那次崩溃发生在运行十分钟左右。只有这一次 45 分钟的运行；用户按以前崩溃的频率判断修复有效

## 排查过程和弯路

1. **弯路：32 位地址空间耗尽**。YY 的 CEF 进程 VmSize 有 3.3–3.7 GB，日志里还有 `Fontconfig error: out of memory`，一开始怀疑 32 位进程地址空间用完。每 20 秒采一次 VmSize，崩溃前几分钟一直持平，排除
2. YY 的崩溃记录给出了 `gslb.dll+0x17218 ← gslb.dll+0x18a2d ← WINHTTP.dll+0x15ec2`。在装着的 i386 `winhttp.dll` 里，0x15ec2 是 `resolve_hostname()` 调 `GetAddrInfoW` 之后的返回地址；看 Wine 源码，`res` 没有初始化
3. 反汇编 `gslb.dll` 的挂钩函数（上面「根因」），确认它把传入的 `*ppResult` 当列表头往后接
4. 用户急着用 YY，先手工换了一个修复过的 i386 `winhttp.dll`（见「验证」），确认不再崩之后再做正式补丁

## 没有验证的部分

- 没有跑 Wine 自己的 winhttp 测试（改动只是把两处指针先设成 NULL）
- 没有用这次的发布构建跑 YY；YY 上的验证用的是 we-proton-ge11-12-32 加手工换上的 `winhttp.dll`，只有一次约 45 分钟的运行
- 探针没有在 Wine 上复现访问违例本身（见上），只复现了写坏内存
- 没有逐一测试其他用 `GetAddrInfoW`/`getaddrinfo` 的 Wine 模块。看源码，同样不初始化结果指针的还有：`GetAddrInfoW` 的 `wininet/utility.c`（`GetAddress()`，和这里几乎一样）、`webservices/listener.c`；`getaddrinfo` 的 `wininet/internet.c`、`winhttp/session.c`（WPAD 检测）、`inetcomm`、`jsproxy`、`rpcrt4`（三处）、`programs/wineboot`。这次只改了 WinHTTP 这一处

