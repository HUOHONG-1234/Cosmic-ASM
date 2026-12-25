# Cosmic ASM v15（6.0.0 / Nyx）发行说明

对应 tag：`v6.0.0`（`cosmic --version` 输出 `cosmic 6.0.0 (Nyx)`）。

v15 是 v10（Omega）之后原生工具链的集成收尾版本：把 v11–v14 的原生化、自举、优化器、密码学与严格模式完整打包，并新增 **CosmicSession 全栈嵌入 ABI** 与 **Linux（Debian / Arch x86_64）支持**。仓库只保留源码；预编译包以 GitHub Releases 附件为准，本地可用被 git 忽略的 `prebuilt/v15/` 暂存。

## v22.2 — DLL 编写、导入 ABI、Linux ELF AOT 与 VS Code 插件

- **DLL 编写**：新增 `#export <fn> (类型...) -> 类型 [as SYM]`（**不进 CBC2 字节码**）与 `cosmic build file.cos --dll`，产出可被 `LoadLibrary`/`ctypes` 装到任意基址的 win-x64 DLL。PE 写入器新增 `IMAGE_FILE_DLL`、导出目录与 `.reloc`（生成代码绝对地址 + 运行时镜像 DIR64）；运行时新增 `cosmic_rt_dll_*` ABI（建 VM / 压参 / 调用 / 取返回值与错误）；每个导出由自动生成的 C ABI thunk 包装，支持 INT/INT32/UINT32/BOOL/FLOAT(F64)/FLOAT32/STR/PTR/VOID，最多 8 参数；内置导出 `cosmic_dll_last_error()`；`--dll` + `.cbc` 被拒，仅 win-x64。
- **DLL 导入 ABI 增强**：`#dll` / `calldll` / `cdll = come` 改为按 `#extern` 类型序列生成动态 ABI thunk（Windows x64 + Linux SysV），支持 int/float 混合、最多 12 个参数、`FLOAT32` 参数与返回、`INT32` 符号扩展 / `UINT32` 零扩展；缺库与错误消息保持原样。
- **Linux x86-64 ELF AOT**：`cosmic build x.cos --x64` 在 Linux 产出静态 ELF64 `ET_EXEC`（不做 ARM、不做 `.so`）。`cosmicrt` 在 Linux 下链接为完整静态非 PIE 可执行文件（`-Ttext-segment=0x800000`，`rt_elf_main.c` 的 `main()` 读配置槽），`rt_image` 支持 ELF 段表，新 `x64_elf` 写入器按原 VA 搬入运行时段并加 `PT_GNU_STACK`；AOT 运行时调用按 SysV ABI（rdi/rsi/rdx/rcx/r8/r9）；Windows 产物逐字节不变。Linux 默认输出名 `hello.cos → hello`。
- **优化追平**：AVX2 256 位发射器 + 默认开启的 4×double map 向量化、`#%reassoc` 下单/双精度归约向量化、`(i & 3) == 0` 菱形 4 相位展开（溢出 deopt 回块首）；`#%reassoc` 下新增三类闭式折叠——单循环仿射递推 `x=x*k+c`（含 `leaf(x,c)` 内联形式）→ `k^n` 平方乘、嵌套仿射 map → 仿射对 `(P,Q)` 二进制幂合成后单次 AVX2 pass、嵌套归约 → `reps*k*sum(a)` 一次求和；全部带非有限/越界/`n<=0` 回退，默认 IEEE 模式不受影响。`v22_emit_loop` 对含内部回边的区域直接放弃，JIT 在 `#%reassoc` 下可编译外层区域（`bench_vs_msvc --aot` 的 `msvc_aggr` 8 项全不输）。
- **编辑器**：**不再分发 CosmicIDE（含 MSI）**；仓库新增 `editors/vscode/` 纯 JS VS Code 插件（语法高亮含 438 个内建注入、诊断、补全、悬停、跳转、符号/引用、运行/构建/检查/停止命令、`.cgui` 可视化设计器），`scripts/gen_vscode_data.py` 从 `builtins.c` 生成数据，`scripts/package_vscode.py` 无依赖打 `.vsix`。旧宿主仍可用 `cosmic/ide.h` 的 legacy ABI。
- **测试**：`tests/test_v22_dll.py`（14 项，含把 Cosmic DLL 当 `calldll` 目标的往返）、`tests/test_v22_elf.py`（Linux 5 项，含 `.so` 混合 ABI 12 参数调用）、`tests/test_v22_loops.py`（Linux 也跑 AOT）、`editors/vscode/test/*.test.js`（15 项）；`cosmic check --json` 的每条诊断新增 `file` 字段。

## v22 — 乐观执行基础设施、CBC2 TYPES 与快速矩阵内核

- **CBC2 TYPES（TYP1）**：`required_features` bit2；头部 80/84 改为 `types_off/types_size`（88..95 保留 0），TYP1 追加在 CODE 之后，CRC 覆盖全文件。提供确定性的 CFG 类型/纯度/内联/单写者分析器、TYP1 序列化与严格校验（错误前缀 `corrupt CBC2 types:`）。
- **双端发射与运行时**：C `compile.c` 与自举 `cosmicc.cos`（经内部 `__cbc2_types` 复用同一 C 分析器）都发射 TYPES；stage0/stage1 与 `-O3` 优化器对拍逐字节一致。`cosmic dump` 显示 `types=yes/no` 并支持 `--types` 摘要；VM/AOT 懒加载 TYPES（无 TYPES 时加载期推导并缓存），提供 `vm_get_typeinfo()/vm_typeinfo_*` 查询。
- **运行期类型反馈**：新增 `native/vm/feedback.{h,c}`，热循环懒分配，记录执行/稳定/deopt 次数、局部 tag/冲突、site 类型、调用点与分支计数；`--jit-stats` 打印摘要。
- **JIT/数值循环**：缓存 `COSMIC_JIT_DEBUG` 判定修复未编译回边的 `getenv` 热路径开销；`numloop` 支持 `MATH_INT64` 简单整数循环与 `&`/`|`/`^` 位运算；保留 x2 展开、多累加器与 CPU 分级。
- **快速矩阵乘法**：`matrix_mul` 改为 i-k-j 行主序（保持逐元素 k 升序位级一致），x86-64 上 v2+ 使用 AVX2 4 路内核、v2a 且 `#%fma=on` 使用 FMA；256×256 基准约 1.6 → 0.2 ns/乘加。
- **v22.1 类型化循环编译器（JIT + AOT）**：新增 `native/vm/v22loop.{h,c}` 寄存器机循环编译器，支持结构化 CFG 分支、入口守卫版本化 BCE、INT/FP/数组局部直落 GPR/XMM、精确 deopt/guard-fail 重物化；peephole 覆盖标量 FMA 链、整数自增/自加减 out-of-line 溢出桩、`(x & mask) == 0` 无分支菱形、数组 map 与归约整体融合；默认模式 8 路展开保序归约，`#%reassoc` 时改用 4 独立累加器重结合；纯数值叶函数内联；循环旋转+32 字节对齐消除每轮多余分支；JIT 对嵌套外层循环快速放弃以避免编译开销。
- **基准与测试**：`scripts/bench_v22.py`（8 内核 vs V8，支持 `--optin`、`--gate`；opt-in 允许重结合容差校验）、`scripts/bench_vs_luajit.py`；`native/tests/{test_typeinfo,test_feedback,test_v22_runtime}.c`、`tests/test_v22_types.py`、`tests/test_v22_matmul.py`、`tests/test_v22_loops.py`。
- **尚未完成**：完整 Tier1 通用 Baseline JIT、Tier2 类型特化/PIC/内联、Tier3 NIR（GVN/LICM/BCE/PBQP/展开/调度）、Tier3b Trace、显式 SIMD 归约/映射向量化（当前为 4 路展开多累加器）与 AOT 静态 Tier3 共享。

## v21（6.0.0 发行线）— CBC2 主线、CBC1 ESU、任意精度 int 与 PHP 风格容错

### CBC2 字节码（默认且唯一输出）

- 新格式 `CBC2`：96 字节扩展头（`version=2`、`header_size=96`、`isa_version=2`、段表指针、`required_features`、`build_id` 等）+ 4×16 字节段表（CONST/FUNC/LINE/CODE）+ 全文件 CRC32；常量池/函数表/行表/代码段编码与既有 opcode 编号保持不变。
- 所有消费者统一走 `cbc_open()` / `cbc_verify2()`（`native/isa/cbc.c`）：校验头/段/CRC/常量/函数/行表/线性解码/分支与 try 目标/栈深 BFS/入口边界/feature 与 math_mode 匹配；畸形输入给出明确错误。
- `cosmicc`、`cosmic build`、`cosmic run` 缓存、`vm_load`、AOT `x64_codegen.c`、反汇编 `disasm.c` 与自举 `cosmicc.cos` 全部输出或读取 CBC2；stage0/stage1 对普通、PYINT 与 tolerant 源文件逐字节一致。
- `cosmic dump` 自动识别 CBC2 / CBC1（ESU legacy）。

### CBC1 进入 3 个月 ESU（只读兼容）

- CBC1 不再作为编译输出；ESU 期间仅修复重大安全问题，期满冻结为长期只读兼容加载。
- 加载 CBC1 打印一次性提示 `warning: CBC1 bytecode is in ESU legacy mode; rebuild as CBC2`；`--no-warnings` / `COSMIC_NO_DEPRECATION=1` 可静默。
- `cosmic convert <in.cbc> -o <out.cbc>`：CBC1→CBC2 迁移（校验后重写头/段表/CRC 并复制代码段）；CBC2 输入校验后拷贝。
- `cosmic build <CBC1.cbc>`（非 `--x64`）拒绝并提示迁移；`--x64` 打印弃用警告后仍可构建原生可执行文件。
- 新增 `tests/fixtures/cbc1/{simple,loops,tryfunc}.{cos,cbc}` 固定回归样本。

### Python 风格任意精度 int（`#%math = int` / `pyint`）

- 新增 `MATH_PYINT = 7`；`#%math = int` 与别名 `pyint`、`math_run ... = ? -int` / `-pyint`；CBC2 `required_features` bit0。
- 小整数继续 `V_INT` 快路径，溢出自动提升 `V_BIGINT`；`/` 真除法返回 float，`//` floor 除法，`%` 符号随除数，`**` 精确整数幂/负指数浮点，任意精度补码位运算与算术右移，int/bigint/float 精确混合比较。
- `type_of`/`is_int`/`is_bigint`、`to_number`、`pow`、`abs`、`hex`/`unhex`、`json_encode`/`json_decode`（超大 JSON 整数不再降级 double）完成 bigint 审计；数组/矩阵仍为 double 存储并在文档中列为已知限制。
- 解释器、通用 JIT 与 x64 AOT 结果一致；默认数学模式仍为 `float64`，旧程序零回归。

### PHP 风格 opt-in 容错（`#%tolerant = on|off|php` / `--tolerant`）

- 新增 CBC2 flag bit3 与 `required_features` bit1；`strict` 与 `tolerant` 互斥（同时开启为编译错误）。
- 可恢复错误变为 `line N: warning: ...` + 回退值继续执行（退出码 0，不触发 try/catch）：浮点 `/0` → `±inf`/`nan`、整数 `//`/`%0` → `none`、数组/记录/全局/`up`/数值强制与 `want_int` 错误按表回退、常见 builtin 参数/格式错误 → warning + `none`；编译错误、校验错误、OOM、递归超限、raise/宿主错误与 I/O 仍硬失败。
- 新增 `warnings_count()`、`warnings_get(i)`、`warnings_last()`、`warnings_clear()`；warning 上限 1024 条并记录丢弃数；`--no-warnings` 静默 stderr 但保留计数。
- 嵌入 API：`CosmicHooks.warning`、`COSMIC_OPT_TOLERANT`、`COSMIC_OPT_NO_WARNINGS`、`CosmicRunOptions.no_warnings`；`VmHostHooks.warning`。
- `vm->tolerant` 时禁用数值循环特化（`jit_compile_numeric` / AOT），通用 JIT/AOT 快路径在可恢复错误处 deopt/回退共享 VM helper，三后端 warning 与输出一致。

### 验证与示例

- 新增 C 单测 `native/tests/test_cbc2.c` 与 Python 测试 `tests/test_v21_cbc2.py`、`tests/test_v21_pyint.py`、`tests/test_v21_tolerant.py`。
- 新增示例 `examples/v21_pyint.cos`、`examples/v21_tolerant.cos`；完整规格与回退表见 `README-syntax.md` 的 v21 章。

## v15 新增

### CosmicSession：宿主只填表，VM/运行时层负责全部收尾

- 新增公开头 `native/include/cosmic/runtime.h`，实现位于 `libcosmic_core`（`libcosmic_core.dll` / `libcosmic_core.so`）。
- 宿主只提供声明：
  - `CosmicHostTable`：`write` / `read_line` / `exec` 回调与宿主函数声明表；
  - `CosmicRunOptions`：优化级别、严格模式、`working_dir`、`argv`、JIT/外部命令等选项。
- 原生会话拥有全部资源与生命周期：`#%include` / HOP 预处理、编译、严格检查、`-O1/-O2` 优化、CBC1 字节码、line map、诊断、VM、AOT（win-x64）、停止状态与 arena 内存。
- 比 Lua C API 更宽容的约定：
  - `CosmicSession` 是不透明代际句柄（不是裸指针）；重复 `free`、旧句柄、无效索引、NULL/半截表、非法宿主函数声明都安全返回/跳过；
  - 所有 API 不抛异常、不 longjmp 穿透宿主；回调失败转为普通 Cosmic 运行时错误；
  - 诊断、运行结果、预处理文本、line map、字节码在 `cosmic_session_free` 前始终有效（append-only 快照）；
  - 运行期错误已由会话映射回**原始文件/行**；`working_dir` 运行结束自动恢复；
  - 宿主函数使用借用 `CosmicValueSpec` 参数 + 栈上结果，VM 深拷贝，宿主不需要 `cosmic_value_free`；
  - 支持跨线程 `cosmic_session_request_stop`，失败/停止后会话可直接复用，无需手动 reset。
- 提供 `cosmic_session_compile` / `compile_source` / `check` / `preprocess` / `build_exe` / `compile_and_run` / `session_call` / `run_once` 与最小示例 `embed_session_demo.c`。
- 旧的 `cosmic_ide_*`（`cosmic/ide.h`）与纯字节码 `cosmic_vm` API（`cosmic/vm.h`）保持兼容；新宿主推荐 `CosmicSession`。CosmicIDE 已迁移到该 ABI。

### Linux 支持（优先 Debian / Arch x86_64）

- 原生工具链可在 Linux x86_64 上从源码构建并运行：
  - `cosmic`（统一 CLI）、`cosmicc`（源码编译器）、`cosmicvm`（字节码 VM）、`cosp`（包管理器）；
  - CBC1 portable 字节码、VM 与混合循环 JIT、`libcosmic_core.so`（CosmicSession / IDE ABI）、`libcosmic_vm.so`（嵌入 VM）；
  - 修复 Linux 下 JIT 的 System V AMD64 ABI（参数寄存器、辅助函数调用、可执行页 `mprotect` / `munmap`），默认 `cosmic run` 的 JIT 与解释器结果一致。
- 提供 Debian 与 Arch 发行包：
  - Debian：`cosmic-asm_6.0.0-1_amd64.deb`；
  - Arch：`cosmic-asm-6.0.0-1-x86_64.pkg.tar.zst`（并提供 `packaging/linux/PKGBUILD` 模板）；
  - 通用包：`cosmic-6.0.0-linux-x64.tar.gz`、`cosmic-embed-6.0.0-linux-x64.tar.gz`。
- 安装内容：`/usr/bin/{cosmic,cosmicc,cosmicvm,cosp}`、`/usr/include/cosmic/{vm,runtime,ide}.h`、`libcosmic_core.so`、`libcosmic_vm.so*`、`LICENSE`、`README-syntax.md`、`RELEASE_NOTES.md`。
- 本地打包脚本：`scripts/package_release.py`（通用 zip/tar.gz）与 `scripts/package_linux.py`（`.deb` / Arch `.pkg.tar.zst`）。本机可用 WSL2 Ubuntu 构建；`prebuilt/v15/` 为本地暂存目录（被 `.gitignore` 忽略）。

### 其它 v15 收尾

- 新增 `native/tests/test_session.c` 与 `native/tests/test_ide_abi.c`，覆盖表复制、容错句柄、旧快照持久化、include+HOP 映射、strict/opt/cwd/argv、宿主函数、`session_call`、跨线程 stop/recovery、`run_once` 与旧 ABI 兼容。
- 发布流程新增 `RELEASE_NOTES.md` 作为 GitHub Release 正文，并在工具链包中附带 `libcosmic_core`、公开头文件与 `embed_session_demo.c`。

## 自 v10（Omega）以来的主要累积变化

- **v11 Harald**：原生 C 工具链（CBC1、`cosmicc`、`cosmicvm`、`cosp`）、`cosmic_core`/嵌入 VM、Win32 安装器与 CosmicIDE MSI。
- **v12 Tabby Cat**：x86-64 AOT（win-x64 PE 内嵌运行时）、混合循环 JIT、亚毫秒级进程内启动、跨平台可嵌入 VM 与 portable 字节码、产物独立发行。
- **v12.2 / v12.3**：编译器自举（`cosmicc` 用 Cosmic ASM 重写，C stage0 与自举 stage1 逐字节一致）、`-O0/-O1/-O2` 优化级别、`bytes_*` 热路径。
- **v13 Lynx**：可靠密码学（SHA-256/512、SHA3-256、HMAC/HKDF/PBKDF2、AEAD ChaCha20-Poly1305/AES-128-GCM、X25519/Ed25519、scrypt、编码）与侧信道缓解、OS CSPRNG、通用 API 扩充。
- **v14 Nyx**：优化器 v2（`-O1/-O2`、`#%no-precompute*`）、原生 CLI 重做、严格模式（编译期静态拒绝 + 运行期空值检查）、新增 119 个内置 API（共 309 个内置）。

### 破坏性变更 / 移除

- **v14 起删除 Python 参考解释器与 C11 后端**：`cosmic_interpreter/`、Python 版 `cosp`/CLI/REPL/TUI 全部移除；不再提供 `--legacy-c` / `python -m cosmic_interpreter`。语义基准固定为原生 `-O0`（C stage0 与自举 stage1 逐字节一致）。
- CBC1 字节码 portable 目标（`TARGET_PORTABLE`）可跨 win-x64 / linux-x64 使用；带 host target 标记的字节码只能在对应平台运行。
- **AOT 平台**：`cosmic build --x64` 在 Windows 生成 win-x64 PE（`--dll` 生成 DLL），在 Linux 生成 x86-64 ELF 可执行文件；ARM 与 Linux `.so` 导出不支持，`--dll` 仅 win-x64。
- **CosmicIDE 不再分发**：v22.2 起仓库不再包含/发布 CosmicIDE 与它的 MSI，编辑器支持改由 `editors/vscode/` 的 VS Code 插件提供；`native/include/cosmic/ide.h` 的 legacy ABI 保持兼容。

## 下载与校验

Release 资产（`v6.0.0`）：

| 平台 | 工具链 / 安装包 | 嵌入包 |
| --- | --- | --- |
| Windows x64 | `cosmic-6.0.0-win-x64.zip`（内含 `cosmic-setup.exe`、SDK 库与头文件） | `cosmic-embed-6.0.0-win-x64.zip` |
| Linux x64（Debian/Arch 通用） | `cosmic-6.0.0-linux-x64.tar.gz` | `cosmic-embed-6.0.0-linux-x64.tar.gz` |
| Debian / Ubuntu amd64 | `cosmic-asm_6.0.0-1_amd64.deb` | — |
| Arch x86_64 | `cosmic-asm-6.0.0-1-x86_64.pkg.tar.zst` | — |
| 校验 | `SHA256SUMS.txt` | |

```bash
# 校验所有资产（在包含下载文件的目录中执行）
sha256sum -c SHA256SUMS.txt
```

### Windows

```powershell
Expand-Archive .\cosmic-6.0.0-win-x64.zip -DestinationPath cosmic-6.0.0
.\cosmic-6.0.0\cosmic.exe --version
# 或运行安装器
.\cosmic-6.0.0\cosmic-setup.exe
```

### Debian / Ubuntu

```bash
sudo apt install ./cosmic-asm_6.0.0-1_amd64.deb
cosmic --version
# 或解压通用包直接运行
tar -xzf cosmic-6.0.0-linux-x64.tar.gz -C cosmic-6.0.0
./cosmic-6.0.0/cosmic --version
```

### Arch Linux

```bash
sudo pacman -U cosmic-asm-6.0.0-1-x86_64.pkg.tar.zst
cosmic --version
# 或使用 PKGBUILD 模板（将 tar.gz 与 PKGBUILD 放在同目录）
# makepkg -si
```

### 发布包内容

- 工具链包包含：`cosmic` / `cosmicc` / `cosmicvm` / `cosp`（Windows 另有 `cosmic-setup.exe`）、`lib/libcosmic_core.*`（CosmicSession/IDE ABI）、`lib/libcosmic_vm.*`（嵌入 VM）、`include/cosmic/{vm,runtime,ide}.h`、`examples/embed_session_demo.c`、`LICENSE`、`README-syntax.md`、`RELEASE_NOTES.md`。
- 嵌入包仍是轻量 VM 层：`include/cosmic/vm.h`、`lib/` 下 `cosmic_vm` 静态/动态库与 CMake 配置、`examples/embed_demo.c`。
- `libcosmic_vm.a` 在缺少 binutils `ar` 的最小工具链里会被跳过（CMake 给出提示），此时嵌入包仅包含共享库。

## 已知限制

- **Linux 无 AOT ELF**：x86-64 AOT 仅实现 win-x64 PE；Linux 使用 CBC1 portable 字节码 + VM/循环 JIT。
- **`.cgui` GUI 后端仅 Win32**：Linux 上 GUI 为 headless，`.cgui` 文件仍可在支持的编辑器中编辑；运行窗体需要 Windows 或自行使用兼容层。
- **JIT 协作式停止**：解释器循环/调用/sleep 检查停止请求；开启 JIT 时不保证中断已编译循环（CosmicSession/IDE 默认关闭 JIT）。
- **Wine 兜底**：若当前 Linux 发行版暂时无法运行原生包，可自行安装 Wine 运行 Windows 版工具链；该方式非官方支持，不随包附带 Wine。
- **glibc 基线**：Debian 包在 Debian 12（glibc 2.36）或更老 glibc 基线（如 WSL2 Ubuntu 22.04 的 2.35）构建，适用于 Debian 12+ 与 Arch（滚动 glibc）。具体依赖见 `.deb` 的 `Depends: libc6 (>= ...)`。
- Linux 构建/测试环境为 gcc + CMake + Ninja/Make；`cosp` 下载需要 `curl`；源码构建完整测试还需要 Python 3 与 pytest。

## 验证摘要

- Windows：`ctest` 10/10、`pytest` 281 passed、bootstrap parity 53/53、`--selftest` 通过（CosmicIDE 4.0）。
- Linux (WSL2 Ubuntu 22.04 / x86_64)：`ctest` 9/9、`pytest` 244 passed / 37 skipped（AOT/GUI 等平台项按预期跳过）、`cosmic run` 默认 JIT 与 `--no-jit` 输出一致。
- 版本校验：`python scripts/check_release_version.py v6.0.0 --native-dir native/build` 通过。
