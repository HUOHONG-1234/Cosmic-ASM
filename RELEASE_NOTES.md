# Cosmic ASM v15（6.0.0 / Nyx）发行说明

对应 tag：`v6.0.0`（`cosmic --version` 输出 `cosmic 6.0.0 (Nyx)`）。

v15 是 v10（Omega）之后原生工具链的集成收尾版本：把 v11–v14 的原生化、自举、优化器、密码学与严格模式完整打包，并新增 **CosmicSession 全栈嵌入 ABI** 与 **Linux（Debian / Arch x86_64）支持**。仓库只保留源码；预编译包以 GitHub Releases 附件为准，本地可用被 git 忽略的 `prebuilt/v15/` 暂存。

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
- **AOT 平台限制**：`cosmic build --x64` 仍只生成 **win-x64 PE**；Linux 上会明确报不支持，不会生成可执行的 ELF。Linux 请使用 portable `.cbc` + `cosmic run` / JIT，或 `cosmic build --x64` 仅用于 win-x64。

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
