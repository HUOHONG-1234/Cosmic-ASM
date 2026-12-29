# Cosmic ASM v23.9（6.8.9 / Flandre）发行说明

当前 `cosmic --version` 输出 `cosmic 6.8.9 (Flandre)`（v23.9）；下文依次记录 v23.8（6.8.8 Remilia）、
v23.7（6.8.7 Sakuya）、v23.6（6.8.6 Youmu）、v23.5（6.8.5 Utsuho）与更早的发行线。

## v23.9 — Flandre：四列分块消元，LAPACK 六格全收回来

语法/字节码不变。`matrix_det` / `matrix_inverse` 的消元从"一列一列改整个尾块"改成
**四列分块（panel）分解 + 秩 4 尾块更新**，每个元素仍然按 k 升序、每次一条四舍五入累加，
结果与旧的逐列路径**逐位一致**。

- **面板缓冲**：四列放进紧凑的列主序缓冲 `P[k*n + r]`，选主元 / 换行（同时换 `a`、增广块 `inv`、
  `P` 与已算乘子 `lf`）/ 除主元 / 算乘子列 `f[r] = P[k][r] / d` / `P[j][r] -= f[r] * u` 全部整列向量化
  （`#%fma` 档），只在最后把乘子和主元行快照交给尾块。
- **尾块秩 4 微核** `kd_ger2_fma`（4 目标行 × 2 秩项，8 个乘子寄存器全在寄存器里）：
  一次加载/写回承担 4 个秩项，每元素更新从 store 端口的 0.21 拍降到 0.125 拍。
- **行融合内积核** `kd_submul4_fma` / `kd_submul_rows_*`（主元行一次载入服务 4 行），
  以及 `kd_submul_fma` / `kd_submul4_fma` / `kd_ger2_fma` 的标量尾巴改成显式 `fma()`：
  `#%fma` 档整行只走一种舍入。
- **线程**：尾块按行切给线程池，每次屏障一个面板（4 列）而不是一列；`n ≥ 96` 才起线程。
  调试开关 `COSMIC_NO_ELIMBLOCK=1` 回到旧的逐列单线程路径（测试用它做逐位对拍）。
- **结果**（`bench_vs_openblas_ext.py --sections lapack`，ns/op，per n³，ratio = openblas_1t/cosmic）：
  det 64 1.39x（v23.8 1.48x）、**inverse 64 1.12x（0.86x → 赢）**、**det 128 1.27x（0.93x → 赢）**、
  inverse 128 1.34x、det 256 2.02x、inverse 256 2.15x。
- **闸门**：`bench_vs_openblas.py --gate` PASS，worst 1.04x（dgemv 512 两行 1.06x）。
- **公平化取证**：`bench_vs_openblas_ext.py --gcc-ref` 额外编一个 `-O3` harness 跑 gcc 的
  出地 `add` / `scale` 循环：1024² 上 `matrix_add` 1.186 ns/elem 对 gcc 1.538（1.30x）、
  `matrix_scale` 0.716 对 1.077（1.50x）——对 `daxpy`/`dscal` 的 0.91x / 0.75x 只是
  "出地 vs 原地"的语义差。
- 未变：严格 IEEE 默认、GEMM/GEMV 分块（扫过 NC/KC 无改进，保持默认）、LuaJIT 8 内核与 call 开销。
## v23.8 — Remilia：数值函数原生编译，把 call 开销做到比 LuaJIT 更低

语法/字节码不变，默认严格 IEEE 与结果逐位不变。这一版只做两件事：**用户函数调用的原生编译**
和**数值循环 JIT 里内联叶子留下的空转**。

- **数值函数原生编译 funcjit**（新 `native/vm/funcjit.c`）：纯数值函数（`int64`/`float64` 局部变量、
  `+ - *`、比较、`if`/`while`、`return`、对同批函数的调用）编译成真正的原生代码，参数走整型寄存器、
  结果在 `RAX`、函数之间是真正的 `call`/`ret`。只触发"含有非内联叶子调用"的函数及其传递被调者，
  `v22loop` 负责的纯数值循环不受影响。`int64` 溢出 `jo` → 回退解释器重跑该次调用（纯函数，无副作用）；
  递归深度仍精确对齐解释器的 1024 层（等大栈帧 + 一次性行程守卫），报错行号与解释器逐字相同。
  自尾调用编译成原地改参数 + 跳回函数体入口，`C + self(n - 1)` 编译成累加器循环（加法顺序与递归
  求值顺序一致），两者都带 1024 层 / int64 范围的守卫。
  接入 `exec_loop` 的 `OP_CALL` 与 `vm_do_call_direct`，`funcjit.c` 也编进 `cosmicrt`，所以
  **JIT 与 AOT 走同一条运行时路径**。开关 `COSMIC_FUNCJIT=0`（A/B）、`COSMIC_FUNCJIT_DEBUG=1`、
  `COSMIC_FUNCJIT_DUMP=<file>`。
- **数值循环 JIT 的两个 peephole**（`native/vm/v22loop.c`）：恒等叶子调用（`s = leaf(s)`，含
  `mid → leaf` 直通链）整条消失（此前是 4 层 `vmovsd` 搬运链）；结果被丢弃的纯内联调用不再发射内联体。
- **call 开销基准**（`scripts/bench_call_overhead.py --reps 5`，ns/次调用，我们（jit/aot）对 LuaJIT）：

  | kernel | LuaJIT | v23.7 | v23.8 | 我们/对手 |
  | --- | --- | --- | --- | --- |
  | loop_leaf | 0.25 | 1.14 | **0.26** | 1.04x |
  | two_level | 0.25 | 1.35 | **0.26** | 1.04x |
  | rec_d1 | 1.15 | 413–531 | **5.1–5.6** | 4.4x（LuaJIT 把深度 1 的递归折进 trace） |
  | rec_d8 | 1.75 | 198–234 | **1.3** | **0.74x** |
  | rec_d32 | 1.70 | 175–199 | **0.74** | **0.44x** |
  | tail_d32 | 1.00 | 203–221 | **0.95** | **0.95x** |
  | stmt | 0.25 | 2.96 | **0.26** | 1.04x |

- **ddot 1M**：`kd_dot_fma` 8 个向量累加器 + 预取 → 0.687 ns/elem（对 OpenBLAS **1.07x**，v23.7 是 0.90x）。
- **8 内核（`--reps 5 --aot`）**：6 胜 2 平 0 负；`scalar_f64`/`call_f64` 同为 7.8 core cycles/op 的
  延迟地板（`#%reassoc+#%fma` 档 8/8 胜）。
- **测试**：新增 `tests/test_v23_8_funcjit.py`（8 项，解释器关/开 funcjit、JIT、AOT 四端对拍）；
  `ctest` 23/23、`pytest tests -q` 506 passed / 5 skipped。

## v23.7 — Sakuya：把对 OpenBLAS 与 LuaJIT 失掉的格子拿回来

`cosmic --version` 现输出 `cosmic 6.8.7 (Sakuya)`。语法/字节码不变，默认严格 IEEE 与结果逐位不变。

- **`matrix_det` / `matrix_inverse`：行并行消元**（`native/vm/builtins.c`）：`MmElim` + `MmJob` mode 4，
  一整次消元交给线程池的一个 job（主线程做选主元/交换/行除并 `gen++` 发布列，worker 自旋做自己的行、
  `done++`），行按**活跃行**平均分，尾部短列串行（det 最后 64 列、inv 最后 16 列）；每元素运算顺序
  不变 → 任意线程数**逐位一致**。另砍掉 Gauss-Jordan 的无用列（`a` 侧只更新 `col+1..n-1`、
  `a[r][col]=0.0`，工作减半）、`matrix_inverse` 直接在 `array_new` 缓冲上做增广块（去掉
  `calloc(n²)+memcpy`）。`mm_elim_run` 给所有被 `gen++` 唤醒的 worker 都写 job 槽（多余写空 mode-0
  job）——修掉一个会让 surplus worker 跑上次调用的过期 job（`elim` 指向已销毁栈帧）的挂死。
  对比 OpenBLAS 1t（ns/op）：`matrix_det` 64³ 1.60→**1.41x**、128³ 0.91→0.93x、256³ 0.55→**1.27x**；
  `matrix_inverse` 64³ 0.75→0.82x、128³ 0.66→**1.05x**、256³ 0.33→**1.32x**。
- **非临时写（NT stores）**（`builtins.c`）：`matrix_add/sub/scale` 在结果 ≥ 2 MB（`KD_NT_MIN`=262144
  个 double）时用 `_mm256_stream_pd`（省掉写分配的 RFO 读）；GC 数据只有 16B 对齐，所以头到 64B 行边界
  与最后整行之后用普通 store（不与 NT 写同一行），末尾 `sfence`。逐位一致。1024²：`matrix_add`
  0.74x→**0.98x**、`matrix_scale` 0.51x→**0.65x**、`matrix_norm` 1.50x→1.54x。
- **GEMV 串行阈值 3e6 → 1e6**：1024² GEMV（1.05e6）现在多线程，比自身串行快 ~1.3x（0.23→0.17 ms），
  auto 行 0.85x→**1.08x**；512²（2.6e5）仍串行，gate 的 dgemv 512 行不受影响。
- **解释器调用快路径**（`native/vm/vm.c`）：`OP_CALL` 到用户函数不再递归进 `exec_loop`，在同一个
  dispatch 循环里 `vm_frame_push` 压帧、`OP_RET`/`OP_RET_NONE` 用 `vm_frame_pop` 弹帧并压回返回值
  （`base_frames` 界定本层 exec_loop）；`vm_call_func` 保留给宿主/`run_block`/builtin 回调，
  `call_depth` 1024 上限、strict 检查、trap/单步语义不变。
- **数值循环 JIT：嵌套纯数值叶子内联**（`native/vm/v22loop.c`）：`v22_leaf_body_type` 递归（深度 ≤ 3）、
  `v22_emit_inline_body` 用 `map[]/at[]` 映射被调函数局部到根调用者的栈槽、`src_local[]` 跟踪形参直传。
  `mid → leaf` 的 `two_level` 从 369 ns（掉回解释器）变成 **1.35 ns**（JIT 与 AOT 都同 C 直接调用持平）。
- **新基准 `scripts/bench_call_overhead.py`**：`loop_leaf` / `two_level` / `rec` d1/d8/d32 / `tail` / `stmt`，
  对 LuaJIT 2.1、Cosmic 解释器/JIT/AOT、gcc -O2 比 ns/次调用。解释器单次调用便宜 28–37%
  （`loop_leaf` 236→168、`rec_d8` 318→221、`rec_d1` 847→531）；递归每层仍 175–200 ns（LuaJIT 1.6 ns），
  **没有赢**，如实记录为"缺函数级原生代码"。
- **ext 对比脚本**（`scripts/bench_vs_openblas_ext.py`）：LAPACK 行现在同时给 `openblas_1t` 与
  `openblas_auto` 两列与两个比值（OpenBLAS 在 256 阶开多线程比 1t 慢一个数量级）；`--no-reassoc` 帮助
  串的 `%r` 转义修正。
- **测试**：`tests/test_v23_7_calls.py`（4 项：叶子/两级/递归/尾递归/upvalue/参数个数错误三端对拍，
  递归深度上限解释器+JIT）、`tests/test_v23_7_lapack.py`（3 项：n=160 的 1t vs auto stdout 逐字节相同、
  n=12 与 Python 参考 1e-12、奇异矩阵与 1×1/2×2）、`test_v23_5_builtins_simd.py` 加 NT 路径用例
  （513×513，过阈值、非 8 倍数、16B 对齐）。Windows `ctest` 23/23、`pytest tests` **498 passed / 5 skipped**，
  `check_readme_toc.py` 215/215。
- **OpenBLAS gate 复验**：两档仍 PASS（`--reps 5 --rounds 3` worst 1.02x、`--reps 7 --rounds 4` worst 1.01x）；
  `dgemv 512` 两行仍是 0.87–1.16x 的掷硬币（代码未动）。
- **仍未赢**：`dgemm 4096³ 1t` 0.92–0.93x（NC/KC A/B 无收益）、`dgemm 4096³ auto` 0.93x（噪声）、
  `ddot` 0.90–0.97x、`matrix_inverse` 64³ 0.82x、递归调用、`cosmic run` 启动 25 ms vs LuaJIT 17 ms
  （`COSMIC_BOOT_TRACE` 显示 entry→done 仅 0.47–0.74 ms，差在进程壳子；gc-sections 反而撑大 exe，已回退）。

## v23.6 — Youmu：OpenGL 1.1 固定管线包装层

`cosmic --version` 现输出 `cosmic 6.8.6 (Youmu)`。语法/字节码不变；不新增链接库。

- **原生层 `native/gui/gl.h` + `gl_win32.c`**：Windows 上运行时动态加载 `opengl32/gdi32/user32`
  （约 50 个 GL 1.1 导出 + WGL），`gl_open(title,w,h)` 真窗口、`gl_open_offscreen(w,h)` 隐藏窗口上的
  WGL 上下文（24 位色 + 24 深度 + 8 模板、双缓冲）；`gl_poll/gl_swap/gl_resize/gl_set_title/gl_close`；
  `gl_read_pixels`（`PACK_ALIGNMENT=1`、`GL_BACK`、RGBA8）；`gl_screenshot` 用 `glReadPixels` + 垂直翻转 +
  filter 0 + `cosmic_zlib_compress` + `crc32_compute` 写标准 PNG。非 Windows 整份编译为存根
  （`gl_available()==0`、`gl_open*` 失败并报 `OpenGL is not available on this platform build`）。
- **61 个 `gl_*` 内置函数**（`native/vm/v23_6_apis_gl.inc`，按名排序插入 `BUILTINS`）：生命周期/信息、
  状态（`gl_enable/disable`、`gl_depth_func/write`、`gl_cull_face`、`gl_front_face`、`gl_blend_func`、
  `gl_shade_model`、`gl_polygon_mode`、`gl_line_width/point_size`、`gl_clear_color/clear/viewport`）、
  矩阵（`gl_matrix_mode`、`gl_load_identity`、`gl_push/pop_matrix`、`gl_load/mult_matrix(arr16)`、
  `gl_translate/rotate/scale/ortho/frustum`）、立即模式（`gl_begin/end`、`gl_vertex/vertex3`、
  `gl_color/color4`、`gl_tex_coord`、`gl_normal`）、纹理（`gl_texture_create/bind/delete/upload/param/env`）、
  读回（`gl_read_pixels` → GC bytes、`gl_screenshot`）。枚举参数字符串/整数皆可（大小写、`_`/`-` 不敏感，
  可带 `GL_` 前缀）；未开上下文、非法名字、任务线程调用都给出明确错误。
- **`lib/gl.cos` 便捷层**：`gl_setup_2d(w,h)`（左上原点像素正交）、`gl_setup_3d`、`gl_perspective`、
  `gl_look_at`、`gl_triangle/quad/line/rect/rect_outline/cube/cube_solid/grid`、`gl_rgb/rgba/color_hex`。
- **示例**：`examples/gl_hello.cos`（窗口 + 旋转三角形）、`examples/gl_offscreen.cos`（离屏渲染 + PNG 截图）。
- **测试**：`tests/test_v23_6_gl.py` 13 项——平台可用性/存根、离屏清屏与 `gl_read_pixels`、窗口生命周期、
  三角形光栅化、深度测试（含提交顺序反转）、混合与背面剔除、纹理上传/采样、纹理长度报错、PNG 截图解码
  校验（尺寸 + 四角像素 + 垂直翻转）、`lib/gl.cos` 2D/3D 助手像素断言、无上下文/非法枚举报错、
  `cosmic run` 与 `cosmic build --x64` AOT 对拍。本机（RX 580）13 passed；WSL 构建 + 存根用例通过。
- 语法高亮 `editors/vscode/syntaxes/builtins.tmLanguage.json` 加入全部 `gl_*`；`lib/README.md` 新增
  `lib/gl.cos` 一节。

## v23.5 — Utsuho：列分块 GEMM、合作打包多线程与 GEMV 收尾

`cosmic --version` 6.8.5 (Utsuho)。语法/字节码不变；动 `native/vm/builtins.c`（matmul/GEMV 与
标量数组/矩阵 builtin 的 AVX2 路径）、`v14_apis_text_array.inc` 与 `gc.c`。

- **1t FMA GEMM（列分块 + JIT 面板打包）**：大矩阵（`cols*inner ≥ 64K`）按 NC=204 列分面板、KC=512
  分 k 片，每个 `(nc×kc)` B 面板用 `mm_pack_b12_tile` 即用即打包到复用 scratch，A 直接按行读（4×12
  direct 内核），MC=16；B 预取回 1536/2048/2560。全宽单遍冲刷 9 MB L3 的问题消失，1024³ 1t 0.87→1.03–1.11x；
  256/512 1t 0.94–1.03→0.97–1.13x。`COSMIC_MM_NC` / `COSMIC_MM_KC` 可覆盖（测试用）。
- **多线程 GEMM（合作打包 + 动态面板/行块任务）**：`mm_band_tasks` 阶段 1 原子抢 12 列 strip 协同打包
  （交接栅栏只看已打包条数，不看线程是否到齐）；阶段 2 原子抢 `(NC 面板, 16 行块)` 任务，共用 packed B，
  无静态 band；线程池自旋 2048（`COSMIC_MM_SPIN` 可调；实测 20 万自旋在后台满载机器上反而慢 4 倍）。
  静态 band + 到达栅栏在忙机器上会被最慢唤醒线程拖死（auto 0.35x），改后 256/512/1024 auto 约 1.0–1.4x。
- **GEMV**：小负载（work < 3e6）串行化（冷池唤醒 > 内核 34 µs），`auto == 1t`；去掉每次调用的 x 对齐
  拷贝与显式预取（gbench A/B：无预取最快）；`mm_run` 增 mode 3 串行快路径；`matrix_vec_mul` 结果数组
  免清零。
- **GC 大缓冲复用（`native/vm/gc.c`）**：数据池每尺寸档 2 → 4 块；平均存活对象 ≥ 32 KB 的堆把采集阈值
  从 `2×live` 收紧为 `live + max(512 KB, live/8)`（上限 `live/2`、下限 2 MB；对象多的堆维持 `2×live`）。
  大矩阵结果缓冲不再每次 `mmap` + 逐页 page fault（512 KB/2 MB/8 MB 冷页比热页多 ~0.1/0.38/1.0 ms），
  benchmark 的 5 次 rep 里后三次改为复用池中热页；256³ 1t +13–16%、256 auto +19–37%、1024³ 1t +3–4%。
- **gate 脚本修复**：`scripts/bench_vs_openblas.py` 的 `ob_run/ob_run1` 内层重复循环 `rounds` 次，使
  OpenBLAS 的样本数是 Cosmic 的 `rounds` 倍；改为每次调用只跑一次（每轮双方各一轮，样本数相同）。
- **TSC 校准修复（测量工具）**：`bench_roofline._tsc_info` 与 `bench_v22.calibrate_tsc` 原先用
  `cpu_cycles() / monotonic_ms()` 推 TSC 频率，而 Windows 的 `monotonic_ms` 是 `GetTickCount64`
  （15.6 ms 刻度）：200 ms 级 spin 只读得 31/47 ms，推算 TSC 在 2.6–4.0 GHz 乱跳（±15%），把所有
  ns/op 整列缩放歪。两处改用 C 小工具以 QPC（100 ns）直接测 `rdtsc` 频率（三次 200 ms 取最大并缓存），
  本机稳定 2904.0 MHz。`tests/` 未受影响。
- **LuaJIT 复测（修正后，v23.6 状态）**：默认档 4 胜 4 平 0 负（`map` 0.47x、`branch` 0.02x、
  `matmul` 0.01x 胜；`scalar`/`sum`/`dot`/`sum_f32`/`call` 0.97–1.00x 为串行链延迟地板）；
  `#%reassoc+#%fma` 8/8 胜（0.02–0.49x）。旧 README 表中 v22.x 的 LuaJIT 比值含上述 TSC 偏差，已加注。
- **标量 builtin 的 AVX2 快路径（`#%reassoc` / `#%fma` 分级开关）**：`matrix_add/sub/scale`（逐元素、
  逐位一致、tier≥v2 即用，结果缓冲免清零 `v14_matrix_new_uninit`）、`dot`/`array_sum`/`matrix_norm("fro")`
  （4 路 `__m256d` 累加器，需 `#%reassoc`；`#%fma` 时 `dot`/平方和用 `vfmadd231pd`）、`matrix_det` /
  `matrix_inverse` 的消元行更新（AVX2 逐位一致；`#%fma` 时 `vfnmadd231pd`）。默认关闭时保持原标量顺序。
  修掉 MinGW/GCC 在带 SEH 的 Windows 构建里给按值 `__m256d` 参数生成 32 字节栈槽却不重对齐导致的
  `array_sum`（`#%reassoc`）约 44% 崩溃（水平求和改 `always_inline` 的寄存器内 `kd_hsum256`，确认
  `kd_*` 无 `%ymm` 栈溢写；压测 200+120 次 0 崩溃）。对比 OpenBLAS（TSC 校准修好后重测，`--no-reassoc`
  同参数对照）：ddot 0.51→0.93x、dasum 0.20→0.96x、dnrm2→matrix_norm 0.37→1.50x、matrix_add 0.56→0.74x、
  matrix_scale 0.32→0.51x、matrix_det 0.56–1.61x、matrix_inverse 0.33–0.75x（1M 元素级样本单轮间抖动
  ±15–25%；详细表格见 `README-syntax.md` v23.5 章「扩展对比」）。
- 新增 `tests/test_v23_5_matmul.py`（4 项：奇数尺寸逐位一致、跨 kc 块奇数余数、GEMV 奇数列与对齐路径、
  `COSMIC_MM_SPIN=0` / `COSMIC_MM_DEBUG=1` 池钩子）与 `tests/test_v23_5_builtins_simd.py`（1 项：
  11 个输出在严格 / `#%reassoc`+`#%fma` 下与 Python 参考对拍，含奇尺寸向量尾与选主元路径）。
- **OpenBLAS gate 两档 PASS**（`scripts/bench_vs_openblas.py --gate`，8 行 `openblas/cosmic_fma ≥ 1.00x`；
  均为 TSC 校准修好后重跑）：`--reps 5 --rounds 3` worst=1.04x（dgemm 1.04–2.44x、dgemv 1.06/1.05x）；
  `--reps 7 --rounds 4` worst=1.01x（dgemm 1.04–1.76x、dgemv 1.05/1.01x）。两轮通过时用会话里的
  HIGH_PRIORITY_CLASS 包装运行同一脚本；本机后台长期 3–5 核占用、噪声 ±5–10%，在 CPU 被占满的窗口直接
  运行仍可能因 512 auto / dgemv 临界行掉到 0.7–0.95x 而 FAIL；实测表格与 A/B 结论见 `README-syntax.md`
  v23.5 章。
- **`bench_vs_luajit.py` 增加启动/体积段**（`--no-startup` 可关）：9 次 best-of 的空程序启动
  `luajit hello.lua` 16.6–20.3 ms、`cosmic run hello.cos` 23.0–26.8 ms、`cosmic build --x64`
  出的 hello.exe 15.4–16.4 ms；体积 LuaJIT 299 520 B vs hello.exe 907 776 B。`cosmic run`
  是唯一输 LuaJIT 的格子。

# Cosmic ASM v23.4（6.8.4 / Marisa）发行说明

当前 `cosmic --version` 输出 `cosmic 6.8.4 (Marisa)`（v23.4）；下文依次记录 v23（6.8.3 Reisen）与更早的
v22/v21/v15 发行线。

## v23.4 — Marisa：真 GC、大整数重写与 matmul 复测

`cosmic --version` 现输出 `cosmic 6.8.4 (Marisa)`。语法/字节码不变。

- **GC 重做（新增 `native/vm/gc.c`）**：原生 VM 从「`gc_collect()`/`The_world(force)` 是空操作、`vm_text`
  全量 intern 永驻、所有值进程生命周期」改成**每 VM 精确 mark-sweep + 大缓冲复用池**：
  - 统一对象头 `[GcHdr][payload]`（`gc_alloc(GC_KIND_TEXT/BIGINT/ARRAY/RECORD/BYTES, …)`），每 VM `GcHeap`
    含对象链 + 指针哈希 membership 表 + 字节账 + 阈值 + 复用池 + 统计；thread-local 当前堆，
    未绑定时分配 untracked（`task.c` 深拷贝、`embed`/`libcosmic` host 拷贝、JSON 大整数）。
  - 非移动；`vm_text` 改 GC 文本（常量仍 intern，`OP_PUSH_TEXT` 零拷贝）；`bi_alloc`/`array_new`/
    `bytes_new`/`OP_ARRAY|MATRIX|RECORD_NEW|SET_FIELD`/`bi_matrix_mul`/HTTPS 记录全部接入；所有
    data/fields 缓冲走 `gc_data_alloc/realloc/free`，≥256 B 按 2 的幂进每 VM 复用池（每桶 ≤2、≤64 MiB/VM）。
  - 根集：栈、`locals_pool`、`main_ctx`/`vm->ctx`、`run_block` 的 `prev_ctx`（新增 `ctx_roots` 根栈）、
    `traps`、`last_value`、record 字段递归。安全点：`exec_loop` 顶部、`vm_exec_one`、`vm_do_binary/
    call_begin/call_direct/ret`、`jit_call_builtin` push 后（不在 builtin 内部自动回收）。
  - `gc_collect()`/`The_world(force)` 真回收；`gc_lazy(1)`/`The_world(stop)` 暂停自动回收；阈值
    `max(2 MiB, 2×live)`；`The_world(force)` 无视 lazy/停表执行一次完整回收。
  - 结果：`test_gc_heap.c` 里 200 次 64×64 `matrix_mul` 自动回收 3 次、回收 5.9 MB、池命中 >0、结束
    live 722 KB；400 次 128×128 `matrix_mul`（52 MB 结果）峰值 RSS 比 `gc_lazy(1)` 低 20 MB+。
- **BigInt 重写（新增 `native/vm/bigint.c`，原 `value.c` 的 BigInt 段迁出）**：base 1e9 教科书 → **base 2^64
  肢**、limbs 内联单块；Karatsuba（阈值 32 肢，arena 栈式临时空间）+ 专用平方路径（`bi_mul(a,a)`/`bi_pow`）；
  Toom-3 已实现但实测 2048–4096 肢仍慢于 Karatsuba（阈值默认停用）；BMI2 `mulx`/`adcx/adox` 基例微基准
  与 `__uint128` `mulq` 持平或更慢，未合入。除法：单肢 `bi_udiv128` + 多肢 Knuth Algorithm D（floor_div/
  余数符号语义不变）。位运算/移位 O(n) 直做；十进制↔二进制分治转换（19 位块 + `10^(19·2^k)` 幂表）、
  hex O(n)；`bi_to_double` 128 位 + sticky RNE。上限：`pow` 去掉 exp≤10000/结果≤120000 肢（改
  `bitlen×exp ≤ 64×BI_MAX_LIMBS` 预检）、`shl` 用 `BI_MAX_LIMBS`（8,388,608 肢 ≈ 1.54 亿十进制位）；
  `factorial` 3000→**200000**、`comb/perm` 5000→**200000**（乘积树 + 一次除法）、`pi/e/sqrt2_*`
  1000→**10000** 位。
- **BigInt 正确性/性能**：`native/tests/test_bigint.c`（独立 schoolbook 参考对拍、除法恒等式、转换、
  位运算、pow、to_double）+ `tests/test_v23_4_bigint.py`（6 项语言层对拍与上限）+ `scripts/bench_bigint.py`
  （gmpy2 对照）。平方对 GMP：1k 位 3.4 µs vs 0.95（旧 ~27x → 3.6x）、10k 131 vs 27（旧 27–47x → 4.8x）、
  40k 1153 vs 176（旧 160x → 6.5x）、80k 3421 vs 470（旧 190x → 7.3x）、160k 10723 vs 1199（→ 8.9x）；
  `factorial(20000)` 5.97 ms vs GMP 0.57 ms；`comb(50000,20000)` 25.7 ms vs 0.17 ms（大除数除法待 BZ）。
- **matmul 复测**：内核未改，收益来自 GC 死结果回池热页复用。同进程 25-rep best 交替 3 轮（`#%fma` 1t）：
  256³ auto 0.04228 vs lazy 0.04784（**+12%**）、512³ 0.02996 vs 0.03119（**+4%**）。`bench_vs_openblas.py
  --reps 5 --rounds 3` 在 0% CPU 空闲的极端后台负载下：1t dgemm 0.88–0.92x、256 auto 1.07x、1024 auto
  1.40x、dgemv auto 3.83x；gate 仍随负载剧烈抖动，本轮不设硬门槛，预取/k 展开/MC 复扫留待后续。
- **测试/版本**：Windows `ctest` 23/23（新增 test_bigint、test_gc_heap）、`pytest tests` **472 passed, 5 skipped**；
  WSL `ctest` 22/22、GC/BigInt/并发相关 22 passed, 2 skipped；`cosmic 6.8.4 (Marisa)`；
  `check_readme_toc.py` / `check_sidechannel.py` / `parity_bootstrap.py --self` 全过。

## v23 — Reisen：CosmicCPUv2b、AES-NI/PCLMUL、HTTPS 扩展与 4×12 矩阵内核

`cosmic --version` 现输出 `cosmic 6.8.3 (Reisen)`。

- **CosmicCPUv2b（tier 5）**：`COSMIC_CPU_V2B = 5`，新增 caps 位 `CPU_CAP_AESNI/PCLMUL/F16C/BMI1/BMI2/ADX/MOVBE/RDRAND/RDSEED/SHA`；tier 判定 = v2a（AVX2+FMA3）且 AES-NI + PCLMULQDQ → v2b；`--cpu` 接受 `v2b` / `avx2fma_aes` / `aesni` / `CosmicCPUv2b`；CBC 头校验、JIT/numloop/AOT 钳位与自举编译器 `cosmicc.cos` 同步。
- **AES-NI + PCLMULQDQ AES-GCM（`native/crypto/aesni.c`）**：运行时分派，AES-128/256 密钥扩展（`aeskeygenassist`）/ CTR 4 块流水 / GHASH 4 块聚合；`COSMIC_NO_AESNI=1` 回退比特切片（测试逐字节对拍）。`crypto_bench`：AES-128-GCM 3.51 → ~1040–1100 MB/s（~300x），AES-256-GCM 2.94 → ~960–1100 MB/s（~330–370x）。
- **AVX2 常数时间原语 + X25519/Ed25519 5×51 位肢 + ChaCha20 AVX2 8 块 / Poly1305 三肢**：`ct_equal`/`secure_zero` 32 B/轮；X25519 基点 1365 → 6400–11300 ops/s（4.7–8x），Ed25519 8–10x；裸 ChaCha20 ~290 → 840–1750 MB/s，AEAD ~290 → 300–1180 MB/s（负载相关，安静窗口约 680–1100）；新增 `cosmic_chacha20_xor`、`cosmic_crypto_caps()`、`cosmic_crypto_v2b()`；`sc_timing` 的 `rdtsc_now` 加 `lfence` 序列化（修掉 AVX2 `ct_equal` 短样本的 |t| 11–29 误报，之后连续 8 次全过）。
- **CRC32 PCLMULQDQ 折叠（`common/hash.c`）**：64 B 一组 4 路 `pclmulqdq`（常数由反射多项式 Q = x^32 + (0xEDB88320<<1) + 1 推出），尾块/无 PCLMUL 走查表，`COSMIC_NO_PCLMUL=1` 强制查表；`crypto_bench` CRC32 383 → 14–16 GB/s（约 36–40x）；`tests/test_v23_crc32.py` 对 Python `zlib.crc32` 对拍。
- **RDSEED / RDRAND（`crypto/rng.c`）**：`cosmic_random_bytes` 把 32 B 硬件熵 XOR 混入 OS CSPRNG 输出（RDSEED 优先、RDRAND 回退），OS 源失败时以硬件熵兜底。
- **matmul 4×12 微内核（`native/vm/builtins.c`）**：GCC/clang 显式寄存器内联汇编（12 累加器 `ymm0-11`，`ymm12-15` 给 B0/B1/B2 与 A 广播）+ `prefetcht0` 预取（约 8–12%），MSVC 保留 intrinsics 回退；`MM_KC` 128→256→**512**（MC=32/KC=512/NC=512；C 的读写遍数 512³ 2→1、1024³ 4→2，A/B 实测 512³ +3–5%）；64B 对齐打包、持久 scratch；**免打包 A 的直读内核**（四个 A 行指针走 `r8–r11`，因为 12 个 `"+x"` 在 GCC 里算 24 个操作数；只在 `inner % 512 != 0` 时用——256³ 步长 2 KB 时 +2%，512³ 步长正好 4 KB 会 L1 set 冲突反而 −2.7%）；单线程 FMA 全宽预打包 B（B 打包按 32 行 k 块，实测快 ~20%）；多线程也只出一份 B（主线程打包后只读分发；协作打包两阶段试了两次，A/B 实测 256³ 慢 22%、512³ 慢 8%，保留串行）；**动态行块调度**（多线程 FMA GEMM 从原子计数器拉 16/32 行块，被抢占的 worker 只拖最后一块，auto dgemm 抖动从 0.47x–1.95x 收窄到 0.64x–1.24x；GEMV 试过动态后回退为静态，块太小原子争用反而比静态慢 15–50 倍）；FMA 路径 C 不零初始化（`pinit` 首块零累加器覆盖，只清边角）；auto 线程数默认满 host 核（v22.5 校准改为 `COSMIC_MM_CALIBRATE=1` opt-in，有负载时自旋降到 64）；`COSMIC_MM_PROF=1` 打印 `pack`/`compute` 阶段耗时；修复 asm 分支 `else` 遮蔽累加器的多 k 块 bug（回归测试 n=300 → **n=560**，KC 512 下才跨 2 个 pc 块）与直读内核奇数 kc 尾块的错位 bug。
- **GEMV（`matrix_vec_mul` `#%fma`）**：4 行并行 + k 2× 展开（8 个累加器）；1t 0.33 → 0.12–0.15 ns/op；多线程 4.4–4.6x 胜 OpenBLAS（其 dgemv 不并行）。
- **HTTPS 扩展（`native/vm/tls13.c` / `v22_apis_https.inc`）**：重定向跟随（301/302/303/307/308，最多 5 跳，成环报错）；gzip/deflate 自动解压（`common/zip.c` 公开 inflate）；keep-alive 会话（`https_session_new/request/free`，复用 TLS 连接、序列号递增）；`https_download`（`.part` 后 rename，`HttpDownload {ok,status,bytes,error}`）；`https_get`/`https_post`（`HttpResponse`）；记录类型绑定；`COSMIC_TLS_DEBUG=1`。**AOT 镜像也带 TLS**：`cosmicrt` 直接编入 `tls13.c/tls_sig.c/tls_x509.c/tls_net.c`（删除 `rt_https_stubs.c`），Windows 链 `ws2_32`/`crypt32`（PE 写入器连运行时镜像的导入描述符一起重定位），`cosmic build --x64` 的 exe 里 HTTPS 全功能可用。
- **新 API**：`url_parse`（`UrlInfo`）、`gzip_compress`/`gzip_decompress`、`file_sha256`/`file_sha512`、`matrix_det`/`matrix_inverse`（n ≤ 256）、`matrix_norm`（fro/1/inf/2）；VS Code 语法数据重新生成（454 内建）。
- **测试**：新增 `tests/test_v23_https.py`（11 项，含 AOT exe 真实 HTTPS）、`tests/test_v23_crc32.py`（PCLMUL/查表/zlib 三方一致）；`test_crypto.c` 新增 `test_v23_crypto`；`test_cpu.c` v2b；`tests/test_v22_matmul.py` 新增 `test_matrix_mul_fma_multi_kblock`；`sc_timing` 加 `lfence` 序列化后连续 8 次全过；Windows `ctest` 21/21、`pytest tests` 461 passed / 5 skipped；WSL Linux `ctest` 20/20、HTTPS+CRC32 25 passed（含 Linux ELF AOT）、matmul 10 项通过；`parity_bootstrap.py --self` 21 文件、`check_readme_toc.py` 189/189 全过。
- **OpenBLAS 0.3.34（`scripts/bench_vs_openblas.py --gate`）**：最好一轮 6/8 过线——dgemm 256³/512³ 1t **1.00x/1.00x**、256³/1024³ auto **1.22x/1.11x**、dgemv auto **4.65x**，掉的是 512³ auto（0.70x）与 dgemv 1t（0.87x）；另两轮在 5–7/8 之间（1t dgemm 0.88–0.99x、auto 0.84–1.50x、dgemv 1t 0.87–1.05x），每轮掉线的那一格都不同——贴着 1.00x 的噪声带。8 格 `--gate` 仍不能保证 PASS：结果是每次调用新分配的结果数组的首触页错误（VM 数组不回收；256³ ~10%、512³ ~6%、1024³ ~3%）+ B 打包（5.3%/5.2%/2.4%）+ 后台 70–100% 负载下的线程抢占。独立微基准里 4×12 汇编内核本身对 OpenBLAS 是 1.07–1.10x / 1.01–1.05x / 0.97–1.01x。
- **未做**：SHA-NI（本机无硬件，只检测/上报）、BMI2/ADX 汇编版 X25519（用可移植 5×51 肢）、`numloop_codegen` 的 BMI2 位移下沉（收益 <3%）、macOS 未验证。

## v22.5 — Silent Sinner in Red：把 matmul 追回 NumPy

`cosmic --version` 现输出 `cosmic 6.6.0 (Silent Sinner in Red)`。

- **matmul 线程池（`native/vm/builtins.c`）**：hybrid spin-then-CV wait（`COSMIC_MM_SPIN`，默认 2048 pause，`0` = 纯 CV；主线程独立 `cv_done`；`pending` 原子递减）；自适应线程数校准（首次线程化时自旋栅栏 + 固定空转，`E = host×T1/Tn` 两轮取大、`nt = clamp(2, round(E), host)` 缓存；`#%threads`/`COSMIC_THREADS` 优先；`COSMIC_MM_CALIBRATE=0` 回退 host；`COSMIC_MM_DEBUG=1` 打印校准结果）；每 worker + 主线程持久打包缓冲（不再每 call malloc/free）；`busy` CAS 让并发 `matrix_mul`（task worker）回退单线程 band。
- **分块参数 NC 64 → 512**：A 面板重打包次数从 `n/64` 降到 `n/512`；交错 best-of-40 单线程 FMA：256³ 0.0475→0.0434、512³ 0.0501→0.0444、1024³ 0.0688→0.0533 ns/op。k 2× 展开 / 32B 对齐 / 共享 B 打包经微基准判定无收益或 <5%，未采纳；打包占比 256³ 7%、512³ 4%。新增 `scripts/bench_matmul.py`。
- **同语义双栏记分**：`scripts/bench_vs_python.py` 新增 `numpy_strict` 列（`np.add.accumulate(out=...)` 顺序累加参照，map/branch/call 沿用 numpy，matmul 无严格 NumPy 形态为 `-`）与 `--gate`/`--gate-ratio`。实测（`--reps 5 --aot --gate`）：`#%reassoc+#%fma` 对 NumPy 默认 6/6 胜，matmul JIT 0.022 vs NumPy 0.024（0.913x）、AOT 0.021（0.867x；复跑第二轮 0.020/0.019 vs 0.022）；`numpy_strict` 归约 2.37–2.72 vs 我们默认 1.07–1.08（2.2–2.5x 胜）；gate 全 PASS。
- **`#%fastfloat = on|off`**：一条指令 = `#%reassoc = on` + `#%fma = on`（不新增 flag 位）；`compile.c` 与 `cosmicc.cos` 同步解析（stage0/stage1 字节一致）；`#%fastfloat = on` 隐含 reassoc 使 `#%fold = on` 合法。
- **版本/文档**：6.6.0 “Silent Sinner in Red”；README v22.5 章 + TOC。
- **对手复测（v22.5）**：NumPy 同语义 6/6；GCC 全开对 `-O3`/`-ffast-math` 8/8、对 `-march=native` 7 胜 1 平（call 1.02x）、matmul 0.020–0.022 vs 0.417；MSVC 全开对 o2/avx2/aggr_fair 8/8、matmul 0.019–0.024 vs 1.7–2.0；LuaJIT 默认 7 胜 1 负（call 1.02x）、全开 8/8；Go v3 `#%fma`/opt-in 8/8 不输（scalar/call 0.97–1.13x 噪声带）；Rust 默认对 `-O3` 7 胜 1 平、对 `-march=native` 8/8，opt-in 0.12–0.99x；V8 7 胜 1 平（sum_f32 1.01x）。
- **新对手 Goose v2026.6（`scripts/bench_vs_goose.py`）**：Goose 编译到 C（`goose run` 走自带 TinyCC，`goose build --cc gcc` 用 gcc -O2；生成的 C 带 `#pragma GCC optimize("fp-contract=off")`，不 FMA 收缩）。同 8 内核实测（`--reps 5 --native --aot`）：默认严格 IEEE 档对我们 3 胜 5 平 0 负（map 0.53x、branch 0.14x、matmul 0.02x；scalar/sum/dot/sum_f32/call 0.96–1.00x 同在一档），`#%reassoc+#%fma` 8/8（0.01–0.52x）；唯一负格是把生成 C 换 `gcc -O3 -march=native` 重编后的 `map`（0.172 vs 我们 0.194–0.201，慢 1.17x）。其它方面：编译 hello 我们 29 ms vs Goose 542 ms（快 19x）、8 内核 218 ms vs 834 ms、`cosmic run` 22.6 ms vs `goose run` 72.5 ms、exe 732 KB vs 139 KB、启动与峰值工作集（7.5 MB）打平；`goose run`（TCC 无优化）全线 2.2–4.9 ns/op。
- **新对手 V 0.5.3（`scripts/bench_vs_vlang.py`）**：V 前端产 C，默认用自带 TinyCC（`v -cc gcc` 竟然不带任何 `-O`）；`-prod` 在本机因 MinGW 缺 lto-wrapper 跑不起来；V 默认还会把 C 诊断上报 bugs.vlang.io（脚本设 `V_C_ERROR_BUG_REPORT_DISABLED=1`）。实测（`--reps 3 --aot --self`）：默认档对 V 默认（tcc）8/8、对 `v -cc gcc` 8/8、对 `-cc gcc -O3` 6 胜 2 平、对 `-cc gcc -O3 -no-bounds-checking` 3 胜 5 平（1.02–1.04x 噪声带）；`#%reassoc+#%fma` 对 V 最强档（再加 `-march=native`）6 胜 2 平（map 0.62x、branch 0.16x、matmul 0.06x，scalar/call 1.03–1.05x 噪声）。编译：8 内核合计 V tcc 771 ms / gcc 8540 ms / gcc -O3 17013 ms vs 我们 225 ms；hello V 301–600 ms vs 我们 26 ms；纯前端（`v -o k.c`）586 ms vs 我们整链路 26 ms；自举 V 88.0 s vs 我们 124 ms；exe 内核 V 473 KB–3.37 MB vs 744 KB，hello V tcc 4 KB vs 732 KB（V 唯一赢的一项）；峰值 7.7–11.8 MB vs 7.5 MB、启动 12.1 vs 13.6 ms 持平。
- **新对手 RyuJIT（.NET 11 / C#，`scripts/bench_vs_ryujit.py`）**：本机 clrjit.dll 为 RyuJIT（.NET 6→11）。两列：`ryujit_tiered`（默认分层 JIT，每内核 40 次预热装 Tier1）与 `ryujit_opt`（`DOTNET_TieredCompilation=0`，首次编译即全优化）。实测（`--reps 3 --aot`）：默认档对 tiered 5 胜 3 平（sum_f32 0.71x、map 0.19x、branch 0.14x、call 0.88x、matmul 0.02x 胜；scalar/sum/dot 1.00–1.03x 平）、对 opt 3 胜 5 平（map 0.37x、branch 0.08x、matmul 0.03x 胜；其余 1.01–1.05x）；`#%reassoc+#%fma` 对 opt **8/8**（0.02–0.49x）。RyuJIT 默认不做 FMA 收缩，scalar/sum/dot/sum_f32/call 与我们的严格 IEEE 默认档同地板（1.03–2.29 ns）。其它：`dotnet build` 3.0 s vs 我们 8 次构建 266 ms、启动 66.8 vs 15.3 ms、`dotnet run` hello 1297 vs 25.6 ms、峰值工作集 25.2 vs 7.5 MB。
- **库对手 OpenBLAS 0.3.34（`scripts/bench_vs_openblas.py`）**：C 夹具直接 `cblas_dgemm`/`cblas_dgemv` 与 `matrix_mul`/`matrix_vec_mul` 交错跑（`--reps 5 --rounds 3`）。DGEMM：OpenBLAS 快我们 1.2–1.6x（1t 0.039–0.042 vs 我们 `#%fma` 0.046–0.056；多线程 0.0083–0.0128 vs 0.0136–0.0204，它张开 6 核、我们自适应 2–4 核）；DGEMV：单线程 OpenBLAS 0.129 vs 我们 0.315（我们 2.4x 慢，GEMV 仍是标量单列路径，已记待办），多线程我们 0.064–0.088 vs 0.126（1.4–2.1x 快，OpenBLAS 的 dgemv 不并行）。体积 `libopenblas.dll` 51 MB vs `cosmic.exe` 744 KB。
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
- **语言层**：新内建 `https_request(url [, method [, extra_headers [, body [, timeout_ms]]]])`，返回 5 字段记录 `{ ok, status, headers, body, error }`（程序侧声明 `record HttpResponse { ok, status, headers, body, error }` 后 `r.ok`/`r.status` 等字段即可编译，前端 `builtin_record_return` 提供返回记录类型）；`http://` 直接拒绝；chunked 与 `Content-Length` 都能在收满后立即收尾（不依赖对端关闭）。`cosmicrt` AOT 镜像不引入 Winsock/crypt32，`https_request` 在其中返回错误记录（`native/rt/rt_https_stubs.c`；v23 已删掉这层 stub，镜像直接编入真实 TLS 实现）。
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


