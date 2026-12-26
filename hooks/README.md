# hooks — 独立可用的 Hook 管理机制

这套代码来自 RenderDoc 的 `hooks/`（hooks.h + hooks.cpp + win32_hook.cpp），但**不再依赖 RenderDoc 的 `common/` 和 `strings/`**：
现在只依赖 C++ 标准库和 Win32 API，可以直接拷进任何 Windows C++ 项目使用。

保留的是 RenderDoc 那套好用的“管理机制”：

* Hook 集合自注册（静态对象构造时登记，不需要维护中央列表）；
* 声明式登记：`库名 -> 函数名 -> 替换函数 + 原函数指针槽位`；
* 延迟应用：登记阶段不碰任何模块，`RegisterHooks()` 时才统一安装；
* 首次加载回调：库第一次被发现有函数被 hook 时回调一次；
* 自动传播：拦截 `LoadLibrary*` / `GetProcAddress`，后加载的 DLL 也会被 hook；
* 优先级：库按登记顺序、库内函数按名字查找，先登记的先命中；
* `HookedFunction<T>`：强类型的原函数指针，调用处不用强转；
* 手动模式：`Win32_RegisterManualModuleHooking()` + `Win32_ManualHookModule()`；
* `RemoveHooks()` / `Refresh()`：可撤销、可重新安装；
* 忽略列表：可整体跳过某个模块的 IAT。

## 文件

| 文件 | 作用 |
| --- | --- |
| `hooks.h` | 公共接口（RenderDoc 风格，可直接沿用按 RenderDoc 写法写的 hook set） |
| `hooks_internal.h` | 内部日志宏，仅 .cpp 使用 |
| `hooks.cpp` | Hook 集合注册表、`LibraryHook` 生命周期、日志输出 |
| `win32_hook.cpp` | Windows IAT 后端：解析 PE、打补丁、拦截 loader、序号导入、手动模式 |
| `hooks_win32.h` | Windows 专属扩展（手动 hook、加载拦截） |

`hooks_win32.h` 单独存在是为了让 `hooks.h` 不包含 `windows.h`，方便其他平台/头文件复用。

## 依赖替换对照

| RenderDoc 里的东西 | 这里的替代 |
| --- | --- |
| `RDCERR/RDCWARN/RDCDEBUG` | `HOOKS_ERROR/HOOKS_WARN/HOOKS_DEBUG`，默认输出到调试器，可用 `LibraryHooks::SetLogCallback()` 接管 |
| `Threading::CriticalSection` / `SCOPED_LOCK` | `std::mutex` + `std::lock_guard`（并刻意不在持锁时调用 loader，避免与加载器锁反序死锁） |
| `strlower` / `_stricmp` | 本地 ASCII 大小写转换 |
| `StringFormat::Wide2UTF8` | `WideCharToMultiByte(CP_UTF8, ...)` |
| `RDCMIN/RDCMAX/RDCEraseEl` | `std::min`、聚合初始化 |
| `RDCASSERTEQUAL` | 移除；`LoadLibraryW` 返回的句柄与快照不一致时直接跳过该模块 |
| `RDOC_BASE_NAME`/`STRINGIZE` | 用 `GetModuleHandleExW(FROM_ADDRESS)` 拿自身模块句柄，按句柄排除 |
| `ENABLED(VERBOSE_DEBUG_HOOK)` | `LibraryHooks::SetLogLevel(HookLogLevel_Debug)` 运行时开关；`HOOKS_STRIP_DEBUG_LOGS` 可编译期剔除 |
| `ScopedSuppressHooking`（只有声明） | 有真实实现：作用域内绕过 loader 拦截，拿真实导出 |

## 用法

```cpp
#include "hooks/hooks.h"
#include "hooks/hooks_win32.h"   // 用到手动模式/加载拦截时才需要

// 1. 一个 hook 集合。全局对象在构造时自动登记，不需要 REGISTER 宏。
struct D3D11Hooks : LibraryHook
{
  HookedFunction<HRESULT(WINAPI *)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT,
                                   const D3D_FEATURE_LEVEL *, UINT, UINT, ID3D11Device **,
                                   D3D_FEATURE_LEVEL *, ID3D11DeviceContext **)>
      CreateDevice;

  void RegisterHooks() override
  {
    CreateDevice.Register("d3d11.dll", "D3D11CreateDevice", (void *)&Hooked_CreateDevice);
    LibraryHooks::RegisterLibraryHook("d3d11.dll",
                                      [](void *module, const char *name) { /* 首次加载 */ });
  }

  static HRESULT WINAPI Hooked_CreateDevice(/* ... */);
};

static D3D11Hooks g_D3D11Hooks;

// 2. 尽早调用一次。通常在注入 DLL 的 DllMain(DLL_PROCESS_ATTACH) 里，
//    或在宿主初始化阶段（越早越好，这样已加载的模块都能第一时间补上）。
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
  if (reason == DLL_PROCESS_ATTACH)
  {
    LibraryHooks::SetLogCallback([](HookLogLevel level, const char *msg) {
      // 接到你自己的日志系统，例如 OutputDebugStringA / spdlog
    });
    LibraryHooks::RegisterHooks();
  }
  else if (reason == DLL_PROCESS_DETACH)
  {
    // 可选，见下面的“卸载与进程退出”
    // LibraryHooks::RemoveHooks();
  }
  return TRUE;
}

// 3. 调用原函数
HRESULT WINAPI D3D11Hooks::Hooked_CreateDevice(/* ... */)
{
  auto real = g_D3D11Hooks.CreateDevice();   // 已填好的真实函数指针
  return real(/* ... */);
}
```

### 常用接口

| 接口 | 说明 |
| --- | --- |
| `LibraryHooks::RegisterHooks()` | 应用所有 hook；在每个 `LibraryHook::RegisterHooks()` 之后统一安装 |
| `LibraryHooks::RemoveHooks()` | 调用各集合的 `RemoveHooks()`，并还原所有改过的 IAT 项；登记信息保留 |
| `LibraryHooks::Refresh()` | 重新扫描所有模块并重新安装（`RemoveHooks()` 之后用它恢复，或进程绕过了 loader 拦截时补装） |
| `LibraryHooks::RegisterFunctionHook(lib, FunctionHook{func, &origPtr, hookPtr})` | 登记函数 hook |
| `LibraryHooks::RegisterLibraryHook(lib, cb)` | 库首次加载且安装完成后回调一次（`cb(void *module, const char *libName)`） |
| `HookedFunction<T>::Register(lib, func, hook)` | 登记并把 `T` 类型的原函数指针填到内部槽位，`operator()` 取用 |
| `LibraryHooks::IgnoreLibrary(name)` | 不 hook 这个模块自身发起的调用（在它被扫描前调用才有效） |
| `LibraryHooks::Detect(exportName)` | 扫所有模块的导出，判断标识是否存在 |
| `LibraryHooks::SetLogCallback(cb)` / `SetLogLevel(level)` | 接管/过滤自身诊断日志（默认 `Warning`，输出到 `OutputDebugStringA`） |
| `ScopedSuppressHooking` | 作用域内不做重定向；例如想拿真实 `GetProcAddress` 结果时 |
| `Win32_RegisterManualModuleHooking()` | 停止自动扫描全部模块，之后只处理手动传入的模块 |
| `Win32_ManualHookModule(name, handle)` | 立即处理一个模块（补装它 import 的 hook + 触发该库的加载回调） |
| `Win32_InterceptLibraryLoads(cb)` | 在真实 `LoadLibrary*` 之前回调，可替换返回值（用于重定向 DLL 加载） |

## Windows 后端做了什么

1. **扫描所有已加载模块**，解析 PE 的导入表；
2. 当某个模块 import 了被 hook 的库/函数时，把 IAT 项改成替换函数（`VirtualProtect` → 写 → 还原保护）；
3. 被 hook 库第一次出现时，用 `GetProcAddress` 把各函数的**原函数指针**填好（先填指针，后打补丁，保证 hook 里能安全调用原函数）；
4. 解析导出表，建立“序号 → 名字”映射，处理**按序号导入**（`IMAGE_ORDINAL`）；
5. 拦截 `kernel32.dll` 和 `api-ms-win-core-libraryloader-*` 的 `LoadLibraryA/W/ExA/ExW`、`GetProcAddress`：
   - 后加载的 DLL 会触发一次重扫，从而被补上 hook；
   - `GetProcAddress` 命中被 hook 的函数时返回替换函数，并保证原函数可用；
6. 一个库被加载多份时，第一份记为主模块，其余进 `alternateModules`；库被替换（旧模块已卸载）时重新绑定原函数指针。

### 自身模块不参与打补丁

包含这套代码的模块（`ownModule`，通过 `GetModuleHandleExW(FROM_ADDRESS)` 取得）**永远不会被改 IAT**。
这样 hook 实现里可以直接调用 `LoadLibraryExW` / `GetProcAddress` 而不会递归到自己。

因此：**请把这套代码编进被注入的 DLL，而不是宿主 exe**。如果编进 exe，exe 自己的
`LoadLibrary*` / `GetProcAddress` 导入不会被拦截，之后加载的 DLL 就不会被自动补 hook
（已加载模块的 hook 仍然正常）。

### 默认不碰的模块

`win32_hook.cpp` 里有两类默认跳过（`IsDefaultIgnoredModule`）：

* **loader/C 运行时相关**：`kernel32.dll`、`gdi32*.dll`、`opengl32.dll`、`vulkan-1.dll`、
  `ucrtbase*.dll`、`vcruntime*.dll`、`msvcrt.dll`、`msvcr*/msvcp*`、`nvapi*` 等；
* **其它 overlay/注入器**：`fraps`、`gameoverlayrenderer` 等。

C 运行时（`ucrtbase` / `vcruntime140_1d` 等）必须跳过：它们会在其它 DLL 都已卸载之后
才做进程收尾，如果它们的 IAT 还指着我们这边的函数，收尾时会执行到已卸载的代码，
加载器会吞掉这次异常并中断后续 DLL 的 detach，典型表现是**进程退出时 stdout 缓冲区没有 flush**
（我们在测试里实际踩到过，见下文“测试”）。需要时可以用 `LibraryHooks::IgnoreLibrary()` 追加。

## 卸载与进程退出

* `RemoveHooks()` 只还原 `installedEntries` 里记录过的 IAT 项，并把 hook 集合的
  `RemoveHooks()` 回调都调一遍；登记信息保留，`Refresh()` 可以重新安装。
* 如果注入的 DLL 可能被**在进程退出前卸载**（例如手动 `FreeLibrary`，或宿主会提前退进程），
  建议在 `DllMain(DLL_PROCESS_DETACH)` 里调用 `LibraryHooks::RemoveHooks()`，
  否则 IAT 里会留下指向已卸载代码的指针。多数注入式 overlay 不需要这么做
  （它们随进程一起结束）。

## 测试

`tests/` 按真实注入场景搭的：

* `hooks_test_host.dll`：包含 hook 层的“注入 DLL”，hook 集合和计数器都在这里；
* `hooks_test.exe`：宿主 exe，直接 import 目标库并调用（它的 IAT 会被补丁）；
* `hooks_test_target.dll`：被 hook 的库，导出序号固定（`@2/@3/@4`）；
* `hooks_test_late.dll`：`RegisterHooks()` 之后才加载，用来验证 loader 拦截 + 重扫；
* `hooks_test_ordinal.dll`：只按序号 import 目标库（自定义 import lib，`ordinal_import.def`）；
* `hooks_test_ignored.dll`：`IgnoreLibrary()` 之后加载，验证不会被 hook。

覆盖点：注册前/后行为、`GetProcAddress` 返回替换函数、`ScopedSuppressHooking` 拿真实指针、
库加载回调只触发一次、延迟加载、序号导入、忽略模块、`RemoveHooks()` 还原、`Refresh()` 重装，
以及 `Win32_RegisterManualModuleHooking()` + `Win32_ManualHookModule()` 的手动模式
（ctest 里的 `hooks_test_manual`）。

构建与运行（clang-cl + Ninja，需要 MSVC 环境，脚本已自动加载 vcvars）：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Configure -Build -Test
```

只跑测试：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build.ps1 -Build -Test
```

在 CLion / Visual Studio 里直接打开根 `CMakeLists.txt` 也可以（`IMGUI_OVERLAY_BUILD_TESTS=OFF` 可关掉测试）。

## 与 RenderDoc 行为的差异（有意为之）

* 新增 `SetLogCallback/SetLogLevel`、`ScopedSuppressHooking` 的真实实现、跨平台空实现；
* `FunctionHook` 重复登记时**覆盖**旧项（同一函数名），不会产生重复条目；
* 所有登记/绑定都加锁；`GetProcAddress` 对未绑定的模块做一次按文件名绑定的兜底并缓存负结果；
* 模块扫描时把 `name == null` 的导入描述符、越界的 RVA 都做了防御性检查；
* `LibraryHook` 增加了虚析构，析构时把自己从注册表移除（局部 hook 集合不会留下野指针）；
* `EndHookRegistration()` 的第二遍（补序号导入）保持 RenderDoc 的语义：第二遍期间保留
  `missedOrdinals`，否则“已打过补丁就提前结束”会让按序号导入的模块永远装不上；
* `Win32_ManualHookModule()` 会顺带触发该库待发的加载回调（RenderDoc 里手动 hook 不触发回调）。

## 已知限制

* 只拦截走 **IAT** 的调用；链接器把导入优化成直接调用、或程序自己拼地址的调用不会被拦截。
  delay-load 的导入在解析时会走 `GetProcAddress`，所以可以被拦住。
* x64/x86 都支持；ARM64 未验证。
* 只在 Windows 上实现，其它平台编译通过但 `RegisterHooks()` 只记一条 warning。
* 线程安全按“登记在安装之前完成”设计；如果要在运行中动态追加 hook，请用 `Refresh()` 让新条目生效。
