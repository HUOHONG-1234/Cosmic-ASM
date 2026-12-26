# Cosmic ASM v15（6.6.0 / Silent Sinner in Red）发行说明

当前 `cosmic --version` 输出 `cosmic 6.6.0 (Silent Sinner in Red)`（v22.5）；下文 v15/v21/v22 各章记录 6.0.0–6.6.0 发行线。

## v22.5 — Silent Sinner in Red：把 matmul 追回 NumPy

`cosmic --version` 现输出 `cosmic 6.6.0 (Silent Sinner in Red)`。

- **matmul 线程池（`native/vm/builtins.c`）**：hybrid spin-then-CV wait（`COSMIC_MM_SPIN`，默认 2048 pause，`0` = 纯 CV；主线程独立 `cv_done`；`pending` 原子递减）；自适应线程数校准（首次线程化时自旋栅栏 + 固定空转，`E = host×T1/Tn` 两轮取大、`nt = clamp(2, round(E), host)` 缓存；`#%threads`/`COSMIC_THREADS` 优先；`COSMIC_MM_CALIBRATE=0` 回退 host；`COSMIC_MM_DEBUG=1` 打印校准结果）；每 worker + 主线程持久打包缓冲（不再每 call malloc/free）；`busy` CAS 让并发 `matrix_mul`（task worker）回退单线程 band。
- **分块参数 NC 64 → 512**：A 面板重打包次数从 `n/64` 降到 `n/512`；交错 best-of-40 单线程 FMA：256³ 0.0475→0.0434、512³ 0.0501→0.0444、1024³ 0.0688→0.0533 ns/op。k 2× 展开 / 32B 对齐 / 共享 B 打包经微基准判定无收益或 <5%，未采纳；打包占比 256³ 7%、512³ 4%。新增 `scripts/bench_matmul.py`。
- **同语义双栏记分**：`scripts/bench_vs_python.py` 新增 `numpy_strict` 列（`np.add.accumulate(out=...)` 顺序累加参照，map/branch/call 沿用 numpy，matmul 无严格 NumPy 形态为 `-`）与 `--gate`/`--gate-ratio`。实测（`--reps 5 --aot --gate`）：`#%reassoc+#%fma` 对 NumPy 默认 6/6 胜，matmul JIT 0.022 vs NumPy 0.024（0.913x）、AOT 0.021（0.867x；复跑第二轮 0.020/0.019 vs 0.022）；`numpy_strict` 归约 2.37–2.72 vs 我们默认 1.07–1.08（2.2–2.5x 胜）；gate 全 PASS。
- **`#%fastfloat = on|off`**：一条指令 = `#%reassoc = on` + `#%fma = on`（不新增 flag 位）；`compile.c` 与 `cosmicc.cos` 同步解析（stage0/stage1 字节一致）；`#%fastfloat = on` 隐含 reassoc 使 `#%fold = on` 合法。
- **版本/文档**：6.6.0 “Silent Sinner in Red”；README v22.5 章 + TOC。
- **对手复测（v22.5）**：NumPy 同语义 6/6；GCC 全开对 `-O3`/`-ffast-math` 8/8、对 `-march=native` 7 胜 1 平（call 1.02x）、matmul 0.020–0.022 vs 0.417；MSVC 全开对 o2/avx2/aggr_fair 8/8、matmul 0.019–0.024 vs 1.7–2.0；LuaJIT 默认 7 胜 1 负（call 1.02x）、全开 8/8；Go v3 `#%fma`/opt-in 8/8 不输（scalar/call 0.97–1.13x 噪声带）；Rust 默认对 `-O3` 7 胜 1 平、对 `-march=native` 8/8，opt-in 0.12–0.99x；V8 7 胜 1 平（sum_f32 1.01x）。
- **测试**：`tests/test_v22_matmul.py` 新增 `test_matrix_mul_threads_bitwise_large`（n=256、COSMIC_THREADS 1/2/3/4/6、默认与 `#%fma` 逐位一致）、`test_matrix_mul_large_reference`（512³ 线程 1/4 逐位 + 8 点 Python 参考）、`test_matrix_mul_pool_env_hooks`；`tests/test_v18_loops.py` 新增 6 项 `#%fastfloat` 测试（flag、行为等价、off、非法值、fold 组合、自举对拍）。Windows `pytest` 447 passed / 5 skipped、`ctest` 21/21；WSL `ctest` 20/20、pytest 相关 37 passed；`parity_bootstrap.py --self` 21 文件 + 自举固定点；`check_readme_toc.py` 全过。

## v22.4 — Superego：开关分家与浮点数值家族

`cosmic --version` 现输出 `cosmic 6.5.0 (Superego)`。

- **`#%reassoc` 与 `#%fold` 分家**：`#%reassoc = on` 只允许真实的浮点重结合（向量化归约/多累加器，逐次迭代照算，**计分**）；新的 `#%fold = on` 才允许闭式折叠/嵌套提升（**不计分**），且必须搭配 `#%reassoc = on`（单独打开编译期报错 `'#%fold = on' requires '#%reassoc = on'`）。CBC2 头新增 `CBC_FLAG_FOLD = 0x0010`（CBC1 不认）；VM/JIT/AOT 由 `fold_allowed` 门控折叠路径，`v22_emit_fast_reduce_vec` 仍只由 `reassoc` 门控。自举编译器 `cosmicc.cos` 同步解析 `#%fold`/`#%threads`（stage0/stage1 字节一致）。
- **浮点数值循环家族（`v22loop`）**：新增 `s = s + a[i]*b[i]`（双数组点积 `dot2`；默认 8× 展开串行、`#%reassoc` 下 4×YMM 累加器 16 元素/轮，`#%fma` 用 `vfmadd231pd`）；双数组逐元素 `out[i] = a[i] + b[i]` / `a[i] * b[i]` / `a[i] * K + b[i]` / `y[i] = y[i] + K * x[i]`（AVX2 4 doubles/轮，`#%fma` 用 `vfmadd213pd`/`vfmadd231pd`）；一元 map `a[i] = sqrt|abs|floor|ceil(a[i])`（`vsqrtpd`/`vandpd`/`vroundpd`，同名用户函数遮蔽内建时不走内建路径）。全部默认 IEEE 与解释器位级一致。
- **f32 全链路向量化**：`#%math = float32` 的 map / 逐元素 map2 / scaled / axpy 走 `vcvtpd2ps → 运算（#%fma 用 FMA）→ vcvtps2pd`，4 元素/轮；f32 归约（含 `s = s + a[i] * 1.3`）在 `#%reassoc` 下用两条 4-lane f32 累加器（8 元素/轮）。默认档三端逐位一致，`#%reassoc + #%fma` 容差对拍。
- **`matrix_vec_mul(M, x)`（GEMV）**：`rows×cols` 矩阵乘以长度 `cols` 的向量，每行按 k 升序累加；复用 `matrix_mul` 的持久线程池按行带切分（`COSMIC_THREADS` / `#%threads`；GEMV 的线程门槛 2e5，512×512 即多线程），线程数与串行结果逐位一致。
- **matmul 分块+打包内核（v22.4 补丁）**：`matrix_mul` 改为 4×8 AVX2/FMA 微内核 + A 面板 `[ir][k][4]` / B 面板 `[jr][k][8]` 打包 + 三侧分块（`MC=32 / KC=128 / NC=64`，k 块升序、`#%fma` 才用 FMA，默认与解释器逐位一致）；线程行带按 4 行对齐、补零维守卫、修复线程池扩容时新 worker 误吃旧 job 的竞态（`worker_last = gen` 初始化）。512³ 单线程微基准：非 FMA 0.080 ns/op（端口上限 100%）、FMA 0.049–0.056 ns/op（峰值 70–80%）。256³ 基准：默认 0.917 → 0.039–0.046 ns/op、`#%fma` 0.882 → 0.033–0.042（对 NumPy OpenBLAS 0.022 从 42x 落后缩到 1.5–1.8x）；`bench_v22.py` 的 `MATMUL_COS` 计时前加一次 warm-up（对齐 NumPy 测法的两次预热）；`tests/test_v22_matmul.py` 新增 `test_matrix_mul_odd_shapes_parity`。
- **map_f64 2x 展开**：`v22_emit_vec_map` 的 AVX2 主循环 8 doubles/轮 + 4-wide 尾巴，`map_f64` 0.212 → 0.20–0.21 ns/op（对 rustc native 0.222 从 1.02x 变 0.91–0.94x 胜）。
- **全对手复测（v22.4 最终）**：LuaJIT 默认 7 胜 1 负 / 全开 8/8；Go v3 默认输 scalar 1.89x/call 1.91x（FMA 收缩）→ `#%fma` 后 8/8；Rust 默认 4 格大胜+4 格 1.02–1.04x 平手 → `#%fma` 后 scalar/call 0.45–0.52x；CPython+NumPy 对 stdlib 18–4100x，对 NumPy 默认输 pairwise 归约 0.30–0.72x 与 matmul 0.6x，`#%reassoc` 后归约反胜 1.7–4.9x；GCC 全开对 `-O3`/`-march=native`/`-ffast-math` 均 8/8；MSVC 全开对 o2/avx2/aggr_fair 8/8，默认对 aggr_fair 8/8 不输；V8 默认 4 胜 4 平（串行链延迟地板）。
- **对比 GCC 13.2（`scripts\bench_vs_gcc.py --aot --reps 5`，v22.4 状态）**：`#%reassoc + #%fma` 对 `gcc -O3` 8/8 胜（0.06–0.44x）、对 `gcc -O3 -march=native` 7 胜 1 平（call 1.00x、scalar 0.91x 反超）、对 `gcc -O3 -march=native -ffast-math` **8/8 胜**（scalar 0.85x、sum 0.55x、dot 0.54x、sum_f32 0.45x、map 0.66x、branch 0.14x、call 0.77x、matmul 0.13x）；GCC 的 `-ffast-math` 归约是真实 AVX2 重结合（不是折叠），脚本新增 `gcc_fast_fair`（volatile 常量）对照列与 `cosmic_fma`/`cosmic_reassoc` 分列。默认 IEEE 档对 `gcc -O3` 6 胜 2 平（dot/sum_f32 1.00x）。
- **测试**：`tests/test_v22_loops.py` 新增 `test_numeric_family_default_parity` / `test_numeric_family_optin_reassociation` / `test_f32_family_default_parity` / `test_f32_family_optin_reassociation`（dot2、map2、scaled、axpy、abs/floor/ceil/sqrt、别名 `axpy(y,y)`、长度 0/3/17/301 与 f32 对应项）；`tests/test_v22_matmul.py` 新增 `test_matrix_vec_mul_parity`（1/9/24/512 尺寸、`COSMIC_THREADS=1` vs `4` 逐位一致、与参考循环及 Python 值对拍、三后端对拍）；`tests/test_v18_loops.py` 新增 `#%fold` flag/报错/自举对拍。

v15 是 v10（Omega）之后原生工具链的集成收尾版本：把 v11–v14 的原生化、自举、优化器、密码学与严格模式完整打包，并新增 **CosmicSession 全栈嵌入 ABI** 与 **Linux（Debian / Arch x86_64）支持**。仓库只保留源码；预编译包以 GitHub Releases 附件为准，本地可用被 git 忽略的 `prebuilt/v15/` 暂存。

## v22.3 — Invisible Full Moon：并发修包、向量化收尾与自研 HTTPS

`cosmic --version` 现输出 `cosmic 6.1.0 (Invisible Full Moon)`。

- **task worker 继承 JIT/K 优化配置**：`task_start` 起的新 VM 以前 `vm_load` 后 jit 字段为空，worker 全程解释执行（同 1e8 次循环主线程 32ms vs worker 17390ms）。新增 `vm_jit_clone_config()`，`task_worker_exec` 在 `vm_load` 后继承 `cpu_tier` 与 JIT 使能/阈值/统计；复现用例 17390ms → 47ms，6 worker × 4e8 次循环加速 3.7x。
- **去分支与 branch 向量化**：`v22loop` 新增 AVX2 4×i64 lane 的 `(i & mask) == 0` 菱形（16 次迭代/pass，带符号溢出检测 deopt）与一般 `if (a CMP b) s += p else s += q` 的 `cmovcc` 无分支标量版（`p`/`q` 为 local 或 int imm）。`branch` 0.32 → 0.097 ns（追平 `rustc -C target-cpu=native` 的 `vblendvpd` 版本）。新增 `v22_emit_bitzero_diamond_vec`、`v22_try_ifelse_add`，帧临时区 32 → 64 字节。
- **f32 归约向量化**：`#%math = f32` 的数组归约走 AVX2（数组存储恒为 f64，按 f64 读入后 `vcvtpd2ps` 到 2 个 4-lane f32 累加器，8 元素/轮，横加回标量），嵌套归约上提同步支持 f32。f32 向量化归约会改变求和顺序，因此只在 `#%reassoc` 下启用（默认档 `sum_f32` 保持逐位串行的 1.06 ns/元素，与 V8 持平）；f32 dot 仍保持标量（精度）。
- **matmul 寄存器分块 + 多线程**：`matrix_mul` 重写为 4×4 分块标量内核与 4 行 × 8 列 AVX2/FMA 内核（8 个 YMM 累加器 + 尾列/尾行标量），0.19 → 0.07–0.10 ns/乘加（默认档）；新增新文件级指令 `#%threads = N`（0..64，0 = 自动；写 CBC2 头 offset 74 的 `flags2`，`cosmic dump` 显示 `threads=N`）与 `COSMIC_THREADS` 环境变量覆盖，持 persistent 线程池按行带切分（每行只被一个 worker 写 → 结果逐位一致），512×512 六线程 3.6x、256×256 2.6x。
- **自研 HTTPS（TLS 1.3 + X.509 验链）**：新增 `native/vm/tls_{sig,x509,net,tls13}.{h,c}`——X25519 密钥交换、AES-128-GCM-SHA256 / ChaCha20-Poly1305-SHA256、完整 HKDF-Expand-Label 密钥表、记录层 AEAD（nonce = iv XOR seq、inner content type、忽略中间盒 CCS）、CertificateVerify（ecdsa_secp256r1_sha256 / rsa_pss_rsae_sha256 / ed25519）与 Finished 校验；证书侧自带 DER/X.509 解析、有效期与 SAN dNSName（含通配）主机名校验、BasicConstraints cA 中间链、ECDSA P-256 / RSA PKCS#1 v1.5 / RSA-PSS / Ed25519 验签（`tls_sig.c` 自带定长大整数 + P-256 雅可比点乘 + 模幂），信任锚取 Windows 系统 ROOT 存储（CryptoAPI）或 Linux `ca-certificates.crt`，可用 `COSMIC_TLS_CAFILE` 指定 PEM 包。
- **语言层**：新内建 `https_request(url [, method [, extra_headers [, body [, timeout_ms]]]])`，返回 5 字段记录 `{ ok, status, headers, body, error }`（程序侧声明 `record HttpResponse { ok, status, headers, body, error }` 后 `r.ok`/`r.status` 等字段即可编译，前端 `builtin_record_return` 提供返回记录类型）；`http://` 直接拒绝；chunked 与 `Content-Length` 都能在收满后立即收尾（不依赖对端关闭）。`cosmicrt` AOT 镜像不引入 Winsock/crypt32，`https_request` 在其中返回错误记录（`native/rt/rt_https_stubs.c`）。
- **侧信道缓解**：`Finished`/证书签名/PKCS#1 DigestInfo/PSS 哈希全部走 `cosmic_ct_equal`；临时私钥、共享密钥、握手/主密钥、连接密钥在返回或关闭时 `cosmic_secure_zero`；记录认证失败即中断连接。`tests/test_v22_ct.py` 固化这些不变量。
- **测试**：`tests/test_v22_https.py`（12 项：GET/chunked/POST 回显、RSA 叶子证书、中间 CA 链成功/缺中间失败、错误 CA、主机名不匹配、过期证书、篡改记录、`http://` 拒绝、连接被拒）、`tests/test_v22_ct.py`（2 项）、`native/tests/test_tls_sig.c`（11 条验签正反用例）；`tests/test_v22_concurrency_jit.py`（3 项）、`tests/test_v22_loops.py` 的 branch 变体对拍、`tests/test_v22_matmul.py` 的多线程逐位一致与 `#%threads` 解析。

## v22.2 — DLL 编写、导入 ABI、Linux ELF AOT 与 VS Code 插件

- **DLL 编写**：新增 `#export <fn> (类型...) -> 类型 [as SYM]`（**不进 CBC2 字节码**）与 `cosmic build file.cos --dll`，产出可被 `LoadLibrary`/`ctypes` 装到任意基址的 win-x64 DLL。PE 写入器新增 `IMAGE_FILE_DLL`、导出目录与 `.reloc`（生成代码绝对地址 + 运行时镜像 DIR64）；运行时新增 `cosmic_rt_dll_*` ABI（建 VM / 压参 / 调用 / 取返回值与错误）；每个导出由自动生成的 C ABI thunk 包装，支持 INT/INT32/UINT32/BOOL/FLOAT(F64)/FLOAT32/STR/PTR/VOID，最多 8 参数；内置导出 `cosmic_dll_last_error()`；`--dll` + `.cbc` 被拒，仅 win-x64。
- **DLL 导入 ABI 增强**：`#dll` / `calldll` / `cdll = come` 改为按 `#extern` 类型序列生成动态 ABI thunk（Windows x64 + Linux SysV），支持 int/float 混合、最多 12 个参数、`FLOAT32` 参数与返回、`INT32` 符号扩展 / `UINT32` 零扩展；缺库与错误消息保持原样。
- **Linux x86-64 ELF AOT**：`cosmic build x.cos --x64` 在 Linux 产出静态 ELF64 `ET_EXEC`（不做 ARM、不做 `.so`）。`cosmicrt` 在 Linux 下链接为完整静态非 PIE 可执行文件（`-Ttext-segment=0x800000`，`rt_elf_main.c` 的 `main()` 读配置槽），`rt_image` 支持 ELF 段表，新 `x64_elf` 写入器按原 VA 搬入运行时段并加 `PT_GNU_STACK`；AOT 运行时调用按 SysV ABI（rdi/rsi/rdx/rcx/r8/r9）；Windows 产物逐字节不变。Linux 默认输出名 `hello.cos → hello`。
- **优化追平**：AVX2 256 位发射器 + 默认开启的 4×double map 向量化、`#%reassoc` 下单/双精度归约向量化、`(i & 3) == 0` 菱形 4 相位展开（溢出 deopt 回块首）；`#%reassoc` 下新增三类闭式折叠——单循环仿射递推 `x=x*k+c`（含 `leaf(x,c)` 内联形式）→ `k^n` 平方乘、嵌套仿射 map → 仿射对 `(P,Q)` 二进制幂合成后单次 AVX2 pass、嵌套归约 → `reps*k*sum(a)` 一次求和；全部带非有限/越界/`n<=0` 回退，默认 IEEE 模式不受影响。`v22_emit_loop` 对含内部回边的区域直接放弃，JIT 在 `#%reassoc` 下可编译外层区域。**闭式折叠不计入跑分**（它把循环折成公式直接算答案，不是执行速度）；对比表只收默认 IEEE 档与 `#%fma = on`。 对比 Go 1.27（`bench_vs_go --aot`）：默认 IEEE 档 `map` 2.8x、`branch` 2.0x、`matmul` 9x 领先，`sum`/`dot`/`sum_f32` 持平，`scalar`/`call` 因 Go `GOAMD64=v3` 的 FMA 融合慢 ~2x（开 `#%fma = on` 后即追平/反超）。
- **编辑器**：**不再分发 CosmicIDE（含 MSI）**；仓库新增 `editors/vscode/` 纯 JS VS Code 插件（语法高亮含 438 个内建注入、诊断、补全、悬停、跳转、符号/引用、运行/构建/检查/停止命令、`.cgui` 可视化设计器），`scripts/gen_vscode_data.py` 从 `builtins.c` 生成数据，`scripts/package_vscode.py` 无依赖打 `.vsix`。旧宿主仍可用 `cosmic/ide.h` 的 legacy ABI。
- **测试**：`tests/test_v22_dll.py`（14 项，含把 Cosmic DLL 当 `calldll` 目标的往返）、`tests/test_v22_elf.py`（Linux 5 项，含 `.so` 混合 ABI 12 参数调用）、`tests/test_v22_loops.py`（Linux 也跑 AOT）、`editors/vscode/test/*.test.js`（15 项）；`cosmic check --json` 的每条诊断新增 `file` 字段。

## v22 — 乐观执行基础设施、CBC2 TYPES 与快速矩阵内核

- **CBC2 TYPES（TYP1）**：`required_features` bit2；头部 80/84 改为 `types_off/types_size`（88..95 保留 0），TYP1 追加在 CODE 之后，CRC 覆盖全文件。提供确定性的 CFG 类型/纯度/内联/单写者分析器、TYP1 序列化与严格校验（错误前缀 `corrupt CBC2 types:`）。
- **双端发射与运行时**：C `compile.c` 与自举 `cosmicc.cos`（经内部 `__cbc2_types` 复用同一 C 分析器）都发射 TYPES；stage0/stage1 与 `-O3` 优化器对拍逐字节一致。`cosmic dump` 显示 `types=yes/no` 并支持 `--types` 摘要；VM/AOT 懒加载 TYPES（无 TYPES 时加载期推导并缓存），提供 `vm_get_typeinfo()/vm_typeinfo_*` 查询。
- **运行期类型反馈**：新增 `native/vm/feedback.{h,c}`，热循环懒分配，记录执行/稳定/deopt 次数、局部 tag/冲突、site 类型、调用点与分支计数；`--jit-stats` 打印摘要。
- **JIT/数值循环**：缓存 `COSMIC_JIT_DEBUG` 判定修复未编译回边的 `getenv` 热路径开销；`numloop` 支持 `MATH_INT64` 简单整数循环与 `&`/`|`/`^` 位运算；保留 x2 展开、多累加器与 CPU 分级。
- **快速矩阵乘法**：`matrix_mul` 改为 i-k-j 行主序（保持逐元素 k 升序位级一致），x86-64 上 v2+ 使用 AVX2 4 路内核、v2a 且 `#%fma=on` 使用 FMA；256×256 基准约 1.6 → 0.2 ns/乘加。
- **v22.1 类型化循环编译器（JIT + AOT）**：新增 `native/vm/v22loop.{h,c}` 寄存器机循环编译器，支持结构化 CFG 分支、入口守卫版本化 BCE、INT/FP/数组局部直落 GPR/XMM、精确 deopt/guard-fail 重物化；peephole 覆盖标量 FMA 链、整数自增/自加减 out-of-line 溢出桩、`(x & mask) == 0` 无分支菱形、数组 map 与归约整体融合；默认模式 8 路展开保序归约，`#%reassoc` 时改用 4 独立累加器重结合；纯数值叶函数内联；循环旋转+32 字节对齐消除每轮多余分支；JIT 对嵌套外层循环快速放弃以避免编译开销。
- **基准与测试**：`scripts/bench_v22.py`（8 内核 vs V8，支持 `--optin`、`--gate`；opt-in 允许重结合容差校验）、`scripts/bench_vs_luajit.py`、`scripts/bench_vs_gcc.py`、`scripts/bench_vs_msvc.py`、`scripts/bench_vs_go.py`（`GOAMD64=v1/v3`）、`scripts/bench_vs_python.py`（CPython 纯标准库 / NumPy）、`scripts/bench_vs_rust.py`（rustc `opt-level=3` / `target-cpu=native`）；`native/tests/{test_typeinfo,test_feedback,test_v22_runtime}.c`、`tests/test_v22_types.py`、`tests/test_v22_matmul.py`、`tests/test_v22_loops.py`。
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
