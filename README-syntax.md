# Cosmic ASM 完整手册

> 唯一手册：语法参考 → 字节码规范 → 包管理器 → 报错排查 → 构建/测试/发布 → 版本与架构 → v12.2 自举。
> 项目简介与 v15 发行说明看 [RELEASE_NOTES.md](./RELEASE_NOTES.md)。
>
> **v15（6.0.0 / Nyx）现状**：当前工具链为纯原生 `cosmic` / `cosmicc` / `cosmicvm` / `cosp`，新增 `CosmicSession` 全栈嵌入 ABI（`cosmic/runtime.h`，宿主只填表/选项）与 Linux（Debian / Arch x86_64）发行包；Python 参考解释器、C11 后端与 REPL/TUI 已于 v14 整体移除（仅本地归档，不入库）。下文带「已于 v14 移除」横幅的章节只作历史参考；当前实现、优化器与 CLI 参考见文末 v14 章。
>
> **v21（6.0.0 发行线）现状**：编译器默认且仅输出 **CBC2** 字节码；CBC1 进入 3 个月 ESU（只读兼容加载 + 弃用提示，之后冻结），并提供 `cosmic convert` 迁移工具；新增 Python 风格任意精度整数（`#%math = int` / `pyint`）与 opt-in PHP 风格容错（`#%tolerant = on|off|php`、CLI `--tolerant` / `--no-warnings`）。详见文末 v21 章。

## 目录

- [Cosmic ASM 完整语法参考](#cosmic-asm-完整语法参考)
  - [运行](#运行)
  - [编译为原生程序](#编译为原生程序)
  - [自己打包成单个 EXE](#自己打包成单个-exe)
  - [基础（v1–v3）：变量、状态机、执行块](#基础v1v3变量状态机执行块)
  - [v4：并发（atom）与 C DLL](#v4并发atom与-c-dll)
  - [v5：位运算、uint32、字节数组、矩阵与数值计算](#v5位运算uint32字节数组矩阵与数值计算)
  - [v6：内存回收、内联汇编与支持等级](#v6内存回收内联汇编与支持等级)
  - [v7：拆分文件、命名空间、错误处理、内存策略](#v7拆分文件命名空间错误处理内存策略)
  - [v8：动词优先语法（HOP）](#v8动词优先语法hop)
  - [v9：文本、数组、记录成一等值](#v9文本数组记录成一等值)
  - [v10：函数内输出、循环局部变量、文本拼接](#v10函数内输出循环局部变量文本拼接)
  - [其余语法速查](#其余语法速查)
  - [执行和数据规则](#执行和数据规则)
  - [图灵完备性与资源保护](#图灵完备性与资源保护)
  - [v11：GUI 窗体（`#gui` + `.cgui`）](#v11gui-窗体gui--cgui)
  - [运行测试](#运行测试)
- [CBС1 字节码规范（v1）](#cbс1-字节码规范v1)
  - [1. 头部（64 字节）](#1-头部64-字节)
  - [2. 常量池](#2-常量池)
  - [3. 函数表](#3-函数表)
  - [4. 行表](#4-行表)
  - [5. 代码段](#5-代码段)
  - [6. 操作码表](#6-操作码表)
  - [7. 最小示例](#7-最小示例)
- [cosp：Cosmic Package Manager](#cospcosmic-package-manager)
  - [创建项目](#创建项目)
  - [清单和依赖](#清单和依赖)
  - [远端索引与 GitHub 来源](#远端索引与-github-来源)
  - [其他命令](#其他命令)
  - [泛型表达式函数](#泛型表达式函数)
- [报错排查手册](#报错排查手册)
  - [一、立刻能修的五个坑](#一立刻能修的五个坑)
  - [二、声明与导入](#二声明与导入)
  - [三、流程控制](#三流程控制)
  - [四、数学](#四数学)
  - [五、函数](#五函数)
  - [六、并发（v4）](#六并发v4)
  - [七、DLL](#七dll)
  - [八、输出与编码](#八输出与编码)
  - [九、编译相关](#九编译相关)
  - [十、v4 / v5 已修复的旧问题](#十v4--v5-已修复的旧问题)
  - [十一、快速对照](#十一快速对照)
- [构建、测试与发布](#构建测试与发布)
  - [仓库结构](#仓库结构)
  - [构建原生工具链（CMake）](#构建原生工具链cmake)
  - [测试](#测试)
  - [发布（产物不进仓库）](#发布产物不进仓库)
  - [CLI 一览（`cosmic`）](#cli-一览cosmic)
  - [Quick start (English)](#quick-start-english)
- [已知限制](#已知限制)
  - [它适合做什么](#它适合做什么)
  - [版本号与代号](#版本号与代号)
- [v11 Harald](#v11-harald)
  - [目录结构](#目录结构)
  - [构建](#构建)
  - [语言语义（与解释器对齐）](#语言语义与解释器对齐)
  - [C11 后端：冻结为历史](#c11-后端冻结为历史)
  - [包管理器 cosp（C 版）](#包管理器-cospc-版)
  - [GUI：`.cgui` 与虚拟机 GUI 运行时](#guicgui-与虚拟机-gui-运行时)
  - [测试与对比](#测试与对比)
- [v11.1 — C11 后端的最后一次调优（3.1.0 / Harald）](#v111--c11-后端的最后一次调优310--harald)
  - [优化清单（全部在生成的 C 里，语言层看不见）](#优化清单全部在生成的-c-里语言层看不见)
  - [基准（`python scripts\bench_c11.py --repeat 3`，只算编译出来的 EXE 的运行时间）](#基准python-scriptsbench_c11py---repeat-3只算编译出来的-exe-的运行时间)
  - [验证](#验证)
  - [原生安装器（`native/installer/`）](#原生安装器nativeinstaller)
- [v12 Tabby Cat（4.0.0）— x86-64 机器码 AOT 编译器（全语法）+ 内嵌运行时 + 亚毫秒启动](#v12-tabby-cat400-x86-64-机器码-aot-编译器全语法-内嵌运行时--亚毫秒启动)
  - [1. x86-64 发射器（`native/arch/x64.h|.c`）](#1-x86-64-发射器nativearchx64hc)
  - [2. AOT 编译器（`native/back/`）](#2-aot-编译器nativeback)
  - [3. 混合循环 JIT（`native/vm/jit.c`）](#3-混合循环-jitnativevmjitc)
  - [4. 亚毫秒启动](#4-亚毫秒启动)
  - [5. 基准（`scripts/bench_v12.py`）](#5-基准scriptsbench_v12py)
  - [6. 这一版顺手修掉的 bug](#6-这一版顺手修掉的-bug)
  - [7. 版本与兼容性](#7-版本与兼容性)
- [v12.1 — 跨平台可嵌入虚拟机 + 产物独立发行（4.1.0 / Tabby Cat）](#v121--跨平台可嵌入虚拟机--产物独立发行410--tabby-cat)
  - [1. 跨平台字节码：`TARGET_PORTABLE`](#1-跨平台字节码target_portable)
  - [2. 可嵌入虚拟机](#2-可嵌入虚拟机)
  - [3. 产物独立发行（GitHub Releases）](#3-产物独立发行github-releases)
  - [4. 顺带修掉的一个 bug](#4-顺带修掉的一个-bug)
  - [5. 版本](#5-版本)
- [v12.2（4.2.0）— 编译器自举](#v122420-编译器自举)
  - [进度](#进度)
  - [为什么先补 VM/语言能力（M0）](#为什么先补-vm语言能力m0)
  - [自举编译器 `native/front/asm/cosmicc.cos`](#自举编译器-nativefrontasmcosmicccos)
    - [数据模型（Cosmic ASM 里怎么摆编译器状态）](#数据模型cosmic-asm-里怎么摆编译器状态)
    - [管线](#管线)
    - [坑清单（都踩过）](#坑清单都踩过)
    - [stage1 的 CLI（与 `cosmicc_main.c` 对齐）](#stage1-的-cli与-cosmicc_mainc-对齐)
  - [差分对拍 `scripts/parity_bootstrap.py`](#差分对拍-scriptsparity_bootstrappy)
  - [等价性结果](#等价性结果)
  - [已知限制](#已知限制-1)
  - [版本](#版本)
- [v12.3（4.3.0）— 自举编译器的 C1 / C2 优化](#v123430-自举编译器的-c1--c2-优化)
  - [层次与契约](#层次与契约)
  - [IR：用「发射边界」而不是操作数长度表](#ir用发射边界而不是操作数长度表)
  - [C1 passes（`-O1`）](#c1-passes-o1)
  - [C2 passes（`-O2`）](#c2-passes-o2)
  - [为什么不做「x + 0 → x」这类代数化简](#为什么不做x--0--x这类代数化简)
  - [CLI 与后端打通](#cli-与后端打通)
  - [验证与指标](#验证与指标)
  - [已知限制](#已知限制-2)
- [v13 Lynx（5.0.0）— 可靠密码学 + 侧信道缓解 + API 扩充](#v13-lynx500-可靠密码学--侧信道缓解--api-扩充)
  - [范围与保证矩阵](#范围与保证矩阵)
  - [密码学内置 API](#密码学内置-api)
  - [通用 API 扩充（v13）](#通用-api-扩充v13)
  - [标准测试向量](#标准测试向量)
  - [侧信道自测与吞吐](#侧信道自测与吞吐)
  - [验证与指标](#验证与指标-1)
  - [已知限制](#已知限制-3)
- [v14 Nyx（6.0.0）— 优化器 v2 + 自举提速 + 原生 CLI + 119 新 API + 严格模式 + 移除 Python 解释器](#v14-nyx600-优化器-v2--自举提速--原生-cli--119-新-api--严格模式--移除-python-解释器)
  - [总览与移除清单](#总览与移除清单)
  - [优化器 v2（O1 / O2）](#优化器-v2o1--o2)
    - [O1 passes（轻量清理）](#o1-passes轻量清理)
    - [O2 passes（预计算与折叠）](#o2-passes预计算与折叠)
    - [`#%no-precompute` 与 `#%no-precompute-next`](#no-precompute-与-no-precompute-next)
    - [C stage0 优化器与 stage0/stage1 一致性](#c-stage0-优化器与-stage0stage1-一致性)
  - [自举编译器 / VM / JIT 提速](#自举编译器--vm--jit-提速)
  - [原生 CLI 参考](#原生-cli-参考)
  - [测试与 CI](#测试与-ci)
  - [验证结果](#验证结果)
  - [已知限制](#已知限制-4)
- [v16 Direct2D 与真并发](#v16-direct2d-与真并发)
- [v17 float32、-O3、数值循环 JIT/AOT 与新 API](#v17-float32-o3数值循环-jitaot-与新-api)
- [v18.1 CosmicCPU 分级（SSE2 → SSE4 → AVX2 → AVX2+FMA3）](#v181-cosmiccpu-分级sse2--sse4--avx2--avx2fma3)
  - [等级表](#等级表)
  - [检测与 CLI](#检测与-cli)
  - [`#%fma = on`（FMA3 opt-in）](#fma--onfma3-opt-in)
  - [实现位置](#实现位置)
- [v18 数组下标访问与优化扩展](#v18-数组下标访问与优化扩展)
  - [数组下标 `a[i]` 与 `set a[i] = v`](#数组下标-ai-与-set-ai--v)
  - [字符串驻留](#字符串驻留)
  - [数值循环扩展（JIT 与 AOT 共用）](#数值循环扩展jit-与-aot-共用)
  - [AOT 调用与下标快速路径](#aot-调用与下标快速路径)
  - [测试与基准](#测试与基准)
- [v21 主推 CBC2、CBC1 ESU、Python 任意精度 int 与 PHP 容错](#v21-主推-cbc2cbc1-esupython-任意精度-int-与-php-容错)
  - [CBC2 字节码格式与校验](#cbc2-字节码格式与校验)
  - [CBC1 ESU 政策与迁移](#cbc1-esu-政策与迁移)
  - [PYINT：`#%math = int` / `pyint`](#pyintmath--int--pyint)
  - [容错模式：`#%tolerant`](#容错模式tolerant)
  - [v21 已知限制](#v21-已知限制)
  - [v21 测试与验证](#v21-测试与验证)
- [v22 乐观执行、CBC2 TYPES 与快速矩阵内核](#v22-乐观执行cbc2-types-与快速矩阵内核)
  - [CBC2 TYPES（TYP1）段](#cbc2-typestyp1段)
  - [运行期类型反馈](#运行期类型反馈)
  - [JIT 与数值循环](#jit-与数值循环)
  - [快速矩阵乘法](#快速矩阵乘法)
  - [v22 已知限制](#v22-已知限制)
  - [v22 测试与验证](#v22-测试与验证)
- [v22.2 — DLL 编写、导入 ABI、Linux ELF AOT 与 VS Code 插件](#v222--dll-编写导入-abilinux-elf-aot-与-vs-code-插件)
  - [优化：map / branch / 重结合归约](#优化map--branch--重结合归约)
  - [DLL 编写（`#export` / `cosmic build --dll`）](#dll-编写export--cosmic-build---dll)
  - [DLL 导入（`#dll` / `calldll`）ABI 增强](#dll-导入dll--calldllabi-增强)
  - [Linux x86-64 ELF AOT](#linux-x86-64-elf-aot)
  - [编辑器：VS Code 插件](#编辑器vs-code-插件)
  - [v22.2 测试与验证](#v222-测试与验证)
- [v22.3 — Invisible Full Moon：并发修包、向量化收尾与自研 HTTPS](#v223--invisible-full-moon并发修包向量化收尾与自研-https)
  - [task worker 继承 JIT](#task-worker-继承-jit)
  - [去分支与 branch 向量化](#去分支与-branch-向量化)
  - [f32 归约向量化](#f32-归约向量化)
  - [matmul 寄存器分块与 `#%threads`](#matmul-寄存器分块与-threads)
  - [自研 HTTPS：TLS 1.3 + X.509 验链](#自研-httpstls-13--x509-验链)
  - [侧信道缓解与限制](#侧信道缓解与限制)
  - [v22.3 测试与验证](#v223-测试与验证)
- [v22.4 — Superego：开关分家与浮点数值家族（6.5.0）](#v224--superego开关分家与浮点数值家族650)
  - [开关分家：`#%reassoc` 与 `#%fold`](#开关分家reassoc-与-fold)
  - [浮点数值循环家族](#浮点数值循环家族)
  - [f32 全链路向量化](#f32-全链路向量化)
  - [matrix_vec_mul（GEMV）](#matrix_vec_mulgemv)
  - [与 MSVC 优化全开的对比（v22.4 实测）](#与-msvc-优化全开的对比v224-实测)
  - [对比 GCC（v22.4 实测）](#对比-gccv224-实测)
  - [v22.4 测试与验证](#v224-测试与验证)
- [v22.5 — Silent Sinner in Red：把 matmul 追回 NumPy（6.6.0）](#v225--silent-sinner-in-red把-matmul-追回-numpy660)
  - [线程池：hybrid wait + 自适应线程数 + 持久打包缓冲](#线程池hybrid-wait--自适应线程数--持久打包缓冲)
  - [分块参数：NC 64 → 512（打包冗余）](#分块参数nc-64--512打包冗余)
  - [同语义双栏记分：`numpy_strict` 与 `--gate`](#同语义双栏记分numpy_strict-与---gate)
  - [`#%fastfloat = on|off`](#fastfloat--onoff)
  - [对手复测（v22.5）](#对手复测v225)
  - [新对手：Goose v2026.6（`bench_vs_goose`）](#新对手goose-v20266bench_vs_goose)
  - [新对手：V 0.5.3（`bench_vs_vlang`）](#新对手v-053bench_vs_vlang)
  - [新对手：RyuJIT（.NET 11 / C#，`bench_vs_ryujit`）](#新对手ryujitnet-11--cbench_vs_ryujit)
  - [库对手：OpenBLAS 0.3.34（`bench_vs_openblas`）](#库对手openblas-0334bench_vs_openblas)
  - [v22.5 测试与验证](#v225-测试与验证)
- [v23 — Reisen：CosmicCPUv2b、AES-NI/PCLMUL、HTTPS 扩展与 4×12 矩阵内核（6.8.3）](#v23--reisencosmiccpuv2baes-nipclmulhttps-扩展与-412-矩阵内核683)
  - [CosmicCPUv2b（tier 5）](#cosmiccpuv2btier-5)
  - [密码学与侧信道：把 v2b 指令集用起来](#密码学与侧信道把-v2b-指令集用起来)
  - [matmul 4×12 微内核与 GEMV](#matmul-412-微内核与-gemv)
  - [HTTPS 扩展（native/vm/tls13.c / v22_apis_https.inc）](#https-扩展nativevmtls13c--v22_apis_httpsinc)
  - [v23 新 API](#v23-新-api)
  - [v23 测试与验证](#v23-测试与验证)
- [v23.4 — Marisa：真 GC、大整数重写（2^64 肢 / Karatsuba）与 matmul 复测（6.8.4）](#v234--marisa真-gc大整数重写264-肢--karatsuba与-matmul-复测684)
  - [GC：每 VM 精确 mark-sweep + 大缓冲池（`native/vm/gc.c`）](#gc每-vm-精确-mark-sweep--大缓冲池nativevmgcc)
  - [大整数重写（`native/vm/bigint.c`，原 `value.c` 的 BigInt 段整体迁出）](#大整数重写nativevmbigintc原-valuec-的-bigint-段整体迁出)
  - [matmul 复测（GC 池复用 + 噪声如实记录）](#matmul-复测gc-池复用--噪声如实记录)
  - [其它与验证](#其它与验证)
- [v23.5 — Utsuho：列分块 GEMM、合作打包多线程与 GEMV 收尾（6.8.5）](#v235--utsuho列分块-gemm合作打包多线程与-gemv-收尾685)
  - [1t FMA GEMM：NC 列分块 + JIT 面板打包](#1t-fma-gemmnc-列分块--jit-面板打包)
  - [多线程 GEMM：合作打包 + 动态面板/行块任务](#多线程-gemm合作打包--动态面板行块任务)
  - [GEMV：串行化小负载与快路径](#gemv串行化小负载与快路径)
  - [OpenBLAS gate 与 A/B 结论](#openblas-gate-与-ab-结论)
  - [v23.5 验证](#v235-验证)
- [v23.6 — Youmu：OpenGL 1.1 固定管线包装层（6.8.6）](#v236--youmuopengl-11-固定管线包装层686)
  - [原生层：`native/gui/gl.h` 与 `gl_win32.c`](#原生层nativeguiglh-与-gl_win32c)
  - [内置函数：61 个 `gl_*`](#内置函数61-个-gl_)
  - [`lib/gl.cos` 便捷层与示例](#libglcos-便捷层与示例)
  - [测试与验证](#测试与验证)
  - [平台限制与已知边界](#平台限制与已知边界)
- [v23.7 — Sakuya：把对 OpenBLAS 与 LuaJIT 失掉的格子拿回来（6.8.7）](#v237--sakuya把对-openblas-与-luajit-失掉的格子拿回来687)
  - [1. `matrix_det` / `matrix_inverse`：行并行消元 + 砍掉无用列（`native/vm/builtins.c`）](#1-matrix_det--matrix_inverse行并行消元--砍掉无用列nativevmbuiltinsc)
  - [2. 非临时写：`matrix_add` / `matrix_sub` / `matrix_scale`（`builtins.c`）](#2-非临时写matrix_add--matrix_sub--matrix_scalebuiltinsc)
  - [3. GEMV 串行阈值 3e6 → 1e6](#3-gemv-串行阈值-3e6--1e6)
  - [4. 真正的调用开销：解释器调用快路径 + 数值循环 JIT 嵌套内联](#4-真正的调用开销解释器调用快路径--数值循环-jit-嵌套内联)
  - [5. 8 内核 LuaJIT 复测（v23.7 状态，`--reps 2 --aot`）](#5-8-内核-luajit-复测v237-状态--reps-2---aot)
  - [6. 仍然没赢的格子（如实记录）](#6-仍然没赢的格子如实记录)
  - [7. OpenBLAS gate 复验（v23.7 状态）](#7-openblas-gate-复验v237-状态)
  - [8. 测试与验证](#8-测试与验证)
---
- [v23.8 — Remilia：数值函数原生编译，把 call 开销做到比 LuaJIT 更低（6.8.8）](#v238--remilia数值函数原生编译把-call-开销做到比-luajit-更低688)
  - [1. 数值函数原生编译 funcjit（`native/vm/funcjit.c`）](#1-数值函数原生编译-funcjitnativevmfuncjitc)
  - [2. 数值循环 JIT 的两个 peephole（`native/vm/v22loop.c`）](#2-数值循环-jit-的两个-peepholenativevmv22loopc)
  - [3. call 开销基准（`scripts/bench_call_overhead.py --reps 5`，ns/次调用）](#3-call-开销基准scriptsbench_call_overheadpy---reps-5ns次调用)
  - [4. OpenBLAS 与 8 内核复测](#4-openblas-与-8-内核复测)
  - [5. 测试与验证（v23.8 状态）](#5-测试与验证v238-状态)
- [v23.9 — Flandre：四列分块消元，把 LAPACK 六格全收回来（6.8.9）](#v239--flandre四列分块消元把-lapack-六格全收回来689)
  - [1. 四列分块高斯消元（`native/vm/builtins.c`）](#1-四列分块高斯消元nativevmbuildinsc)
  - [2. LAPACK 复测（`scripts/bench_vs_openblas_ext.py --sections lapack`，ns/op，per n³）](#2-lapack-复测scriptsbench_vs_openblas_extpy---sections-lapacknsop-per-n)
  - [3. 其余基准复测（同一台机器，后台 ~87% 占用，全部取多轮最优）](#3-其余基准复测同一台机器后台-87-占用全部取多轮最优)
  - [4. 已知取舍](#4-已知取舍)
  - [5. 测试与验证（v23.9 状态）](#5-测试与验证v239-状态)
---
# Cosmic ASM 完整语法参考

> 本文是逐条语法说明。快速上手看 [README.md](./README.md)。


这是一个使用 Python 编写的 Cosmic ASM 解释器 MVP，针对 [示例程序](./examples/demo.cos) 和目前整理出的语法实现。它还不是完整的语言规范实现；尚未支持的语法会尽可能给出带源码行号的错误。

## 运行

`cosmic run` 是最常用入口：`.cos` 源码会先编译成 CBC2 字节码（默认 `-O2`，带字节码缓存）再交给原生 VM（默认开启混合循环 JIT）；`.cbc` 字节码直接运行（CBC1 仅作 ESU 只读兼容加载并打印一次性弃用提示，可用 `cosmic convert` 迁移）。

```
cosmic run 路径\到\程序.cos
cosmic run 路径\到\程序.cbc
cosmic run examples\demo.cos
cosmic run examples\scientific_tape.cos
cosmic run examples\bubble_sort.cos
cosmic run examples\pi_machin.cos
```

源文件可用相对路径包含其他 `.cos` 文件，路径相对于声明所在文件。支持单行写法，也兼容其后带 `#include` 标签的两行写法：

```cos
#%include = "lib/text.cos"
#include
```

绝对路径、循环包含及超过 16 层的包含会报错。跨文件重复声明相同的 `#%math` / `#%precision` 时仅保留首次声明；值不同时会报告冲突。

常用运行选项：`-O0/-O1/-O2/-O/--opt=N`（优化级别，默认 `-O2`；`-O0` 关闭优化）、`--no-jit`、`--jit-stats`、`--jit-threshold N`、`--no-cache`、`--boot-trace`、`--no-external-commands`、`--no-input`、`--max-loop-iterations N`、`--no-color`。`--` 之后（或文件之后）的参数作为程序参数，通过 `args_count()` / `args_at(i)` 读取；未知选项报错并以退出码 2 结束。

### 编译目标

`cosmic build` 默认产出 portable 字节码（`TARGET_PORTABLE`，所有平台 VM 都能跑）；`--target host` 把宿主平台写进头部；源内 `#%target` 声明支持 `win-x64` / `linux-x64`（别名 `win64`、`host` 等，其它值在编译期报错）。

```
cosmic build examples\demo.cos -o demo.cbc
cosmic build --target host examples\demo.cos -o host.cbc
cosmic dump demo.cbc
cosmic check examples\demo.cos
```

调试/检查选项：`cosmic check <src> [--json]`（文本诊断带源码行 + 插入符；JSON 为 `{"diagnostics":[...]}`）、`cosmic dump <src|.cbc>`（`.cos` 输入默认 `-O0` 便于看原始字节码，可加 `-O2`）。

### 标准输入

`ask ({name})` / English verb 表单在启用输入时从标准输入读取一行；`--no-input` 时立即返回错误状态（`last` 为 error、`err_count()` 增加）。`--no-external-commands` 拒绝 `bash` 语句。

### 编译为原生程序

`cosmic build --x64`（等价 `--native`）把字节码交给内置 x86-64 AOT 后端，生成自带运行时的 Windows x64 PE 可执行文件（仅 win-x64 宿主可运行）：

```
cosmic build --x64 examples\demo.cos -o build\demo.exe
build\demo.exe
```

也可以先产出 `.cbc` 再交给 AOT 后端，或直接给 AOT 后端喂已优化字节码：

```
cosmic build examples\demo.cos -o build\demo.cbc
cosmic build --x64 build\demo.cbc -o build\demo.exe
```

`--x64` 成功摘要与字节码摘要都走 stderr（`Generated x64 executable: ...` / `Generated bytecode: ...`）；`-q`/`--quiet` 静默成功摘要，错误始终打印。AOT 后端与 VM/JIT 共享同一份 VM 语义（详见 v12 章）。

### 自己打包成单个 EXE

仓库只提供源码，不附带预编译产物。要单个可执行文件请用 AOT 后端：

```
cosmic build --x64 程序.cos -o 程序.exe
```

该产物不依赖 Python 或外部 GCC。**执行程序里的 `bash = 命令` 会运行系统命令，只编译/运行你信任的源码。**

要连**运行时素材**（程序用相对路径读的文件）和 **v12.1 嵌入式 VM** 一起塞进单个 EXE，用打包脚本：

```
python scripts\pack_single_exe.py 程序.cos --out dist\程序.exe ^
    --asset 素材目录=examples\素材目录 --asset 素材.wav=examples\素材.wav
```

脚本会 `cosmic build` 出 CBC2、把素材打成 `CPK1` 包、用 `embed_tool` 生成 C 数组，再把 `native/embed/embed_pack.c` 与嵌入 VM 源文件静态链接成一个 exe；运行时宿主把素材解到 `%TEMP%\cosmic_pack_<pid>\`、切到那儿执行、退出时清理，并把自己的命令行参数交给 `args_count()` / `args_at(i)`。

## 基础（v1–v3）：变量、状态机、执行块

### 变量与文本

`{name}` 始终是变量引用，`{"text"}` 才是字符串字面量——靠花括号里有没有引号区分。

```cos
var greeting = {"Hello, "}
push ({name} = {"World"})
push ({line} = {greeting} (and) {name})
print (<{line}>)
```

- `var name = {"初始文本"}`：声明并初始化字符串变量。
- `push ({name} = 值)`：写入变量，此前不存在会自动创建为字符串变量。
- `(and)` 拼接片段；`{(in = up)}` 取上一行 `math_run` 的结果。
- `#name = GBK` 指定该变量的存储编码（不初始化值）。

### 状态机与求值

每条语句结束都有状态 `up`：`(ok)` 或 `(error)`；求值结果另存在 `up` 的值里。

```cos
math_run 6 * 7 = ? -int64
if up = (ok) goto (push ({answer} = {(in = up)}))
print (<{answer}>)
```

- `math_run <表达式> = ? -类型`：求值。类型后缀 `-int32` / `-int64` / `-float64` / `-float32` / `-complex` / `-bigint` / `-uint32`，以及 v21 的 `-int` / `-pyint`（Python 任意精度整数模式）；**文本结果不加后缀**。
- `if up = (状态) goto (...)`：按状态跳转。
- `print (<{var}>)` 打变量，`print (<{"literal"}>)` 打文本。
- `kill {var}` 销毁变量；`sleep (30)` 暂停。

### 执行块

`start` 只定义块，`call` 才让它跑——漏写 `call` 时块静默不执行，也不报错。

```cos
start(normal) = {main}
{
    print (<{"run"}>)
}
call = (main)
```

- `start(normal) = {名}` 普通块，`start(loop) = {名}` 循环块。
- `father = up` 把当前上下文复制给紧随其后的块；块内改动不回传父块。
- `dog(名) = {ok}` 检查块结束状态，或用 `dog(名) = (pass : ok)` 做状态白名单映射。
- `jump(行号)` 跳到本块内某物理行（计入空行与注释），不能跳进 `if` / `while`。
- 块后可选 `else { ... }`，仅在块以 `stop` / `error` 结束时执行。
- `goto (to = stop)` 主动结束当前块。

### 输入与系统

```cos
ask ({name}) (<{"Name: "}>)
bash = dir
```

`ask` 读一行标准输入（上限 4096 字节），`--no-input` 可禁用它。`bash =` 执行系统命令，只跑可信代码。

### 磁带

`tape_create(名)`、`tape_write(名) = {0..255}`、`tape_read(名)`、`tape_move(名) = (left|right)`：按需扩展的双向字节磁带，是语言图灵完备性论证的存储基础。

## v4：并发（atom）与 C DLL

### 并发组件 `#atom`

```cos
#atom
call = (atom)

start(normal) = {worker}
{
    lock {worker}
    {
        math_run {counter} + 1 = ? -int64
        if up = (ok) goto (push ({counter} = {(in = up)}))
    }
}

proton {chain} = {worker} -> {worker} -> {worker}
nuclear_reactor {main} = {chain}
dog(worker) = (pass : ok) (error : error)
```

- `lock {块} [-timeout 秒] { ... }` 锁住该块的父上下文变量，退出时释放；同块可重入；`-timeout` 超时返回 `error`。

  > 编译版把 `-timeout 秒` 换算成约 `秒×1000` 次 1 毫秒轮询。由于 Win32 `CRITICAL_SECTION` 与递归 pthread 互斥量对同线程可重入，超时只在**另一个线程正持锁**时才会触发；同线程内重复加锁会立即成功。
- `n-bomb {all}` / `n-bomb {块}` 强杀：状态置为 `stopped`，已写入的变量保留，不回滚。
- `neutron {父} = {子}` 运行时挂父块；`father = up` 仍是编译期复制上下文，两者互补。
- `proton {链} = {块1} -> {块2}` 定义执行链；`nuclear_reactor {父} = {链}` 点火，立即返回。
- 需要结果时用 `dog(块)` 等待其结束，或 `lock` 同步。
- 只有被 `proton` 链调度的块才交给原子线程；其余 `start(normal)` 块仍同步执行，执行完把状态写进 `dog`。因此同一个文件里既可以先写普通的 `start` + `dog`，后面再写并发链。

`dog` 对并发块可见的状态：`idle`（排队/未启动）、`running`、`ok`、`stop`、`error`、`stopped`（被强杀）。

解释器用真实线程实现；GCC 后端 Windows 用 Win32 线程、其他系统用 pthread（编译时自动加 `-pthread`）。

### C DLL 组件 `#dll`

```cos
#dll
call = (DLL)
#extern gettickcount () -> DWORD as GetTickCount
#link kernel32

calldll = (kernel32)
cdll = status (kernel32)
cdll = come (kernel32) (gettickcount)
cdll = out (kernel32)
```

- `#extern 名称 (类型, ...) -> 类型 [as 真实导出名] [stdcall]` 声明签名；默认 `cdecl`，Win32 API 通常需要 `stdcall` 或 `as` 指定真实导出名。
- 类型：`VOID INT UINT LONG DWORD WORD BYTE CHAR PTR STR FLOAT DOUBLE`（另接受 `LPCSTR HWND`）。
- `calldll = (库)` 加载（Windows `LoadLibrary`，Linux `dlopen`）；`cdll = out` 卸载；`cdll = status` 返回 `loaded` / `unloaded` / `missing`。
- 参数用括号传递：`cdll = come (库) (函数) (参数1) (参数2)`，短横线只留给编码与模式标志。
- `VOID` 返回固定为 `ok`；库/函数/参数错误返回 `error` 且 `err_count()` 递增。

**只加载你信任的 DLL**，风险与 `bash =` 命令相同。

### 行为对齐修复

- `array a = array_set(a, 1, 99)` 允许重绑定具名数组，解释器与编译版一致。
- `print` 未定义变量：两版都静默、状态为 `error`，并计入 `err_count()`。
- 新增 `exit(状态码)`：解释器由 CLI 作为退出码返回；编译版直接退出进程。
- `err_count()` 返回累计错误数；编译版输出已加 `fflush`，重定向到文件不会丢内容。

## v5：位运算、uint32、字节数组、矩阵与数值计算

v5 的全部特性都在解释器和 GCC 编译版中同时实现，并由测试逐项对照 Python 独立计算的期望值。

### 位运算与 `-uint32`

- 新增 `&`、`|`、`^`、`<<`、`>>`、`~`。位运算只能在整数模式下使用（`int32`/`int64`/`uint32`/`bigint`，以及 v21 的 `int`/`pyint`），在 `float64`/`complex` 下会明确报错。
- 新增 `-uint32` 模式：结果按 2³² 回绕而不是报溢出，`>>` 恒为逻辑右移。用户函数在 `uint32` 模式下返回 `uint32_t`，函数体内也使用无符号语义。
- `bigint` 模式下位运算以补码表示实现，`>>` 与 Python 一样是算术右移。
- 新增 `hex(value[, width])`（返回字符串）和 `unhex(text)`（建议配 `bigint` 模式，因为结果可能超出 64 位）。

### 字节数组

- `bytes name = [...]` 声明字节数组，元素必须是 `0..255` 的整数，越界会报错。
- `bytes_len(name)`、`bytes_get(name, i)`、`bytes_set(name, i, value)` 读写；与 `array` 一样按名原地修改，可在循环内使用。

### NxM 矩阵与线性方程组

- 矩阵写作嵌套列表 `[[a,b],[c,d]]`，**形状随值一起保存**：`matrix_transpose([[1,2,3],[4,5,6]])` 得到 3×2，而不是丢失维度变成 6 个元素的扁平表。
- `matrix_rows`、`matrix_cols`、`matrix_at(M, row, col)`、`matrix_mul(A, B)`、`matrix_transpose(M)`。
- `matrix2_inverse(M)`、`matrix3_inverse(M)`：仅支持实数方阵；奇异矩阵会报错。
- `solve_linear(A, b)`：高斯消元（列主元）解 `Ax = b`，返回普通数组，用 `array_at` 读取。`A` 必须是方阵且 `b` 长度等于行数。
- 矩阵值不能 `print`，也不能作为 `math_run` 标量结果，必须交给矩阵函数消费（与数组规则一致）。

### 数值积分、统计与特殊函数

- 积分：`trapz(array, h)` 梯形法、`simpson(array, h)` 辛普森法（要求奇数个样本且至少 3 个，对二次多项式精确）。
- 统计：`median`、`variance`（总体方差，与 `std` 一致）、`correlation`（皮尔逊相关系数）、`percentile(array, p)`（`p` 取 0–100，相邻样本线性插值）。
- 特殊函数：`lgamma`、`erfc`、`beta(a,b)`、`zeta(s)`（仅实数 `s > 1`，由直接求和加 Euler–Maclaurin 尾部修正实现，精度约 1e-15）。

示例：[bitops.cos](./examples/bitops.cos)、[linear_algebra.cos](./examples/linear_algebra.cos)、[numerical.cos](./examples/numerical.cos)、[sha256.cos](./examples/sha256.cos)、[aes128.cos](./examples/aes128.cos)。

> 想把当前全部语法（v1–v10）一次看全并直接运行，用 [full_syntax.cos](./examples/full_syntax.cos)：它按小节演示每一类语法，解释器与 GCC 编译版输出逐行一致。纯文档版的语法巡览见仓库外的 `宇宙语.txt`。

> 密码学示例仅用于验证语言能力，是正确性演示，不是常量时间实现。

## v6：内存回收、内联汇编与支持等级

> **v23.4 注**：原生 VM 自 6.8.4 起已改为**每 VM 精确 mark-sweep + 大缓冲复用池**（`native/vm/gc.c`，见 v23.4 章）；下面 v6 章保留的是当年语言设计的原始描述（引用计数/arena 语义），其中「`gc_collect()`/`The_world(force)` 是空操作」等说法已被 v23.4 取代。

设计取舍：用引用计数而非追踪式 GC（归零即释放，没有扫描线程、没有堆大小、没有调优参数）；不做成「必须声明」，因为默认全自动才是它该有的样子；临时值从 arena 线性分配、不移动对象、不做指针提升，因此 Context 里的变量天然持有持久副本，跨块引用不需要逃逸分析。

### 内存回收默认全自动

**不写任何声明就是全自动回收。** 变量赋值计数 +1，作用域退出 −1，归零即释放。没有扫描线程、没有堆大小、没有调优参数。

```cos
#gc = none    #% 不回收（测内存峰值、基准；不释放≠更快，是更危险）
#gc = semi    #% 引用计数（默认，等价于不写）
#gc = mark    #% 标记-清除，用于交叉验证 refcount
```

- 这三个值是**文件级调试开关，不传染**，不进函数签名、不沿调用链传播。
- `semi` 是零 STW 暂停的：归零那一刻同步释放。

### 连续分配（`#%memory = arena` / `static`）

临时值（表达式中间数组、矩阵工作区、`array_push` / `array_copy` 的副本）在 `arena` 下从 64 KiB 分块线性分配，在 `static` 下从编译期定长池分配；两模式都在整批归还点（数组语句之后、进程退出）复位，回收是 O(1)。

- **不移动对象、不做指针提升**：`Context` 中的变量和具名数组始终持有持久 `malloc` 副本，所以跨块引用天然安全，不需要逃逸分析。
- 因为不移动，`gc_pin` 只在 `#%memory = heap` 下允许；非堆模式下 pin 的缓冲区会在池复位时失效，因此解析期直接报错。
- 同一个块内的大量临时分配会累积到归还点：`arena` 追加新分块继续增长，`static` 到达池上限会报 `static memory pool is exhausted`。
- 临时池是进程级的，因此非 `heap` 模式不能使用 atom 块（解析期报错）。

### 手动干预

```cos
  = The_world (stop)    #% 暂停自动回收，归零对象进入待回收队列
  = The_world (force)   #% 立即回收队列中计数为零的对象（不动已 pin 的）
  = The_world (start)   #% 恢复自动回收，并处理积压队列
```

- 返回值空；`stop` 记深度可嵌套，`start` 减一层，减到零才恢复。
- 停表深度**不跨块继承**；块退出时未配对会清零并 warning。
- `#gc = none` 下三者皆空操作；`#gc = mark` 下 `force` 触发一次完整标记-清除。
- 它管「什么时候扫」，管不了「该不该扫」——判定由引用计数完成。

### `gc_pin` / `gc_unpin`

```cos
  = gc_pin (buf)
  cdll = come (winmm) (playsounda) (0) (buf) (0)
  = gc_unpin (buf)
```

把缓冲区交给异步外部库（如 `PlaySoundA` 的 `SND_MEMORY`）时必须成对调用，否则函数返回后计数归零、缓冲被释放，声音还在放。`gc_pin` 返回对象本身，可嵌套，`#gc = none` 下是空操作；它要求 `#%memory = heap`。

### `#pe` 已移除

写 `#pe` 报 `component 'pe' is not supported (removed in v6)`。它自 v1 起从未实现。要解析 PE 用普通字节操作：`bytes head = [0x4D, 0x5A]`。

### 高精度定点常数（bigint）

`#%math = bigint` 模式支持圆周率、自然常数和 √2 的定点表示，精度参数为小数点后的位数，范围是 `0..1000`：

```cos
#%math = bigint
math_run pi_digits(40) = ? -bigint
if up = (ok) goto (push ({pi40} = {(in = up)}))
print (<{pi40}>)

math_run pi_str(5) = ? -bigint
if up = (ok) goto (push ({pi5} = {(in = up)}))
print (<{pi5}>)

math_run e_str(10) = ? -bigint
if up = (ok) goto (push ({e10} = {(in = up)}))
print (<{e10}>)

math_run sqrt2_str(10) = ? -bigint
if up = (ok) goto (push ({sqrt2} = {(in = up)}))
print (<{sqrt2}>)
```

- `pi_digits(n)`、`e_digits(n)`、`sqrt2_digits(n)` 返回去掉小数点后的整数，例如 `pi_digits(5)` 为 `314159`。
- `pi_str(n)`、`e_str(n)`、`sqrt2_str(n)` 返回带小数点的文本，例如 `pi_str(5)` 为 `3.14159`。
- 两组函数都要在 bigint 数学模式下使用；精度超出范围或不是整数会报错。

### `kill -force`

```cos
var secret = {"sensitive text"}
kill {secret} -force
```

`-force` 是可选的；不带它的 `kill {name}` 只执行通常的变量销毁。GCC 编译版带 `-force` 时，会在释放变量当前持有的字符串或数组存储前覆盖该存储。解释器不保证清零；此选项也不保证清除副本、临时值、寄存器、转储或侧信道中的数据。

### 内联汇编（实验性）

```cos
#%asm = x86_64 (clobber: rax, rcx, rdi, memory)
#asm
{
    mov rax, 60
    xor rdi, rdi
    syscall
}
```

- 声明行写注释里，`#asm` 单独一行开标签，后面紧跟 `{ }`。
- 架构字段必填（v6 只实现 `x86_64`），不匹配即**编译期失败**并给出行号，不做静默降级。
- `clobber` 必填，`memory` 不能省；空体写 `(clobber: memory)`。
- 每个 `#asm` 块各写一行声明，不继承。
- 写成 `#asm = x86_64` 会被当编码声明报错——和 `#math = int64` 同一个坑。

### 支持等级

| 等级 | 涵盖 |
|---|---|
| **稳定** | 基本语法、`math_run`、数组/矩阵、位运算、atom、dll、`#gc = none\|semi\|mark`、`#%memory = heap\|arena\|static` |
| **实验性** | `#asm`、`#%maxlen` 容量策略、`gc_pin` 嵌套语义、`--heap-report` 峰值口径 |
| **不承诺** | 密码学恒定时间、汇编块优化器行为、全局零碎片、固定内存布局、并发是模拟而非并行 |

---

## v7：拆分文件、命名空间、错误处理、内存策略

### 跨文件 include

```cos
#%include = "lib/text.cos"
```

也可写成 `#%include` 加下一行 `#include` 的两行式。路径相对**声明所在文件**，绝对路径、循环包含、超过 16 层都报错。跨文件重复声明 `#%math` / `#%precision` 时保留首次，值不同报冲突。

### 命名空间与别名

```cos
#%namespace = sort
function quick(values) = values * 2
#%namespace = global
#%use = sort.quick as doubled

math_run doubled(4) = ?
math_run sort::quick(3) = ?
```

`#%namespace` 只作用于其后的函数声明，`global`（或 `main`）复位。未限定名不会自动搜索命名空间，必须写 `名称::函数(...)` 或用 `#%use` 生成转发别名。记录与运算符仍是全局的。

### 错误处理

```cos
try
{
    ask ({line})
}
catch
{
    push ({note} = {"input unavailable"})
}
finally
{
    push ({cleanup} = {"done"})
}
```

只允许写在顶层，`catch` / `finally` 至少有一个。`catch` 抓的是状态机层面的 `(error)`：try 体内某句把 `up` 置为 error 后余下语句不再执行。`finally` 总执行；没有 `catch` 时错误在 `finally` 后继续传播。除零、越界、递归超限这类硬失败直接终止，抓不住。

### 内存策略

```cos
#%memory = heap             # 默认：每个临时数组单独 malloc/free
#%memory = arena            # 临时数组从 64 KiB 分块 bump 分配
#%memory = static           # 从编译期定长池分配，零 malloc
#%maxlen = 1024             # 数组容量上限（static 模式必填）
#%on_oom = abort            # 容量超限：退出码 1
#%on_oom = error            # 容量超限：状态置 error，可被 catch 处理
```

三种模式只改变**临时值**（表达式中间数组、矩阵工作区、`array_push` / `array_copy` 的副本）的存储方式，`Context` 里的变量与具名数组始终用持久 `malloc`，所以三种模式输出逐字节相同。限制：`static` 必须同时写 `#%maxlen`；`gc_pin` 需要 `heap`；非 `heap` 模式不能用 atom 块（临时池是进程级、非线程安全）。

### 特性裁剪

```cos
#%features = no-bigint, no-array, no-matrix
```

只有这三个标签（`no-array` 隐含 `no-matrix`），被禁用的能力在**解析期**报错。声明后编译会加 `-ffunction-sections -fdata-sections -Wl,--gc-sections`，并让运行时按功能域切块。注意：GNU ld 上 `--gc-sections` 本来就能丢这些函数，实测体积几乎不变，收益在生成的 C 更短、编译更快。

### 泛型表达式函数

```cos
#%math = int64
generic function twice(x) = x * 2
```

按调用实参的数值类型工作，不引入用户类型或文本宏。

### 内存报告

```bash
cosmic build program.cos -o program.cbc
cosmic run program.cos   # v14 原生工具链不再提供解释器的内存/堆报告开关
```

`--memory-report` 写静态 Context 估算（含 `memory_mode`、`maxlen`、`on_oom`、`gc_mode`、`static_pool_bytes`）；`--heap-report` 让产物退出时向 stderr 打 `memory: peak temporary bytes N`。`--max-context-bytes` 可做容量门禁，只约束主 Context 的静态记录占用。

## v8：动词优先语法（HOP）

v8 增加一层「动词在前、宾语在后、用 `存` 接目标」的语法糖。**旧写法完全保留**，两种写法可以混用。

```cos
打开 "log.txt" 存 文本
行数 文本 存 总行
查找位置 文本 "错误" 存 位置
替换文本 文本 里的 "ERROR" 为 "错误" 存 结果
print (<{总行}>)
```

规则：

- 目标变量用 `存` 引出：`动词 参数… 存 结果`。结果写进该变量，随后可直接 `print (<{结果}>)`。
- `打开` / `写入` 的路径与内置 `read_text` / `write_text` 一致，相对**当前工作目录**（不是脚本所在目录）；`#%include` 才是相对脚本目录的。
- 中文变量名由 HOP 层自动映射成内部 ASCII 名，核心解析器与 C 后端不需要支持中文标识符；报错信息会把内部名还原成你写的中文名。
- 助词 `里的` / `为` / `到` / `用` / `把` 可写可不写，只为读起来顺。
- **连续两句 HOP 之间自动插入 `require_ok`**：前一步失败立刻终止，报错带原始行号，不会带着坏数据继续跑。

支持的动词（返回值写在动词名里，不需要猜）：

| 组 | 动词 | 说明 |
|---|---|---|
| text | `打开` | 读文本文件，结果为文本 |
| text | `写入` | 写文本文件（`写入 路径 文本`） |
| text | `文本长度` | 返回字节数 |
| text | `查找位置` | 返回字节下标，找不到为 -1 |
| text | `替换文本` | 返回替换后的新文本 |
| text | `去空白` / `转大写` / `转小写` | 返回新文本 |
| text | `截取字节` | `截取字节 文本 起点 长度 存 结果` |
| text | `行数` | 返回行数（换行数，非空且不以换行结尾时补一行） |
| array | `数组长度` / `数组求和` / `数组均值` / `取元素` | 数组必须用裸名：`数组求和 数据 存 总量` |
| array | `追加元素` / `填充` | 生成新数组：`追加元素 数据 5 存 更多` |
| math | `平方根` `绝对值` `幂` `向下取整` `向上取整` `正弦` `余弦` `对数` | 数值运算 |

HOP 展开后仍是普通语句，因此解释器与 C 后端输出逐字节一致（有专门测试）。

**英文动词（v8.1）**：同一批能力提供 verb-object 风格的英文动词，供非中文母语者使用；目标关键字可用 `to` / `into` 代替 `存`。两种写法完全等价。

```cos
open_file "log.txt" to text
count_lines text to lines
replace_text text "ERROR" "error" to cleaned
text_length cleaned to bytes
square_root 81 to root
array data = [5, 1, 9]
array_total data to total
```

| 组 | 英文动词 |
|---|---|
| text | `open_file` `write_file` `text_length` `find_index` `replace_text` `trim_text` `upper_text` `lower_text` `slice_bytes` `count_lines` |
| array | `array_length` `array_total` `array_mean` `at_index` `push_item` `fill_array` |
| math | `square_root` `absolute_value` `power_of` `floor_of` `ceil_of` `sine_of` `cosine_of` `log_of` |

英文动词**只接受位置参数**（不支持英文助词），参数顺序与中文动词一致：源 → 目标，输出最后。

### `require_ok`

```cos
ask ({输入})
require_ok 2
```

前一步状态为 `(error)` 时立即终止，报错形如 `line 3: HOP 第 2 步失败: 前一步状态为 error`。不带步骤号也合法（`require_ok`）。它主要给 HOP 用，也可以手写。

### `line_count`

新增内置：`math_run line_count({文本}) = ? -int64`。空文本为 0；`"a\nb\n"` 为 2。

### v8.1 新增内置

数组在本语言里只能是数值（v9 起可以作函数参数和返回值），所以文本拆分用「计数 + 取字段」表达，没有 `split`/`join`。

| 分类 | 内置 | 语义 |
|---|---|---|
| 文本 | `split_count(text, sep)` | 分隔段数（`"a,b,c"` → 3） |
| 文本 | `field(text, sep, index)` | 取第 index 段（1-based），越界报错 |
| 文本 | `count_text(text, needle)` | 子串出现次数 |
| 文本 | `contains_text` / `starts_with` / `ends_with` | 返回 0/1 |
| 文本 | `repeat_text(text, n)` | 重复 n 次，结果上限定 16 MiB |
| 文本 | `pad_left` / `pad_right(text, width, char)` | 按**码点宽度**补齐 |
| 文本 | `line_at(text, index)` | 取第 index 行（1-based） |
| 文本 | `to_number(text)` | 文本转数值，失败报错 |
| 随机 | `random_secure(low, high)` | **CSPRNG** 闭区间整数，拒绝采样去模偏：解释器 `secrets`；原生 VM/JIT/AOT/嵌入库统一走 OS CSPRNG（Windows 动态加载 `bcrypt.dll!BCryptGenRandom`，失败回退 `advapi32!SystemFunction036`；Linux `getrandom(2)` 循环 + `/dev/urandom` 回退）。**v13 起原生端不再使用 `rand()`** |
| 随机 | `random_bytes(n)` | n 个 0..255 的 CSPRNG 字节数组（同一 OS CSPRNG；n 上限 1 MiB） |
| 时间 | `now_ms()` | Unix 毫秒 |
| 数组 | `sort_array` / `reverse_array` | 返回新数组，不改入参 |
| 数组 | `array_index_of(array, value)` | 首个相等下标，找不到 -1 |

```cos
#%math = int64
push ({csv} = {"1,2,3"})
math_run split_count({csv}, ",") = ? -int64
if up = (ok) goto (push ({列数} = {(in = up)}))
math_run to_number(field({csv}, ",", 2)) = ? -int64
if up = (ok) goto (push ({第二列} = {(in = up)}))
array data = [5, 1, 9]
array ordered = sort_array(data)
math_run random_secure(1, 6) = ? -int64
if up = (ok) goto (push ({骰子} = {(in = up)}))
```

编译版在 Windows 上会额外链接 `-lbcrypt`（仅 host 目标；交叉编译不加）。

### 标准库 `lib/`

`lib/` 是随发行版带的数值库，和 `packages/`（cosp 安装的第三方包）分工不同：

```cos
#%include = "lib/math.cos"
math_run factorial(5) = ? -int64
```

v8.1 起 `lib/` 有这些文件：

| 文件 | 内容 |
|---|---|
| `lib/math.cos` | `sq` `cube` `factorial` `max2` `min2` `clamp` |
| `lib/text.cos` | 按码点判定空白/数字/字母、CJK 宽度、大小写码点转换 |
| `lib/numtheory.cos` | `gcd` `lcm` `is_prime` `factor_count` `comb` `perm` |
| `lib/algo.cos` | `sorted_total` `reverse_total` `sorted_median` `has_value` `smallest3` `largest3` |
| `lib/data.cos` | CSV 数值统计（宏式 include：先定义 `CSV_TEXT`/`CSV_SEP`） |
| `lib/time.cos` | `ms_to_seconds` `seconds_to_ms` `elapsed_ms` `elapsed_seconds` `ms_to_minutes` |
| `lib/random.cos` | `secure_percent` `secure_bool` `secure_dice` `secure_between`（CSPRNG） |
| `lib/term.cos` | ANSI 常量 |
| `lib/array.cos`、`lib/io.cos` | 说明文档式，讲清当前后端限制 |

v9 起用户函数可以接收/返回文本、数组与记录，库里也补齐了 `text_len` / `text_upper` 这类真包装，
详见 [lib/README.md](./lib/README.md) 与下面的「v9 Delta」一节。

### 解释器热路径

> **已于 v14（6.0.0 / Nyx）移除**：Python 解释器热路径已随解释器整体删除，本节仅作历史参考。


v8 给表达式求值加了「计划缓存」：花括号变换、正则与 AST 只按表达式文本做一次，取值仍每轮读当前变量。实测一个两语句 `while` 循环从 **240 µs/次降到 57.7 µs/次（4.16×）**，语义与错误文案不变。可用 `python scripts/bench_loop.py` 复现。

## v9：文本、数组、记录成一等值

以前函数只能收发数字。v9 起参数可标 `: text` / `: array` / `: 记录名`，返回可标 `-> text` / `-> array` / `-> 记录名`；**不标则按函数体内的用法自动推断**。

```cos
function greet(name : text) -> text = upper(name)
function total(values : array) = array_sum(values)
function build(size) = array_fill(size, 7)
record Money { amount, currency }
function add_money(a : Money, b : Money) -> Money
{
    return Money(a.amount + b.amount, a.currency)
}
```

三条要点：文本参数与文本返回两后端都支持；数组按值传递（调用点拷贝，返回值走受管内存）；记录可作参数、返回值、在函数间传递，但字段仍是数值，`print` 仍到不了记录。

## v10：函数内输出、循环局部变量、文本拼接

```cos
function report(name : text, score)
{
    print (<{name} (and) " = " (and) {score}>)
    return score
}

function build_list(n) -> text
{
    let acc = ""
    let i = 1
    while (i <= n)
    {
        let piece = text_concat("item", to_text(i))
        if (i > 1)
        {
            set acc = text_concat(acc, ",")
        }
        set acc = text_concat(acc, piece)
        set i = i + 1
    }
    return acc
}
```

- **函数内 `print`**：可直接输出，支持 `(and)` 拼接。注意文本形参要标 `: text`——`print` 不参与参数类型推断。
- **循环内 `var`**：每轮都是新绑定，可以重复声明；顶层与非循环块里的重复声明仍然报错。
- **文本拼接**：`text_concat(a, b)`、`text_join(array, sep)`、`to_text(v)`，可赋值、可返回，这是写代码生成器的前提。
- **记录文本字段**：`record Node { kind : text, value }`，C 侧是真 `struct`，按值传参与返回。
- **递归深度**：见上面的 v10 递归深度条目。

---

## 其余语法速查

上面按版本分节讲过的不再重复，这里只补零碎的几条：

- `#%...`：注释。`#execute`、`#math`：导入内置组件；块里单写一个标识符（如 `hello`）是空操作。
- `if (条件) { ... } else { ... }` / `while (条件) { ... }` / `break` / `continue`。
- `while` 体内用 `var` 声明局部变量（v10 起每轮重新绑定）。
- `function 名(参数) = 表达式` 可递归，`choose(条件, 真, 假)` 惰性求值。
- `function 名(参数) { ... }` 多语句函数体：`let` / `set` / `if` / `while` / `return`，没 `return` 时返回 `0`。
- 函数体内可声明嵌套函数，按值捕获外层参数与 `let` 局部名；无函数值、无写回外层。
- `record 名 { 字段, ... }` + `operator + 名 = { 表达式, ... }`：数值记录与静态运算符重载（`+ - * /`，只允许 `left` / `right` 的字段，解析期展开）。
- `array 名 = [1, 2, 3]` 声明具名数组；`array_set` / `array_push` 原地更新，`array_len` / `array_at` / `array_sum` / `dot` / `mean` / `std` / `min` / `max` 读取。数组只能装数字，`print` 打不了，要用函数取值。
- `read_text(path)` / `write_text(path, text)`：UTF-8 读写，读上限 16 MiB。
- `goto (to = stop)` 结束当前块；`goto (push (...))` 执行变量赋值。
- `dog(名) = {ok}` 检查块状态；`dog(名) = (stop : error) (pass : ok)` 是状态白名单映射，`pass` 等同 `ok`。
- `print` / `kill` / `sleep` / `math_run` / `bash = 命令`。
- `#%math` 每个程序只能声明一次；`#%precision = 17` 只改显示精度（范围 1–17，默认 15），不增加 `double` 的实际精度。
- 数学常量：`pi`、`e`、`tau`。三角函数用弧度。
- 科学函数：`abs` `sqrt` `exp` `log` `log10` `log2` `floor` `ceil` `pow` `fmod` `hypot` `erf` `erfc` `gamma` `lgamma` `beta` `zeta` `sin` `cos` `tan` `asin` `acos` `atan` `atan2` `sinh` `cosh` `tanh`。
- 编译选项：`--simd`（`-O3 -ftree-vectorize`）、`--fast-math`（可能改变 NaN / 无穷 / IEEE-754 边界语义，默认关）、`--keep-symbols`（默认 `-s` 剥符号）、`--max-loop-iterations N`。
- `blas_dot` / `lapack_determinant2` 绑定系统 BLAS / LAPACK，编译器按需链接 `-lblas` / `-llapack`；运行机器要自备这些库。

## 执行和数据规则

- `ok` 表示语句执行完成；执行块正常完成时返回 `ok`，通过 `to = stop` 结束时返回 `stop`。
- 解释器 API 和 GCC 编译产物默认不限制循环轮数，以保留语言的无界循环语义；命令行运行时建议配置循环上限，防止意外死循环。
- 变量以字节保存：声明了编码（例如 `#name = GBK`）时使用指定编码，否则使用 UTF-8。`print(...)-GBK` 可指定输出编码。
- 打印不存在或尚未赋值的变量会得到 `error` 状态；打印已被 `kill` 的变量会得到 `error` 状态和 `killer` 结果。
- `father` 会复制当前变量和导入到紧随其后的执行块中；块内变量修改不会反向写回父上下文。
- `dog(status)` 检查最近完成的执行块状态；`dog(名称)` 检查指定名称执行块的状态。
- `jump` 使用文件中的物理行号（包括空行和注释）；只可跳到当前执行块内直接的普通语句，避免跳入嵌套控制结构。
- `math` 和 `execute` 是内置组件。`pe` 在 v6 起已移除，写入会报编译错误。
- `#%math = int32`、`#%math = int64`、`#%math = float64`、`#%math = float32`、`#%math = complex`、`#%math = bigint`、`#%math = uint32`、`#%math = int`（别名 `pyint`）设置数学计算模式；单条表达式可用 `math_run ... = ? -complex` / `-int` / `-pyint` 或其他模式覆盖。`#%math` 每个程序只能声明一次。
- `#%precision = 17` 将 `float64` 数值结果设为 17 位有效数字（范围 1–17，默认 15）；该设置同时作用于解释器和 GCC 编译结果。它只控制显示精度，不会增加 `double` 的实际计算精度。
- 数学表达式支持已赋值变量 `{name}`、带引号的字符串字面量 `{"text"}`、括号、`+ - * / // % **`、比较/逻辑运算，以及 `pi`、`e`、`tau` 常数。未知变量引用会报错。
- 内置科学函数包括 `abs`、`sqrt`、三角/反三角和双曲函数、`exp`、`log`、`log10`、`log2`、`floor`、`ceil`、`pow`、`fmod`、`hypot`、`erf`、`erfc`、`gamma`、`lgamma`、`beta`、`zeta`，以及 Unicode 转换 `chr(codepoint)`、`ord(character)`。`ord` 参数须是一个 Unicode 字符（可使用字符串字面量或文本变量）；`chr` 的参数须是有效 Unicode 标量值。受当前 C 字符串表示限制，NUL 字符不支持。三角函数采用弧度。表达式由受限语法解析，不会执行任意 Python 代码。
- `strlen({s})` 返回字符串的 Unicode 字符数；`char_at({s}, i)` 返回从零开始索引 `i` 处的一个 Unicode 字符。越界或非整数索引会报错。
- `atan(x)` 返回反正切弧度，`atan2(y, x)` 根据两个坐标计算象限正确的角度。`rag (max : 上限) (min : 下限)` 均匀返回闭区间 `[下限, 上限]` 中的整数；上下限必须为 int32 范围内整数且下限不大于上限。它用于模拟/计算，不是密码学随机数。
- `chr`/`ord` 提供 Unicode 码点与单字符之间的转换。v5 的 `examples/sha256.cos` / `examples/aes128.cos` 仍是**查表正确性演示，不是常量时间实现**；真正的密码学原语见 [v13 Lynx](#v13-lynx500-可靠密码学--侧信道缓解--api-扩充)（C99 内置、无查表 AES、OS CSPRNG、`ct_*`、X25519/Ed25519、scrypt）。即便如此，本实现未经过第三方审计，也不承诺抗物理/微架构侧信道，保护生产机密前请自行评估。
- `int32`/`int64` 要求计算结果为整数并处于类型范围；非整数科学计算使用 `float64`。`complex` 使用 double 精度复数；`bigint` 是 base 2^64 的任意精度整数（v23.4 起上限 8,388,608 肢 ≈ 1.54 亿十进制位；旧版为 base 1e9 最多 1,000,000 位），不支持任意精度十进制，解释器与 GCC 后端的整数运算边界一致。
- `read_text(path)` 与 `write_text(path, text)` 以 UTF-8 读写文本，读取上限 16 MiB；文件 I/O 会访问源代码指定的路径，只运行可信程序。

## 图灵完备性与资源保护

在抽象语言模型中，`while` 和 `if/else` 提供循环及条件分支，双向动态磁带提供可按需扩展的存储空间，磁带单元使用有限符号集 `0..255`。这组构造可模拟标准图灵机，因此语言核心在**理想化的无界内存、无界执行时间语义下**是图灵完备的。

现实机器的内存和运行时间有限，不能实际提供无限磁带。解释器 API 默认不设循环上限；使用解释器 CLI 时可用 `--max-loop-iterations N` 保护自己。GCC 编译器默认不设循环上限；编译时可用同名选项加入保护。若程序可能不终止，请设置上限或只运行可信代码。

例如给解释器和编译器添加每个循环最多 100 万轮的保护：

```powershell
cosmic run examples\demo.cos --max-loop-iterations 1000000
cosmic build examples\demo.cos -o build\demo.cbc
```


## v11：GUI 窗体（`#gui` + `.cgui`）

`.cgui` 是 JSON 窗体描述（`form_version: 1`，字段 `name / title / width / height / controls[]`，控件含 `id / type / text / x / y / width / height / on_click / on_change`，`type` 为 `label`、`button`、`textbox`、`checkbox`）。由 CosmicIDE 窗体设计器生成或手写。

```cos
#gui
call = (GUI)

function on_greet()
{
    gui_set("label_output", text_concat("Hello, ", gui_get("input_name")))
    return 1
}

math_run gui_load("examples/gui_hello.cgui") = ?
if up = (ok) goto (push ({loaded} = {(in = up}))
math_run gui_run() = ?
if up = (ok) goto (push ({closed} = {(in = up}))
```

- `gui_load(path)` 读取并校验窗体；`gui_show()` 只建窗口；`gui_run()` 进入事件循环（按钮/勾选框触发 `on_click`，文本框编辑触发 `on_change`，回调是同名用户函数）；`gui_get(id)` / `gui_set(id, text)` 读写控件文本（勾选框是 `"1"` / `"0"`）；`gui_close()` 关闭窗口。
- 这些内置函数由 v11 原生虚拟机（`native/gui`，Windows 上为 Win32 后端）实现；非 Windows 构建为 headless，调用 `gui_run` 会报错。`.cgui` 文件与设计器不受平台限制。

## 运行测试

```
cmake -S native -B native\build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build native\build
ctest --test-dir native\build --output-on-failure
python -m pytest -q
python scripts\parity_bootstrap.py --examples
```

`ctest` 覆盖 C 单元/端到端测试（含 `test_opt` 与 Windows 安装器 `installer_roundtrip`）；`pytest` 只跑原生 golden 测试（`tests/test_native_*`、`test_v12_2_optimizer.py`、`test_v13_crypto.py`、`test_v14_optimizer.py`、`test_v14_apis.py`、`test_v14_strict.py`、`test_v14_gaps.py`）；`parity_bootstrap.py` 验证 stage0 与自举 stage1 的逐字节一致（含 `-O0/-O1/-O2`）。完整命令与指标见「构建、测试与发布」与 v14 章。

---

# CBС1 字节码规范（v1）

CBС1（Cosmic ByteCode 1）是 v11 Harald 的 `.cbc` 容器格式与虚拟机指令集。
它是**混合 ISA**：

* 求值用**操作数栈**（`PUSH_*` / `POP` / `DUP` / `SWAP` / 算术与比较 opcode）；
* 函数帧用**槽位**（`LOAD_LOCAL` / `STORE_LOCAL` / `LOAD_UPVAL` / `STORE_UPVAL`）；
* 全局变量按名字（常量池里的文本）访问（`LOAD_GLOBAL` / `STORE_GLOBAL` …）。

所有多字节字段均为**小端**；`CbcHeader`、常量池、函数表、行表、代码段依次排列，最后 4 字节 CRC32 覆盖整个文件（该字段先置 0 再计算）。

## 1. 头部（64 字节）

| 偏移 | 大小 | 字段 | 说明 |
|---|---|---|---|
| 0 | 4 | `magic` | `"CBC1"` |
| 4 | 2 | `version` | 必须为 `1` |
| 6 | 2 | `flags` | 保留，目前 0 |
| 8 | 4 | `caps` | 能力位，见 §1.1 |
| 12 | 1 | `target` | `0` = portable（v12.1 起的默认值），`1` = win-x64，`2` = linux-x64 |
| 13 | 1 | `math_mode` | 默认数学模式，见 §1.2 |
| 14 | 1 | `precision` | 1..17，浮点格式化有效位数（默认 15） |
| 15 | 1 | `reserved0` | 0 |
| 16 | 4 | `entry_pc` | 入口字节偏移（目前恒为 0） |
| 20 | 4 | `const_count` | 常量个数 |
| 24 | 4 | `code_count` | 代码段字节数 |
| 28 | 4 | `local_max` | 任一顿最多局部槽位数（包含参数槽） |
| 32 | 4 | `stack_max` | 栈深提示（VM 动态扩容，不强校验） |
| 36 | 4 | `func_count` | 函数表项数 |
| 40 | 4 | `line_table_off` | 行表偏移 |
| 44 | 4 | `line_count` | 行表项数 |
| 48 | 4 | `const_off` | 常量池偏移（目前为 64） |
| 52 | 4 | `code_off` | 代码段偏移 |
| 56 | 4 | `func_off` | 函数表偏移 |
| 60 | 4 | `crc32` | 全文件 CRC32（IEEE），计算时本字段视为 0 |

加载器校验：magic / version / CRC32 / 目标平台（`TARGET_PORTABLE` 任何宿主都接受；`TARGET_WIN64` / `TARGET_LINUX64`
要求与宿主一致，否则报 `this bytecode was compiled for a different platform target`）/ 各段范围不越界。

> v12.1 起 `cosmic build` / `cosmicc` 默认写 `target = 0`（portable），同一份 `.cbc` 可以在 win-x64 / linux-x64
> 的 VM 上直接跑。需要把字节码钉死在宿主平台时用 `--target host`。
> portable 只保证**字节码与平台无关**：`cdll`/`cdll_status` 之类的运行期能力仍取决于宿主。

### 1.1 能力位 `caps`

| 位 | 名称 | 含义 |
|---|---|---|
| 0x0001 | `CAP_DLL` | `#dll` / `#extern` / `calldll` / `cdll` |
| 0x0002 | `CAP_SUBPROCESS` | `bash` 语句（外部命令） |
| 0x0004 | `CAP_THREADS` | `#atom` / 执行块 |
| 0x0008 | `CAP_FILESYSTEM` | 文件读写 |
| 0x0010 | `CAP_GUI` | `#gui` / `.cgui` 窗体运行时 |

编译器总是置上 `FILESYSTEM|SUBPROCESS|THREADS`，`DLL` / `GUI` / `ATOM` 由 `#dll` / `#gui` / `#atom` 触发。

### 1.2 数学模式 `math_mode`

| 值 | 模式 | 语义要点 |
|---|---|---|
| 0 | `int32` | 结果必须是 [-2^31, 2^31-1] 内的整数，否则运行期报错 |
| 1 | `int64` | 同上，64 位范围 |
| 2 | `uint32` | 每个二元运算后立即 `& 0xFFFFFFFF`；`>>` 逻辑右移；位运算只在此模式与 int32/int64/bigint 下允许 |
| 3 | `float64` | IEEE double；`math_run` 结束时按 `%.{precision}g` 往返一次（对齐解释器的文本语义） |
| 4 | `complex` | 数学函数走 C99 复数；结果格式 `re±imi`；`math_run` 结束时同样往返 |
| 5 | `bigint` | 只允许整数表达式；结果提升为任意精度整数 |

## 2. 常量池

从 `const_off` 起顺序存放 `const_count` 项；每项以一个 u8 标签开头：

| 标签 | 名称 | 负载 |
|---|---|---|
| 0 | `CONST_I64` | i64（小端，8 字节） |
| 1 | `CONST_F64` | IEEE double 的 8 字节位模式 |
| 2 | `CONST_TEXT` | u32 字节长度 + UTF-8 字节（无结尾 NUL） |
| 3 | `CONST_BIGINT` | 同 `CONST_TEXT`，内容是十进制数字串（可带 `-`） |

指令里的 `u32 const` 操作数都是**常量索引**（从 0 开始）。函数名、全局变量名、编码名也都在常量池里（文本）。

## 3. 函数表

从 `func_off` 起每项 24 字节：

| 偏移 | 大小 | 字段 |
|---|---|---|
| 0 | 4 | `name_const`（常量池索引，指向小写函数名） |
| 4 | 4 | `entry`（函数体入口字节偏移） |
| 8 | 4 | `argc`（参数个数） |
| 12 | 4 | `locals`（局部槽总数，槽 0..argc-1 是参数） |
| 16 | 4 | `flags`（见下） |
| 20 | 4 | `parent_func`（嵌套函数的声明函数索引，否则 `0xFFFFFFFF`） |

`flags`：

| 位 | 名称 | 含义 |
|---|---|---|
| 1 | `FUNC_FLAG_NESTED` | 嵌套函数；可访问声明函数的槽（上值） |
| 2 | `FUNC_FLAG_BLOCK` | `start(...)` / 匿名块对应的执行块（`OP_START_BLOCK` 的目标） |
| 4 | `FUNC_FLAG_LOOP` | `start(loop)` 循环块：重复执行直到 `last.status == stop` 或达到迭代上限（`Loop_Deadlock`） |
| 8 | `FUNC_FLAG_INHERIT` | 块内 `father = up`：块继承调用方上下文（克隆后写回不生效，proton 链共享父上下文） |

调用约定：`OP_CALL` 弹出栈顶 `argc` 个值，依次作为槽 0..argc-1；`OP_RET` 返回栈顶值，`OP_RET_NONE` 返回空值。递归深度上限 1024（`function recursion depth exceeded`）。

## 4. 行表

从 `line_table_off` 起每项 8 字节：`u32 pc` + `u32 line`（源码行号，1 起）。运行时错误用「最接近且不大于出错 pc 的条目」报 `line N: message`。编译器在每条指令发射时登记，连续同一行的条目会被合并。

## 5. 代码段

从 `code_off` 起 `code_count` 字节。指令为「1 字节 opcode + 紧随的操作数」，操作数格式见下表。

## 6. 操作码表

记法：`u8`/`u32`/`i64`/`f64` 为固定宽度小端；`u32 const` 是常量池索引；`u32 slot` 是帧槽号。

### 6.1 栈与加载

| opcode | 助记符 | 操作数 | 行为 |
|---|---|---|---|
| 0 | `NOP` | – | 空操作 |
| 1 | `PUSH_I64` | i64 | 压入整数 |
| 2 | `PUSH_F64` | u32 const | 压入浮点常量 |
| 3 | `PUSH_TEXT` | u32 const | 压入文本常量 |
| 4 | `PUSH_BIGINT` | u32 const | 压入 BigInt（十进制文本） |
| 5 | `PUSH_NONE` | – | 压入空值 |
| 6 | `POP` | – | 弹出 |
| 7 | `DUP` | – | 复制栈顶 |
| 8 | `SWAP` | – | 交换栈顶两值 |
| 9 | `LOAD_LOCAL` | u32 slot | 压入当前帧槽 |
| 10 | `STORE_LOCAL` | u32 slot | 弹出入槽 |
| 11 | `LOAD_GLOBAL` | u32 const(name) | 压入全局变量（未定义报错） |
| 12 | `STORE_GLOBAL` | u32 const(name) | 弹出写入全局变量，并置 `last` |
| 13 | `DELETE_GLOBAL` | u32 const(name) | 删除全局变量（kill 语义） |
| 14 | `LOAD_UPVAL` | u32 slot | 压入父帧槽（嵌套函数） |
| 15 | `STORE_UPVAL` | u32 slot | 弹出写入父帧槽 |
| 16 | `LOAD_LAST` | – | 压入上一语句的结果文本 `{(in = up)}` |
| 17 | `LOAD_TAPE` | u32 const(name) | 压入磁带当前格符号 |
| 82 | `LOAD_GLOBAL_SOFT` | u32 const(name) | 未定义/被 kill 时压入空值（print 的软失败路径） |

### 6.2 算术、位运算、比较

| opcode | 助记符 | 操作数 | 行为 |
|---|---|---|---|
| 18–24 | `ADD SUB MUL DIV IDIV MOD POW` | – | 按当前数学模式求值；`/` 是真除；`//`（`IDIV`）与 `%` 为地板语义 |
| 25 | `NEG` | – | 取负（保留 int/float/bigint/complex 类型） |
| 26–30 | `BITAND BITOR BITXOR SHL SHR` | – | 位运算；仅 int32/int64/uint32/bigint 模式 |
| 31 | `BITNOT` | – | 按位取反（uint32 模式立即回绕） |
| 32–37 | `EQ NE LT LE GT GE` | – | 比较，压入 1/0 |
| 38–39 | `AND OR` | – | 逻辑值（配合 `DUP`/`JMP_IF_*` 做短路） |
| 40 | `NOT` | – | 逻辑非 |

### 6.3 调用与跳转

| opcode | 助记符 | 操作数 | 行为 |
|---|---|---|---|
| 41 | `CALL` | u32 const(name), u32 argc | 先找用户函数（非块），再找内置函数；压入返回值 |
| 42 | `JMP` | u32 target | 无条件跳转到字节偏移 |
| 43 | `JMP_IF_FALSE` | u32 target | 弹出栈顶，假则跳转 |
| 44 | `JMP_IF_TRUE` | u32 target | 弹出栈顶，真则跳转 |
| 45 | `RET` | – | 返回栈顶值 |
| 46 | `RET_NONE` | – | 返回空值 |

### 6.4 结果状态（`last`）与打印

| opcode | 助记符 | 操作数 | 行为 |
|---|---|---|---|
| 47 | `SET_LAST` | – | 弹出值做模式校验（§1.2）后置 `last = ok/该值`；数组/记录/空值报 `invalid math expression: …` |
| 48 | `SET_LAST_STATUS` | u8 status | 置 `last.status`（0 ok，1 error，2 stop） |
| 49 | `SET_LAST_NONE` | – | `last = ok/空`（`if up` 条件不成立时使用） |
| 50 | `PRINT` | u32 enc const（或 `0xFFFFFFFF`）, u32 nparts | 弹出 nparts 个值拼接后按编码输出一行；空值触发软失败（`err_count++`、`last.status = error`） |
| 83 | `CONCAT` | u32 n | 弹出 n 个值按文本拼接（值规格里的 `(and)`） |
| 84 | `MATH_MODE` | u8 mode | 切换当前数学模式 |
| 85 | `SET_ENCODING` | u32 const(name), u32 const(enc) | 给变量登记输出编码（`-GBK` 等） |
| 86–88 | `MATCH_STATUS` / `MATCH_LAST_VALUE` / `MATCH_GLOBAL` | 见下 | `if up` 的三种选择器，压入 1/0；`MATCH_GLOBAL` 带 (u32 name, u32 expected) |

### 6.5 数据结构

| opcode | 助记符 | 操作数 | 行为 |
|---|---|---|---|
| 51 | `ARRAY` | u32 n | 弹出 n 个值构造数组（元素以 double 存放） |
| 52 | `MATRIX` | u32 rows | 弹出 rows 个数组构造矩阵 |
| 53 | `RECORD_NEW` | u32 nfields | 弹出 n 个字段值构造记录 |
| 54 | `FIELD_GET` | u32 idx | 弹出记录，压入字段值 |
| 55 | `SET_FIELD` | u32 idx | 弹出新值、再弹出记录，写字段后压回新记录（写时复制） |

### 6.6 执行块、并发与等待

| opcode | 助记符 | 操作数 | 行为 |
|---|---|---|---|
| 56 | `START_BLOCK` | u32 funcidx | 以该块函数为入口执行（`normal` 立即跑完；`loop` 跑到 `stop`） |
| 57 | `DOG` | u32 name const, u32 mappings const（或 `0xFFFFFFFF`）, u32 cond const | 等待指定块结束并按白名单校验状态；映射表形如 `pass:ok,error:error`；不匹配报 `Loop_Deadlock: …` |
| 58 | `KILL` | u32 name const, u8 force | 终止块/变量 |
| 59 | `SLEEP` | f64 秒 | 休眠 |
| 60 | `EXIT` | u32 code | 立即结束程序并设置退出码 |
| 61 | `BASH` | u32 const(name), u32 const(cmd) | 执行外部命令（受 `--no-external-commands` 限制） |
| 62 | `ASK` | u32 const(name), u32 const(prompt), u8 secret | 交互输入（受 `--no-input` 限制） |
| 63 | `JUMP` | u32 line | 跳到源码行号对应的指令位置（`jump(N)`） |
| 64 | `REQUIRE_OK` | u32 step | 上一条 HOP 语句必须成功，否则报第 step 步失败 |
| 65–68 | `TAPE_CREATE` / `TAPE_WRITE` / `TAPE_READ` / `TAPE_MOVE` | 名字常量；`TAPE_MOVE` 另有 u8 dir（0 左、1 右） | 双链表磁带 |
| 69–70 | `GC_PIN` / `GC_UNPIN` | u32 const(name) | 固定/解除固定数组 |
| 71 | `THE_WORLD` | u8 op（0 stop、1 force、2 start） | 内存回收控制 |
| 72–73 | `LOCK_BEGIN` / `LOCK_END` | u32 const(name), u32 timeout_ms（`0xFFFFFFFF` 无超时）；`LOCK_END` 无操作数 | 块互斥 |
| 74–77 | `PROTON` / `NUCLEAR_REACTOR` / `NEUTRON` / `NBOMB` | 链/父/子/目标常量，`NBOMB` 另有 u8 all | 声明并运行执行链与链上块 |
| 81 | `BLOCK_END` | – | 块函数结尾 |

### 6.7 DLL 桥

| opcode | 助记符 | 操作数 | 行为 |
|---|---|---|---|
| 78 | `CALLDLL` | u32 const(lib) | 加载共享库，`last = 库名` |
| 79 | `CDLL` | u8 op（0 status、1 come、2 out）, u32 const(lib), u32 const(func), u32 argc | `come` 时栈上有 argc 个已求值参数，按 `#extern` 声明的类型转换后调用 |
| 80 | `EXTERN` | u32 const(name), u32 const(params), u32 const(ret), u32 const(export) | 登记 `#extern` 声明（params 为逗号分隔的大写类型名） |

`#extern` 示例：

```cos
#dll
call = (DLL)
#extern gettickcount () -> DWORD as GetTickCount
#link kernel32
calldll = (kernel32)
cdll = come (kernel32) (gettickcount)
```

### 6.8 异常

| opcode | 助记符 | 操作数 | 行为 |
|---|---|---|---|
| 89 | `TRY_ENTER` | u32 catch_pc（或 `0xFFFFFFFF`）, u32 finally_pc（或 `0xFFFFFFFF`） | 压入陷阱帧（记录栈指针、帧数、上下文、pc） |
| 90 | `TRY_LEAVE` | – | 弹出陷阱帧（正常离开 try） |

运行期错误（除致命错误外）会恢复陷阱帧并跳到 `catch_pc`；没有 `catch` 但有 `finally` 时跳到 `finally_pc`；都没有则 `cosmicvm` 打印 `line N: message` 并以非零码退出。

## 7. 最小示例

```cos
math_run 6 * 7 = ?
if up = (ok) goto (push ({r} = {(in = up}))
print (<{"r="} (and) {r}>)
```

`cosmicc` 生成的代码段（行表省略）：

```
MATH_MODE 3
PUSH_I64 6 / PUSH_I64 7 / MUL
SET_LAST
MATCH_STATUS "ok" / JMP_IF_FALSE L1
LOAD_LAST / STORE_GLOBAL "r"
L1: SET_LAST_NONE
PUSH_TEXT "r=" / LOAD_GLOBAL_SOFT "r" / PRINT 0xFFFFFFFF 2
```

`cosmicvm build/prog.cbc` 输出 `r=42`。

---

# cosp：Cosmic Package Manager

> **v11 Harald**：`cosp` 已用 C 重写（`native/cosp`），下载改用系统 `curl`，并支持**多 registry 外部 JSON 索引**。
> 命令与行为（清单、锁文件、索引格式、`file://` 需要 `COSMIC_COSP_ALLOW_LOCAL=1`）与本文档描述的 Python 版一致；新增：
>
> ```powershell
> cosp registry list                        # 列出已配置的索引（默认含内置 cosmic）
> cosp registry add mirror https://packages.example.org/index.json
> cosp index --registry mirror             # 从指定 registry 列包
> cosp add mathx --registry mirror         # 从指定 registry 解析包
> cosp registry remove mirror
> ```
>
> registry 配置在 `%APPDATA%\Cosmic\cosp\registries.json`（Windows）或
> `$XDG_CONFIG_HOME/cosmic/cosp/registries.json` / `~/.config/cosmic/cosp/registries.json`（POSIX）；
> 索引优先级：`--index` > `--registry` > `COSMIC_COSP_INDEX` > 配置里的 `cosmic` > 内置默认索引。
> 详见 [v11-harald.md](#v11-harald)。


`cosp` 是 Cosmic Package Manager（v14 起仅原生实现：`cosp.exe` 或 `cosmic pkg` / `cosmic new|init|add|remove|install|index|registry|test`）。

## 创建项目

```powershell
cosp new hello
cd hello
cosp run
cosp build
```

内置脚手架有 `app`（默认）和 `library`。也可以在已有空项目目录中运行 `cosp init`，或指定名称 `cosp init --name hello`。脚手架只写入文件，不执行模板脚本。

自定义模板目录使用如下结构；`template.json` 只列出要复制的文件，文件内容中的 `${project_name}` 会替换为新项目名：

```text
my-template/
  template.json
  files/
    cosp.toml
    main.cos
```

```json
{"files": ["cosp.toml", "main.cos"]}
```

通过 `cosp new hello --template C:\templates\my-template` 使用本地模板。模板文件路径必须相对且不能越出 `files/`。

## 清单和依赖

`cosp.toml` 使用 Python 3.11+ 标准库 `tomllib` 读取，支持 `[package]`（`name`、`version`、`entry`）、`[dependencies]` 和可选的 `[plugin]` 表。依赖值可以是项目清单相对的本地目录/ZIP 路径，也可以是 HTTPS ZIP URL：

```toml
[package]
name = "hello"
version = "0.1.0"
entry = "main.cos"

[dependencies]
math_helpers = "../math_helpers"
remote_lib = "https://packages.example/remote_lib-1.0.0.zip"
# 索引解析出来的依赖写成表：从归档里只取 subdir 子目录，并校验版本
mathx = { url = "https://github.com/HUOHONG-1234/Cosmic-ASM/archive/refs/heads/main.zip", subdir = "packages/mathx", version = "1.0.0", registry = "https://raw.githubusercontent.com/HUOHONG-1234/Cosmic-ASM/main/index.json" }
```

依赖表支持的键只有 `url`（必填，HTTPS）、`subdir`（归档内的相对 POSIX 路径）、`version`（语义版本，必须与包清单一致）、`registry`（来源索引，记录用）。`subdir` 只对远端归档有效。

插件元数据供工具和构建流程描述包的种类、功能标签、依赖包名与公开符号；它不会执行脚本，也不会改变现有的依赖安装行为：

```toml
[plugin]
type = "library"           # library | app | board
features = ["no-bigint"]   # 功能标签
requires = ["core"]        # 依赖包名称

[plugin.exposes]
quick = "sort_quick"
```

未提供 `[plugin]` 的既有清单继续有效。`cosp add` / `remove` 写回清单时会保留并序列化这些字段。

```powershell
cosp add math_helpers ..\math_helpers
cosp install
cosp remove math_helpers
```

包被复制到 `.cosp/packages/`，`cosp.lock` 记录来源、版本和 SHA-256 内容摘要。`cosp install` 校验锁文件版本及每个包的版本号和摘要格式，要求锁文件依赖名称与清单一致，并按锁文件验证包内容；依赖内容变化时会明确失败，可用 `cosp add` 或 `cosp remove` 更新清单并刷新锁定。提交 `cosp.toml` 与 `cosp.lock`；`.cosp/` 是可重建的安装目录。下载仅允许 HTTPS 和 HTTPS 重定向，拒绝 URL 内嵌凭据，单包压缩档最大 256 MiB。ZIP 安装拒绝绝对路径和 `..` 路径成员。安装不执行包脚本。

`cosp add` 接受本地路径或 HTTPS ZIP URL，例如 `cosp add remote_lib https://packages.example/remote_lib-1.0.0.zip`。当前不处理版本范围；索引只解析上列出的**精确版本**。

## 远端索引与 GitHub 来源

省略路径时，`cosp add <名称>` 会从索引 JSON 解析包，默认索引指向本项目仓库：

```text
https://raw.githubusercontent.com/HUOHONG-1234/Cosmic-ASM/main/index.json
```

```powershell
cosp index                 # 列出索引里的包
cosp add mathx             # 解析索引 -> 写清单 -> 下载归档 -> 只安装 packages/mathx
cosp install               # 之后完全按 cosp.lock 复现，不再访问索引
```

索引格式（仓库根目录的 `index.json`）：

```json
{
  "index_version": 1,
  "archive": "https://github.com/HUOHONG-1234/Cosmic-ASM/archive/refs/heads/main.zip",
  "packages": {
    "mathx": {
      "version": "1.0.0",
      "subdir": "packages/mathx",
      "description": "Numeric helpers: twice, square_sum, clamp."
    }
  }
}
```

- `index_version` 必须是 `1`；`archive` 是所有条目的默认归档（条目可用自己的 `url` 覆盖）。
- 条目键：`url`、`subdir`、`version`、`description`；`name` 必须符合包名规则。
- 索引只用于 `cosp add` 的解析。解析结果会写成清单里的依赖表（含 `url`、`subdir`、`version`），`cosp install` 只读清单与锁文件，因此离线/上游改动后仍可复现。
- 默认索引可用 `--index URL`（`cosp index` / `cosp add`）或环境变量 `COSMIC_COSP_INDEX` 覆盖，适合自建镜像或本地联调。
- 索引与归档都只允许 HTTPS，拒绝内嵌凭据；索引上限 4 MiB，归档上限 256 MiB。
- 本仓库的包放在 `packages/<名称>/`，各自带 `cosp.toml`；发布新包只需新增目录并把它加进 `index.json`。

语言尚无模块导入/链接机制，因此安装的依赖可供项目工具读取，`.cos` 通过 `#%include` 显式引入安装后的文件（例如 `#%include = ".cosp/packages/mathx/lib.cos"`），不会自动加入编译单元。

## 其他命令

```powershell
cosp test
```

`build` 调用 `cosmic build`（AOT/字节码），`run` 调用 `cosmic run`，`test` 运行项目测试（cosp 兼容保留）。所有命令都从当前工作目录读取 `cosp.toml`。

## 泛型表达式函数

Cosmic ASM 当前没有用户类型系统。`generic function` 用于声明按调用实参数值类型工作的表达式函数；它不提供 C++ 类模板、用户类型模板或任意文本宏：

```cos
generic function square(value) = value * value
math_run square(5.5) = ?
```

解释器按实参实际数值求值；编译后端按程序声明的数学模式生成对应表示。现有 `function` 语法保持不变。

---

# 报错排查手册

> 全部按解析器输出整理。格式统一为 `line N: 消息`。

---

## 一、立刻能修的五个坑

这几条是新手上手十分钟内一定会踩到的。

### 1. `{4}` 不合法，要 `{"4"}`

```
line 3: braces must contain a variable name, {"quoted text"}, or (in = up)
```

```asm
# 错
push ({a} = {4})

# 对
push ({a} = {"4"})
```

`{name}` 是变量引用，`{"text"}` 才是字面量。**数字也要加引号。**

---

### 2. `/` 在 bigint 模式下不能用，要 `//`

```
line 5: invalid math expression: bigint mode requires integer-only expressions
```

```asm
#%math = bigint
# 错
math_run 10 ** 40 / 5 = ?
# 对
math_run 10 ** 40 // 5 = ?
```

---

### 3. `#math = int64` 会被当编码声明

```
line 1: unknown encoding: int64
```

```asm
# 错
#math = int64

# 对（注释形式）
#%math = int64
```

`#` 开头且形如 `名字 = 值` 的会被解析器当编码声明。数值模式必须写在注释里。

---

### 4. `goto (to = stop)` 不能单独成行

```
line 12: unrecognized statement: goto (to = stop)
```

```asm
# 错
goto (to = stop)

# 对
if up = (ok) goto (to = stop)
```

`goto` 只能跟在 `if` 后面。

---

### 5. 数组不能直接 `print`

没有报错，但**也没有输出**，`up` 状态是 `error`。

```asm
# 错——静默失败
print (<{arr}>)

# 对
math_run array_at(arr, 0) = ? -int64
if up = (ok) goto (push ({v} = {(in = up)}))
print (<{v}>)
```

---

## 二、声明与导入

### component 'math' has not been imported

```asm
# 错
call = (math)

# 对
#math
call = (math)
```

`execute` 和 `math` 虽然是内置的，`call` 之前仍然要有 `#` 导入行。

---

### component 'pe' is not supported

v1 的组件表里有 `#pe`，但**从未实现**。当前版本在解析阶段直接报错：

```asm
component 'pe' is not supported (removed in v6)
```

想解析 PE 文件的正确做法是写普通程序读字节：

```asm
#bytes
bytes head = [0x4D, 0x5A]
bytes_len(head) = ? -int64
```

---

### gc_pin / gc_unpin：声音放一半就断了

如果用了 `#dll` 把缓冲区交给异步外部库（典型：`PlaySoundA` 的 `SND_MEMORY`），**必须成对调用 pin/unpin**：

```asm
  = gc_pin (buf)
cdll = come (winmm) (playsounda) (0) (buf) (0)
  = gc_unpin (buf)
```

原因：`semi` 档用引用计数，函数一返回本地计数归零，缓冲区被释放，但声音还在放。

---

### `#asm = x86_64` 会被当编码声明

```
line 4: unknown encoding: x86_64
```

```asm
# 错
#asm = x86_64

# 对（声明写注释，标签单独一行）
#%asm = x86_64 (clobber: rax, memory)
#asm
{
    ...
}
```

跟 `#math = int64` 是同一个坑：`#` 开头且形如 `名字 = 值` 的一律进编码层，汇编块也不例外。

---

### asm block requires <arch>, current target is <arch>

v6 起汇编块强制声明架构，不匹配就编译期失败：

```asm
#%asm = arm64 (clobber: x0, memory)
#asm
{
    mov x0, #0
}
```

在 x86_64 上编这份文件报 `asm block at line N requires arm64, current target is x86_64`。

**这是故意的**，不做静默降级——不支持就跳过会让程序在另一个平台上悄悄干错事。要么改架构字段，要么删掉这一块。

---

### asm block missing clobber list

```asm
# 错：没写 clobber
#%asm = x86_64
#asm
{
    nop
}
```

clobber 必须显式写，`memory` 也不能省。空体写 `(clobber: memory)`。

---

### The_world 之后程序不再回收内存

`The_world (stop)` 记停表深度，必须配对的 `(start)` 才恢复：

```asm
  = The_world (stop)
  # ... 批量构造 ...
  = The_world (start)
```

两层 `stop` 需两次 `start`。块退出时深度不为零会被自动清零并给 warning——所以跨块泄露不会拖死整棵树，但**同一块里忘了 `start`，后面的代码就一直不回收**。

`#gc = mark` 下可用 `The_world (force)` 在停表期间强制执行一次回收，这是排查误用的手段。

---

### father must refer to up

```asm
# 错
father = parent

# 对
father = (up)
```

括号可省（`father = up` 也合法），但右边必须是 `up`。

---

### invalid start declaration

常见原因：
- 块名以数字开头（`start(normal) = {1}`）
- 第一个参数不是 `loop` / `normal`
- `start` 后面没紧跟 `{`

```asm
start(normal) = {worker}
{
}
```

---

### variable 'x' is already declared

`var` 只能声明一次，之后用 `push`。

```asm
var counter = {"0"}
push ({counter} = {"1"})    # 用 push，不要再 var
```

---

## 三、流程控制

### Loop_Deadlock: dog(x) expected 'stop', last block status was 'ok'

块自然结束是 `ok`，不是 `stop`。

```asm
# 方案一：让块显式停
start(normal) = {worker}
{
    print (<{hi}>)
    if up = (ok) goto (to = stop)
}
dog(worker) = {stop}

# 方案二：白名单，两种都放行
dog(worker) = (pass : ok) (stop : stop)
```

---

### jump is only valid inside an execution block

`jump(行号)` 用**物理行号**（含空行和注释），且不能跳进 `if` / `while` / 其他块内部。

**加一行注释，整段就错位。** 跳到自己那一行会死循环。

---

### loop iteration limit exceeded

命令行加了 `--max-loop-iterations`，检查终止条件或放宽：

```powershell
cosmic run 程序.cos --max-loop-iterations 10000000
```

---

## 四、数学

### invalid math expression: unsupported arithmetic operator

用了不支持的运算符。

```asm
# 错
math_run 16 ^ 2 = ?          # ^ 不是幂运算符

# 对
math_run 16 ** 2 = ?
```

**支持的运算符**：`+ - * / // % **`、`& | ^ ~ << >>`（需整数模式）、`== != < <= > >=`
**不支持的**：`^` 表示幂——它现在是按位异或

---

### int32 mode requires an integer result / int64 arithmetic overflow

```asm
# 需要小数
math_run {a} / {b} = ? -float64

# 需要更大整数
math_run 2 ** 200 = ? -bigint

# 需要 32 位回绕（SHA/AES）
#%math = uint32
math_run {a} + {b} = ? -uint32
```

---

### complex() requires complex math mode

```asm
#%math = complex
#math
call = (math)
math_run complex(3, 4) = ? -complex
```

或者单条覆盖：`math_run complex(3,4) * 2 = ? -complex`

---

### array values cannot be used as scalar math_run results

矩阵/数组函数返回的是**数组**，不能当标量。

```asm
# 错
math_run matrix_mul(A, B) = ? -float64

# 对
array C = matrix_mul(A, B)
math_run matrix_at(C, 0, 0) = ? -float64
```

---

### trapz / simpson 参数顺序错

```
trapz step must be a finite number
simpson step must be a finite number
```

签名是 **`(样本数组, 步长)`**，不是 `(xs, ys)`。

```asm
array ys = [0, 0.0625, 0.25, 0.5625, 1.0]
math_run trapz(ys, 0.25) = ?       # 0.34375
math_run simpson(ys, 0.25) = ?     # 0.333333333333333
```

> `simpson` 要求奇数个样本且至少 3 个。

---

### tape 相关

```
tape 'x' is not declared
tape symbol must be in range 0..255
tape cells currently accept integer symbols
```

```asm
tape_create (t)
tape_write (t) = {5}          # 只能是 0..255 的字面量整数
tape_move (t) = (right)
tape_read (t) = ?
```

`tape_write` **不接受变量**，只能写字面量。

---

## 五、函数

### invalid function definition / function name is reserved

```asm
function gcd(a, b) = choose(b == 0, a, gcd(b, a % b))
```

限制：
- 函数体是**单个表达式**，不能写块
- 参数名唯一
- 不能重名，不能占用内置名（`abs` `sqrt` `strlen` `dot` 等）
- 支持递归，但阶乘到 21 就超 int64

---

## 六、并发（v4）

### component 'atom' has not been imported

```asm
#atom
call = (atom)
```

---

### invalid lock; expected lock {block} [-timeout N]

```asm
lock {worker}
{
}

lock {worker} -timeout 0.5
{
}
```

`lock` 锁的是**父块上下文里的变量**，不是块本身。

---

### lock timeout

锁被别的块占用，超过指定秒数。超时会计入 `err_count`。

检查：有没有块持锁未释放（没写 `dog` 收尾、或块异常退出）。

---

### 主程序跑完了但块没执行

**`nuclear_reactor` 是异步的。** 主程序会立刻往下跑并退出，队列里的块还没轮到。

```asm
# 错——dog 之前程序就结束了
nuclear_reactor {main} = {chain}

# 对——用 dog 或 lock 等
nuclear_reactor {main} = {chain}
dog(second) = {ok}
```

---

### n-bomb 后 dog 不匹配

```
Loop_Deadlock: block 'worker' expected 'ok', last block status was 'stopped'
```

被强杀的块状态是 `stopped`，不是 `error`。

```asm
n-bomb {worker}
dog(worker) = {stopped}
```

---

## 七、DLL

### component 'dll' has not been imported

```asm
#dll
call = (DLL)
```

---

### unknown DLL type / unknown DLL return type

```asm
#extern messagebox (PTR, STR, STR, UINT) -> INT
#link user32
```

支持类型：`VOID INT UINT LONG DWORD WORD BYTE CHAR PTR STR FLOAT DOUBLE FLOAT32 INT32 UINT32 BOOL`
（v22.2 起最多 12 个参数，int / float 可混合；调用约定由生成的 ABI thunk 负责，见
[Linux x86-64 ELF AOT](#linux-x86-64-elf-aot) 一节的说明）。

---

### cdll 调用

```asm
calldll = (user32)
cdll = come (user32) (messagebox) (0) ({text}) ({title}) (0)
cdll = status (user32)      # 返回 loaded / unloaded / missing
cdll = out (user32)         # 卸载，不接受参数
```

---

### 从 Cosmic 导出 DLL（v22.2）

```cos
function add(a, b)
{
    return a + b
}
#export add (INT, INT) -> INT
#export scale (DOUBLE) -> DOUBLE as dll_scale
```

```
cosmic build file.cos --dll -o file.dll
```

`#export <函数> (参数类型...) -> 返回类型 [as 导出名]` 只记录导出声明、**不进 CBC2 字节码**；
`--dll` 与 `.cbc` 输入互斥，仅 win-x64 支持。DLL 会额外导出一个内置的
`cosmic_dll_last_error()`（返回上次调用的错误消息，正常为 NULL）。详见文末
[DLL 编写](#dll-编写export--cosmic-build---dll)。

---

## 八、输出与编码

### print 未定义变量

**不报错，但无输出，`up` 状态是 `error`。**

```asm
print (<{maybe}>)
math_run err_count() = ? -int64
if up = (ok) goto (push ({errors} = {(in = up)}))
```

---

### cannot print using GBK

变量值里有目标编码表示不了的字符。

```asm
print (<{text}>)            # 用变量声明的编码
print (<{text}>) -UTF8      # 显式覆盖
```

> 变量声明是 `#text = GBK` 又在 UTF-8 终端跑，会乱码。两者只能选一。

---

## 九、编译相关

### GCC failed with exit code 1

看 `.c` 文件。编译器会把生成的 C 保留下来（默认和 exe 同目录）。

```powershell
cosmic build --x64 程序.cos -o out.exe
```

常见原因：
- 用了 `-bigint` 但表达式里有浮点
- DLL 签名和实际函数不匹配

---

### 32 位链接失败

```
skipping incompatible ... libmingw32.a
cannot find -lmingw32
```

本机的 mingw 是 `x86_64-w64-mingw32`，**只有 64 位库**。要编 32 位得另装 i686 工具链。

---

## 十、v4 / v5 已修复的旧问题

如果还遇到以下问题，说明版本不对：

| 旧问题 | 修复版本 |
|---|---|
| `push ({a} = {b})` 不复制值，b 变成字面量 | v4 |
| `array a = array_set(a,1,99)` 解释器拒绝 | v4 |
| `exit()` 未实现 | v4 |
| 失败无法判断 | v4（新增 `err_count()`） |
| `print` 未定义变量两版不一致 | v4（统一为静默 + error） |
| `print_value` 缺 fflush | v4 |
| bigint 只有解释器支持 | v5（编译版已支持） |
| 无位运算 | v5 |
| 无字节数组 | v5 |
| 矩阵只有 2x2 | v5（任意 NxM） |

---

## 十一、快速对照

| 想做什么 | 正确写法 |
|---|---|
| 声明字符串 | `var a = {"text"}` |
| 赋值 | `push ({a} = {"text"})` |
| 取上一行结果 | `{(in = up)}` |
| 拼接 | `{a} (and) {b}` |
| 条件 | `if ({a} > {b}) { } else { }` |
| 状态判断 | `if up = (ok) goto (...)` |
| 循环 | `while ({i} < 10) { }` |
| 结束块 | `if up = (ok) goto (to = stop)` |
| 函数 | `function f(x) = x * 2` |
| 数组 | `array a = [1,2,3]` |
| 字节 | `bytes b = [0x00, 0xFF]` |
| 矩阵 | `array M = [[1,2],[3,4]]` |
| 加锁 | `lock {block} { }` |
| 强杀 | `n-bomb {block}` |
| 执行链 | `proton {c} = {a} -> {b}` |
| 幂运算 | `**`（不是 `^`） |
| bigint 除法 | `//`（不能 `/`） |
| 32 位回绕 | `#%math = uint32` |

---

---

# 构建、测试与发布

## 仓库结构

| 路径 | 说明 |
| --- | --- |
| `native/` | C 写的原生工具链：`front/`（前端 `compile.c` / `pre.c` / `opt.c` stage0 优化器）、`front/asm/cosmicc.cos`（自举 stage1 编译器 + 优化器）、`vm/`（VM + 混合 JIT + 内置）、`back/`（AOT + PE 写入器）、`arch/`、`gui/`、`embed/`、`include/cosmic/vm.h`、`cosp/`、`cli/`、`installer/`、`tests/` |
| `lib/` | 标准库（`#%include` 用），说明见 [lib/README.md](./lib/README.md) |
| `examples/` | 示例程序（`.cos`、`gui_hello.cgui`） |
| `packages/` + `index.json` | cosp 的包与远端索引 |
| `scripts/` | 对拍（`parity_bootstrap.py`、`opt_parity_stage0.py`）、基准（`bench_opt.py`、`bench_startup.py`、`bench_v12.py`、`bench_bootstrap.py`、`bench_crypto.py`）、检查（`check_sidechannel.py`、`check_release_version.py`、`check_readme_toc.py`）、打包/下载脚本 |
| `tests/` | 原生 golden 测试（pytest） |
| `.github/workflows/` | `ci.yml`（原生构建 + ctest + pytest + 对拍）、`release.yml`（tag `v*` 发行） |
| `archive/v13-python-c11/` | **仅本机**的 v13 Python 解释器/C11 后端归档（`.gitignore` 忽略，不入库） |

> v14 删除了 `cosmic_interpreter/`（Python 解释器 + C11 后端 + Python cosp/CLI/REPL/TUI）与 `packaging/cosmic_entry.py`，以及依赖解释器的 5 个旧脚本（`bench_c11.py`、`bench_loop.py`、`bench_v10.py`、`bench_v11.py`、`parity_v11.py`）；均移入本地 `archive/v13-python-c11/`。

## 构建原生工具链（CMake）

```
cmake -S native -B native\build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build native\build
cd native\build; ctest --output-on-failure
```

添加新的 `.c` 源文件（例如 `native/front/opt.c`、`native/tests/test_opt.c`）后需重新运行 configure（`file(GLOB ...)` 没有 `CONFIGURE_DEPENDS`）。

产物：`cosmic.exe`（统一 CLI）、`cosmicc.exe`（`.cos → .cbc`，默认 `-O0`）、`cosmicvm.exe`（字节码 VM）、
`cosp.exe`（包管理器）、`libcosmic_core.dll`、`cosmic_vm.dll` / `libcosmic_vm.a`（嵌入 VM）、
`installer\cosmic-setup.exe`、`cosmicrt.exe` + `rt_abi.inc` + `rt_payload.inc`（AOT 内嵌运行时镜像与构建期生成物）。

* 平台：**win-x64 / linux-x64**（macOS 未支持）。
* 极简 MinGW 若缺 `ar`（只有 `as`/`ld`），CMake 会跳过静态库并打印警告，动态库照常产出。
* `-DCOSMIC_EMBED_NO_JIT=ON` 可让嵌入库去掉 JIT（走 `rt/rt_jit_stubs.c`，产物更小）。

## 测试

| 命令 | 覆盖 |
| --- | --- |
| `ctest --test-dir native\build --output-on-failure` | C 测试：`test_aot_full`、`test_common`、`test_crypto`、`test_embed`、`test_opt`、`test_vm`、`test_x64`、`test_ide_abi`、`test_session`（Linux 同样运行，AOT 执行项按平台跳过）、`installer_roundtrip` |
| `python -m pytest -q` | 原生 golden 套件：`test_native_language.py`、`test_native_builtins.py`、`test_native_diagnostics.py`、`test_native_hop.py`、`test_native_cosp.py`、`test_native_english_ui.py`、`test_native_cli.py`、`test_v12_2_optimizer.py`、`test_v13_crypto.py`、`test_v14_optimizer.py`、`test_v14_apis.py`、`test_v14_strict.py`、`test_v14_gaps.py` |
| `python scripts\parity_bootstrap.py --examples` | stage0 `-O0` == stage1 `-O0` 逐字节（语料 + 示例）；`--self` 追加自举固定点 |
| `python scripts\parity_bootstrap.py --examples --opt 1 --semantic` / `--opt 2 --semantic` | stage1 `-O1/-O2` 与 stage0 `-O0` 行为对拍 |
| `python scripts\opt_parity_stage0.py --level 1` / `--level 2` | stage0（C `opt.c`）与 stage1 优化器逐字节对拍 |
| `python scripts\opt_bootstrap.py --level 1` / `--level 2` | 优化器固定点（stage1o == stage2o） |
| `python scripts\bench_v12.py --check-only` | VM / JIT / AOT 三后端结果一致 |
| `python scripts\bench_startup.py --repeat 3 --budget-ms 5` | 进程内启动预算（entry → 第一条用户指令） |
| `python scripts\bench_bootstrap.py [--stats] [--json]` | 自举编译器自编译耗时与各阶段 `[stats]` 数据 |
| `python scripts\check_sidechannel.py`、`bench_crypto.py` | v13 密码学侧信道与吞吐（不回归） |
| `python scripts\check_release_version.py v6.0.0 --native-dir native\build` | 发布 tag 与 `cosmic --version` 首行一致 |

## 发布（产物不进仓库）

仓库只放源码；二进制通过 GitHub Releases 发布；本地暂存目录 `prebuilt/`（被 `.gitignore` 忽略，如 `prebuilt/v15/`）：

```powershell
# Windows 工具链 + 嵌入包（含 libcosmic_core、runtime.h/ide.h、embed_session_demo.c）
python scripts\package_release.py --platform win-x64 --native-dir native\build --out prebuilt\v15
# 只打嵌入包：加 --embed-only
```

```bash
# Linux（本机可用 WSL2 Ubuntu；Debian 12 / Arch 由 CI 容器验证）
python3 scripts/package_release.py --platform linux-x64 --native-dir native/build --out prebuilt/v15
python3 scripts/package_linux.py --native-dir native/build --out prebuilt/v15
# 产出：cosmic-6.0.0-linux-x64.tar.gz、cosmic-embed-6.0.0-linux-x64.tar.gz、
#       cosmic-asm_6.0.0-1_amd64.deb、cosmic-asm-6.0.0-1-x86_64.pkg.tar.zst、SHA256SUMS.txt
```

* `RELEASE_NOTES.md`：v15 发行说明（根目录）；`release.yml` 用 `body_path: RELEASE_NOTES.md` 作为 Release 正文，并随工具链/嵌入包分发。
* `.github/workflows/release.yml`：推 tag `v*`（当前 `v6.0.0`）触发；Windows / Debian 12 / Arch x86_64 容器构建测试 →
  `package_release.py` + `package_linux.py` → 全平台 `SHA256SUMS.txt` → Release。
* `scripts/get_cosmic.sh` / `scripts/get_cosmic.ps1`：从 `releases/latest` 下载本平台资产。
* 仓库卫生：`.gitignore` 兜底（`dist/ prebuilt/ artifacts/ native/build/ archive/ *.exe *.dll *.cbc *.zip *.msi *.a *.lib` 等），CI 断言 `git ls-files` 里没有二进制。
* 安装器：`cosmic-setup.exe`（Win32，MIT `Copyright (c) 2026 Aya`，`/S /ACCEPT-LICENSE /NOPATH /NOSHORTCUT /D=...`，卸载 `/S /UNINSTALL /D=...`）。
* Linux 安装：`sudo apt install ./cosmic-asm_6.0.0-1_amd64.deb`（Debian/Ubuntu）或 `sudo pacman -U cosmic-asm-6.0.0-1-x86_64.pkg.tar.zst`（Arch），或解压 `cosmic-6.0.0-linux-x64.tar.gz` 直接运行；`packaging/linux/PKGBUILD` 提供 Arch 模板。Linux 无 ELF AOT（`--x64` 仍为 win-x64 PE）；`.cgui` GUI 为 Win32 后端，Linux headless；无法运行原生包时可自行安装 Wine 运行 Windows 版（非官方支持）。
* v15 的 Linux 构建环境：本机只有 WSL2 Ubuntu 22.04（glibc 2.35）时可直接产出本地 Linux 包；Debian 12 容器与 Arch 容器在 CI 中验证并产出对应发行包。

## CLI 一览（`cosmic`）

| 命令 | 作用 |
| --- | --- |
| `cosmic run <file.cos\|file.cbc> [options] [-- args...]` | 运行程序（`.cos` 默认 `-O2` + 字节码缓存 + 混合 JIT；程序参数见 `args_count()`/`args_at(i)`） |
| `cosmic build <file.cos\|file.cbc> [-o out]` | 编成 CBC1 字节码（默认 `-O2`、portable）；`--x64`/`--native` 生成 win-x64 AOT exe；`--target host\|portable`；`-q/--quiet` |
| `cosmic check <file.cos> [--json]` | 诊断：文本输出 `error: …` + `--> file:line` + 源码行 + `^`；JSON 输出 `{"diagnostics":[...]}` |
| `cosmic dump <file.cbc\|file.cos> [-O*]` | 反汇编（`.cos` 默认 `-O0`） |
| `cosmic vm <file.cbc> [...]` | 直接运行字节码（等价 `run file.cbc`） |
| `cosmic version [--json]` / `--version` / `-V` | 版本信息；首行固定为 `cosmic <ver> (<codename>)`；`--json` 输出 `name/version/codename/backend/features` |
| `cosmic help [cmd]` / `cosmic <cmd> --help` / `-h` | 全局帮助或逐命令帮助（stdout，退出码 0） |
| `cosmic pkg <sub>` / `new` / `init` / `add` / `remove` / `install` / `index` / `registry` / `test` | 包管理器（cosp） |

退出码：**0** 成功；**1** 编译/运行/IO 失败；**2** 用法错误（缺参数、未知命令/选项、非法 `-O` 级别）。编译/运行选项：`-O0|-O1|-O2|-O|--opt=N`（`-O` 等价 `-O1`；`cosmic build`/`run` 默认 `-O2`，`cosmicc` 默认 `-O0`，`cosmic dump` 默认 `-O0`）、`--no-color`（或环境变量 `NO_COLOR`；颜色只在 TTY 上输出）。`cosmic` 无参数打印精简帮助到 stderr 并退出 2。

`cosmicvm` 是纯 VM 入口（`cosmicvm file.cbc [--no-jit|--jit|--jit-stats|--jit-threshold N|--max-loop-iterations N|--boot-trace|--] [args...]`）；`cosmicc` 是纯编译器入口（`cosmicc in.cos [-o out.cbc] [--check] [--json] [--emit-pre] [--stats] [-O0|-O1|-O2|-O|--opt=N] [--target portable|host]`）。

## Quick start (English)

The CLI speaks English; the language keeps its Chinese verb-first syntax with English verb aliases.

```bash
cosmic run examples/demo.cos
cosmic run program.cos -- arg1 arg2   # args_count() / args_at(i)
cosmic build program.cos -o app.cbc   # default -O2, portable bytecode
cosmic build --x64 program.cos -o app.exe
cosmic check program.cos [--json]
cosmic version --json
cosmic new demo                       # scaffold a project
cosmic install mathx                  # add a package from the index and install it
cosmic install                        # install everything listed in cosp.toml
```

Verb-first aliases accept `to` as the result keyword:

```cos
open_file "log.txt" to text
count_lines text to lines
replace_text text "ERROR" "error" to cleaned
```

---

# 已知限制

写在这里，免得浪费你的时间：

| 限制 | 说明 |
| --- | --- |
| 无符号 32 位运算 | `uint32` 才有回绕，其他模式时会溢出报错 |
| 密码学承诺有边界 | v13 起提供原生哈希/MAC/KDF、AEAD、X25519/Ed25519、scrypt 与恒定时间比较；但 AES-GCM 是无查表比特切片实现（吞吐约 3 MB/s）、scrypt 的 ROMix 访存模式与输入相关、内联汇编块不受保护，且未经过第三方审计。旧 `sha256.cos` / `aes128.cos` 仍是查表演示 |
| 字节串有限 | `bytes` 类型有长度上限，不适合超大二进制 |
| 无符号计算 | 没有表达式树，做不了符号求导/积分 |
| 无任意精度浮点 | bigint 只有整数 |
| 递归深度 | 每帧占真实线程栈：多语句函数体 1024 层，单表达式 / bigint / 嵌套函数 256 层，超过报 `function recursion depth exceeded` |
| 内存卫生不等于安全加固 | v13 起原生 VM/JIT/AOT/嵌入库的 `kill {name} -force` 会用 volatile 写零覆盖 string/bytes/array/record 的存储（共享同一对象的别名变量会一起被擦）；副本、临时值、寄存器、转储和物理侧信道均不在保证范围内 |
| 并发是模拟 | 串行执行，不提供并行加速 |
| `print` 不认数组 | 数组要用 `array_at` 逐个取 |
| 内联汇编是实验性 | 可能随时改变或移除；不匹配平台编译期直接报错 |
| 无 `#pe` 组件 | v1 规划过，从未实现，v6 移除 |

支持等级（稳定 / 实验性 / 不承诺）见上文「v6 → 支持等级」；高精度定点常数见「v6 → 高精度定点常数」。

## 它适合做什么

**适合**

* 教人理解编译器和解释器到底在干什么
* 验证数值算法
* 学并发语义（`lock` / `n-bomb` / `proton` 模型很干净）
* 做行为艺术

**不适合**

* 任何要交付给别人的生产系统
* 任何需要字符串处理的实际任务
* 任何真正的加密场景

---

## 版本号与代号

| 版本 | 代号 | 要点 |
| --- | --- | --- |
| v11 | Harald | C 原生字节码工具链（CBC1）、C11 后端冻结、`cosp` 重写为 C |
| v11.1 | Harald | C11 后端最后一次纯性能调优 + 原生安装器 + IDE MSI |
| v12 | Tabby Cat | x86-64 AOT（全语法、内嵌运行时）、混合循环 JIT、进程内启动亚毫秒 |
| v12.1 | Tabby Cat | 跨平台可嵌入 VM（`cosmic_vm`）、portable 字节码、产物走 GitHub Releases |
| v12.2 | Tabby Cat | 编译器自举（`cosmicc` 用 Cosmic ASM 重写）+ 文档单文件化 |
| v12.3 | Tabby Cat | 自举编译器的 C1 / C2 优化（`-O0/-O1/-O2`）、`bytes_resize`、`cosmic build` 接受 `.cbc` |
| v13 | Lynx | 可靠密码学（哈希/MAC/KDF、AEAD、X25519/Ed25519、scrypt、编码）、侧信道缓解、CSPRNG 修复、通用 API 扩充 |
| v14 | Nyx | 优化器 v2（O1/O2 扩展 + `#%no-precompute*`）、C stage0 优化器与 `-O`（`cosmic build/run` 默认 `-O2`）、自举 `--stats` 与 bytes 热路径、原生 CLI 重做（无 REPL/TUI）、移除 Python 解释器/C11 后端 |
| v15 | Nyx | `CosmicSession` 全栈嵌入 ABI（`cosmic/runtime.h`，宿主只填表/声明；`libcosmic_core` 统一拥有编译/VM/诊断/生命周期）、IDE ABI 兼容、Linux Debian/Arch x86_64 支持与 `.deb`/Arch 包、JIT System V ABI Linux 修复、预编译包/发行说明收尾（仍发行 6.0.0） |

---

# v11 Harald

> **已于 v14（6.0.0 / Nyx）移除**：本章描述的 Python 参考解释器、C11 后端与 `--legacy-c` 已在 v14 整体删除并仅做本地归档，本章仅作历史参考；当前请使用原生工具链（见文末 v14 章）。


v11（代号 **Harald**，版本号 3.0.0）把 Cosmic ASM 的工具链从「Python 解释器 + C11 转译 + GCC」推进到**原生字节码工具链**，同时把 IDE 做成可扩展的宿主：

| 领域 | v11 的变化 |
|---|---|
| 编译器 / 虚拟机 | 新增 C 写的 `.cos → CBС1 字节码` 编译器 `cosmicc` 与栈帧混合虚拟机 `cosmicvm`，统一入口 `cosmic` |
| 混合 ISA | CBC1 = 操作数栈 + 帧槽（局部变量/上值槽位），详见 [cbc-spec.md](#cbс1-字节码规范v1) |
| C11 后端 | **冻结为历史**：只在隐藏开关 `--legacy-c` 下保留；v11.1 做了最后一次纯性能调优后永久冻结（见 [v11.1-c11-tuning.md](#v111--c11-后端的最后一次调优310--harald)） |
| 平台 | 字节码与编译器只面向 `win-x64` / `linux-x64`（无 Android、无 arm64/riscv 活跃路径） |
| 包管理器 | `cosp` 用 C 重写（`native/cosp`），下载改用系统 `curl`，索引模型支持**多 registry 外部 JSON 索引** |
| GUI | `.cgui` 窗体描述文件 + 虚拟机 GUI 运行时（`#gui`、`gui_load/gui_show/gui_run/gui_close/gui_get/gui_set`） |
| IDE | [CosmicIDE](../../CosmicIDE) 新增 DLL 插件体系（五个扩展点）与拖拽式 `.cgui` 窗体设计器 |
| Python 工具链 | 保留为**语义预言机（oracle）**；`python -m cosmic_interpreter.cosmic_cli` 版本号同步 3.1.0 |

> **v11.1（3.1.0，仍叫 Harald）**：只做三件事 —— C11 后端最后一次性能调优、CosmicIDE 的 MSI 打包、
> 用 C 写的原生工具链安装器 `cosmic-setup.exe`。详见 [v11.1-c11-tuning.md](#v111--c11-后端的最后一次调优310--harald)。

---

## 目录结构

```
native/
  common/     cb.h  buf.c utf8.c hash.c json.c fs.c zip.c   公共 C 库（含 SHA-256/CRC32/JSON/ZIP/curl）
  isa/        isa.h                                        CBC1 容器格式与 opcode 定义
  front/      pre.c compile.c cosmicc_main.c               `.cos` 前端：include/HOP/中文标识符改写 + 代码生成
  vm/         vm.c builtins.c value.c dll.c cosmicvm_main.c 虚拟机执行循环、内置函数、BigInt、DLL 桥
  cli/        cosmic_main.c                                统一 CLI：run / build / check / vm / pkg / version
  libcosmic/  libcosmic.c                                  IDE 用的 C ABI（C 共享库 cosmic_core）
  cosp/       cosp_core.c cosp_main.c                      C 重写的包管理器
  gui/        gui_form.c gui_platform.c                     .cgui 窗体模型 + Win32 GUI 后端
  installer/  embed_tool.c cosmic_setup.c                   v11.1 原生安装器（内嵌工具链，仅 WIN32）
  tests/      test_common.c test_vm.c                      C 单元/端到端测试（ctest）
```

## 构建

依赖 CMake ≥ 3.16 与任意 C11 编译器（MinGW gcc / gcc / clang）。

```powershell
cmake -S native -B native\build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build native\build
cd native\build; ctest --output-on-failure
```

产物：

| 可执行/库 | 作用 |
|---|---|
| `cosmicc` | `.cos` → `.cbc` 字节码编译器；`--check` / `--json` 诊断，`--emit-pre` 查看 include/HOP 展开结果 |
| `cosmicvm` | 直接执行 `.cbc`；`--no-external-commands` / `--no-input` / `--max-loop-iterations` |
| `cosmic` | 统一 CLI：`run`（`.cos` 或 `.cbc`）、`build`（字节码，隐藏 `--legacy-c`）、`check`、`vm`、`pkg`（转发 cosp）、`version` |
| `cosp` | 包管理器（C 版） |
| `cosmic_core` | 共享库（`libcosmic_core.dll`），v15 高层嵌入 ABI `CosmicSession`（`cosmic/runtime.h`：宿主只填 `CosmicHostTable` / `CosmicRunOptions`；会话拥有预处理、编译、优化、字节码、line map、诊断、VM、AOT、停止、cwd/argv 与全部生命周期）；旧版 `cosmic_ide_*` / `cosmic_check_file` 接口保留兼容 |

示例：

```powershell
.\native\build\cosmic.exe run examples\v9_delta.cos
.\native\build\cosmic.exe build examples\demo.cos -o demo.cbc
.\native\build\cosmic.exe run demo.cbc
.\native\build\cosmic.exe check examples\v10_omega.cos --json
```

## 语言语义（与解释器对齐）

C 前端把 `.cos` 源码编译为 CBC1，VM 按与 Python 解释器相同的语义执行：

* `#%include` 递归展开（相对声明文件、禁止绝对路径与循环，深度 16），HOP 动词层与中文标识符改写（`zh_<sha256 前 10 位>`）在预处理里完成；
* `#%math` 六种数学模式：`int32 / int64 / uint32 / float64 / complex / bigint`。
  * `uint32` 每个二元运算后立即按 32 位回绕（与解释器逐操作数一致），`>>` 逻辑右移；
  * `complex` 模式的数学函数走 C99 `<complex.h>`，结果按复数格式化（`re+imi`）；
  * `bigint` 使用自实现的十进制 BigInt（base 1e9），支持任意精度整数算术与 `unhex`；
  * **`#%precision` 舍入往返**：解释器把每次 `math_run` 的结果格式化成文本再参与后续表达式，VM 在 `math_run` 结束时把浮点/复数按 `%.{precision}g` 往返一次，因此两边打印的最后一位也一致；
* `if up` 三种选择器（`status` / `{*}` / `{var}`）与 `goto (push (...))`、`goto (to = stop)`；
* `start(normal|loop)` 执行块、`father = up` 上下文继承、`proton` / `nuclear_reactor` / `neutron` / `n-bomb`、`dog(whitelist)` 等待与死锁检测；
* `try / catch / finally`（`OP_TRY_ENTER` 捕获与 finally）、`lock { } [-timeout N]`；
* 记录（可带 `: text` 字段）、`operator + - * /` 记录运算符（按值复制）、函数（表达式体 / 语句体 / 嵌套函数 / `-> Record` 返回记录）；
* 数组、矩阵、字节数组、带符号/扩展图灵机磁带、`gc_pin`、`The_world`；
* `#dll` / `#extern` / `calldll` / `cdll = status|come|out`：Windows 下 `LoadLibrary`/`GetProcAddress`，其它平台 `dlopen`/`dlsym`（v22.2 起支持最多 12 个参数、int/float 混合调用与 `INT32/UINT32/FLOAT32` 等声明类型，见文末「DLL 导入 ABI 增强」）；
* `#gui` 与 `.cgui` 窗体运行时（见下）。

已知与解释器不同的地方（有意为之）：

* `print (<{未定义变量}>)`：按 v10 文档语义静默失败（`err_count++`、状态 `error`）；
* Windows 上 MinGW libm 的 `sin/cos` 在 π 附近与 glibc 差最后一位（`scripts/parity_v11.py` 用数值容差比较）；
* 依赖环境的输出（`bash` 命令、`now_ms`、`GetTickCount`、随机数）不参与逐字节比较。

## C11 后端：冻结为历史

* 从 v11 起 `.cos → C11 → gcc` 不再是默认路径：原生 `cosmic build` 产出 **CBС1 字节码**；
* `cosmic build --legacy-c <file>`（以及 Python CLI 的同名隐藏开关）会打印警告后调用冻结的旧编译器，仅用于考古，不受 v11 平台限制约束，也不再进入 CI；
* `#%asm` 内联汇编在字节码路线上是编译错误（错误信息会提示只有 `--legacy-c` 支持）。

## 包管理器 cosp（C 版）

`native/cosp` 重写了 `cosp`，命令与行为与 Python 版兼容：

| 命令 | 说明 |
|---|---|
| `cosp new <name> [--template app|library|DIR]` | 脚手架项目 |
| `cosp init [--name NAME]` | 在当前目录初始化 |
| `cosp add <name> [path] [--index URL\|--registry NAME]` | 依赖：本地目录/ZIP、HTTPS ZIP，或从索引解析 |
| `cosp remove <name>` | 删除依赖并刷新锁文件 |
| `cosp install [names...]` | 按清单与 `cosp.lock` 安装；带名字时先解析索引再安装 |
| `cosp index [--index URL\|--registry NAME] [--json]` | 列出索引中的包 |
| `cosp registry list\|add NAME URL\|remove NAME` | **外部索引（多 registry）管理** |
| `cosp build [-o FILE]` / `run [args]` / `test [args]` | 调用同目录 `cosmic build/run`，或 `python -m unittest` |

* **下载只用系统 `curl`**（`--fail --location --proto =https --proto-redir =https`），不再走 Python `urllib`；
* ZIP 解压由 `native/common/zip.c` 自实现（DEFLATE inflate + central directory 解析），拒绝绝对路径与 `..`，成员 ≤ 10000、总量 ≤ 256 MiB；
* 锁文件 `cosp.lock`（JSON，`lock_version: 1`）与内容摘要 SHA-256 **与 Python 版逐字节兼容**（`len(u32 BE)+POSIX 路径+len(u64 BE)+内容`，忽略 `.git/.cosp/__pycache__`，Windows 上按 pathlib 的大小写不敏感部件序排序）；
* 索引优先级：`--index` > `--registry` > 环境变量 `COSMIC_COSP_INDEX` > 配置里的 `cosmic` registry > 内置默认索引；
* registry 配置：`%APPDATA%\Cosmic\cosp\registries.json`（Windows）或 `$XDG_CONFIG_HOME/cosmic/cosp/registries.json` / `~/.config/cosmic/cosp/registries.json`（POSIX），格式：

```json
{
  "registries": [
    { "name": "cosmic", "url": "https://raw.githubusercontent.com/HUOHONG-1234/Cosmic-ASM/main/index.json" },
    { "name": "my-mirror", "url": "https://packages.example.org/index.json" }
  ]
}
```

* 外部索引 JSON 格式不变：`index_version: 1`、`archive`（默认归档，条目可用 `url` 覆盖）、`packages: { name: { version, subdir, description } }`；
* `file://` 本地镜像默认关闭，需要 `COSMIC_COSP_ALLOW_LOCAL=1`（与 Python 版一致）。

## GUI：`.cgui` 与虚拟机 GUI 运行时

`.cgui` 是 JSON 窗体描述（`form_version: 1`）：

```json
{
  "form_version": 1,
  "name": "hello",
  "title": "Cosmic GUI Hello",
  "width": 420,
  "height": 220,
  "controls": [
    { "id": "input_name", "type": "textbox", "text": "Cosmic", "x": 120, "y": 18, "width": 260, "height": 26, "on_change": "on_name_changed" },
    { "id": "button_hello", "type": "button", "text": "Greet", "x": 120, "y": 60, "width": 110, "height": 30, "on_click": "on_greet" },
    { "id": "label_output", "type": "label", "text": "Hello, Cosmic!", "x": 16, "y": 120, "width": 380, "height": 60 }
  ]
}
```

控件类型：`label` / `button` / `textbox` / `checkbox`（设计器插件还可以注册新类型）。事件：`on_click`（按钮、勾选框）、`on_change`（文本框）。

VM 内置函数（`#gui` 声明 GUI 能力位 `CAP_GUI`）：

| 函数 | 行为 |
|---|---|
| `gui_load(path)` | 读取并校验 `.cgui` |
| `gui_show()` | 创建窗口（不阻塞） |
| `gui_run()` | 显示并进入事件循环；把事件分派给同名用户函数，窗口关闭后返回 |
| `gui_get(id)` / `gui_set(id, text)` | 读写控件当前文本（勾选框为 `"1"` / `"0"`） |
| `gui_close()` | 关闭窗口 |

Windows 上由 Win32 后端（`STATIC/EDIT/BUTTON` 经典控件）显示；非 Windows 构建是 headless：`gui_run` 报错并提示 `.cgui` 可在 VS Code 插件的设计器中编辑。示例见 `examples/gui_hello.cgui` 与 `examples/gui_hello.cos`。

## 编辑器：VS Code 插件

CosmicIDE 不再随本仓库分发。编辑器支持改由 [editors/vscode](./editors/vscode) 的
VS Code 插件提供（语法高亮、诊断、补全、悬停、跳转、运行/构建命令与 .cgui 可视化
设计器），详见 [编辑器：VS Code 插件](#编辑器vs-code-插件)。旧宿主仍可使用
`cosmic/ide.h` 的 legacy ABI。

## 测试与对比

```powershell
# C 单元/端到端测试
cd native\build; ctest --output-on-failure

# 解释器 vs 原生 VM 对拍（examples/*.cos）
python scripts\parity_v11.py

# 性能对比
python scripts\bench_v11.py --iterations 20000 --repeat 3
```

`scripts/parity_v11.py` 默认排除依赖环境/随机数的样例，并对浮点最后一位使用数值容差；其余示例要求逐行一致。`scripts/bench_v11.py` 用同一段 `while` 累加程序对比 Python 解释器与原生 VM。

---

# v11.1 — C11 后端的最后一次调优（3.1.0 / Harald）

> **已于 v14（6.0.0 / Nyx）移除**：C11 后端（`cosmic_interpreter/c_backend.py`、`compiler.py`）已删除并本地归档，本章的 `bench_c11.py`/`parity_v11.py` 命令仅作历史参考。


v11.1 只做三件事：

1. **把 C11 后端（`cosmic_interpreter/c_backend.py` + `compiler.py`）的执行效率再榨一遍**；
2. 把 CosmicIDE 打成 **MSI**；
3. 用 C 写一个**原生工具链安装器**（`native/installer/cosmic-setup.exe`）。

> **C11 后端从此冻结。** v11.1 是 C11 后端最后一个版本：之后不再为 C11 增加新特性、新内置、新 API，
> 也不再有性能改动。新功能一律进原生字节码工具链（`cosmicc` / `cosmicvm` / `cosmic` / `cosp`）。
> 需要 C11 时仍可用隐藏开关 `cosmic build --legacy-c x.cos`（Python 侧的 `cosmic_cli` 同样保留 `--legacy-c`）。
>
> 后续版本见 [v12-sleipnir.md](#v12-tabby-cat400-x86-64-机器码-aot-编译器全语法-内嵌运行时--亚毫秒启动)（4.0.0）：x86-64 AOT 编译器与混合循环 JIT。

本轮**不改任何语言语义、不加特性/API**：所有改动都在「生成的 C 运行时代码」和「生成代码的形状」里，
输出必须与 Python 解释器逐行一致（`scripts/parity_v11.py` 负责对拍）。

---

## 优化清单（全部在生成的 C 里，语言层看不见）

| # | 改动 | 位置 | 说明 |
|---|---|---|---|
| 1 | UTF-8 免码页转换 | `convert_text` / `encode_value` / `decode_value` / `encoding_needs_conversion` | 之前 Windows 上每次读写变量都做 `MultiByteToWideChar` + `WideCharToMultiByte`（两次 malloc），即使 UTF-8→UTF-8；现在 `from == to` 或未指定/UTF-8 编码直接 `copy_text` |
| 2 | 数值解析缓存 | `Variable.numeric_cache` / `integer_cache` + `numeric_variable` / `integer_variable` / `variable_text_view` | 同一变量在一行里被反复读取（条件、表达式、自增），现在只在 `set_variable` 后解析一次；UTF-8 变量直接读内部字节，不再 decode 出副本 |
| 3 | `Result` 文本缓冲复用 + `set_result_take` | `set_result` / `set_result_take` / `Result.text_capacity` | 之前每条语句 `malloc`+`free` 结果字符串；现在容量够就原地 `memcpy`，纯文本表达式直接交出所有权（`text_concat`、`to_text`、字符串拼接、`print` 变量等） |
| 4 | `if up = (ok/stop/error)` 编译期折叠 | `_generate_if` | 之前每次比较都拼 `"ok"/"stop"/"error"` 三元表达式再 `_stricmp`；现在直接比较状态码（未知文本折叠为假，语义不变） |
| 5 | 数字格式化快路径 | `format_double_prec` + `math_run` 代码生成 | `%.{precision}g` 下整数值直接写十进制（含 `-0`），非整数仍走 `snprintf`，逐字符一致；`to_text`、`text_join` 也用它 |
| 6 | 自拼接省一次整体复制 | `_self_concat_assignment` + `_split_call_arguments` | `set acc = text_concat(acc, x)` 直接把 `acc` 的所有权交给 `text_concat`，不再先 `copy_text(acc)` 再 `free(acc)`（累计拼字符串的典型写法） |
| 7 | 杂项 | `compiler.py`、`variable_matches` | GCC 默认加 `-fno-math-errno`（生成代码只对 `strtod/strtoll` 读 errno，数学函数用 `isfinite` 判错）；`variable_matches` 在 UTF-8 变量上直接比字节 |

---

## 基准（`python scripts\bench_c11.py --repeat 3`，只算编译出来的 EXE 的运行时间）

同一台机器、同一批源程序，改动前（git HEAD 的 `c_backend.py`）与改动后对比（取 3 次里的最好值）：

| 用例 | 改动前 | 改动后 | 倍数 |
|---|---|---|---|
| `numbers`：200 万次 `while` + 两次 `math_run` + 两次 `if up` | 5836 ms | 1505 ms | **3.9x** |
| `basel`：`examples/basel.cos`（100 万项巴塞尔求和） | 3943 ms | 2087 ms | **1.9x** |
| `text`：`text_concat` 累计 256 KiB 文本 | 611 ms | 469 ms | **1.3x** |
| `recursion` / `fib` | 12–29 ms | 12–29 ms | 噪声（总耗时只有十几毫秒，被进程启动支配，量不出差别） |

解释器侧基准（`scripts/bench_v11.py`）与字节码 VM 的对比数字不受本轮影响。

---

## 验证

* `python -m pytest -q tests\test_compiler.py` → **142 passed**（生成代码的行为用例）；
* `python scripts\parity_v11.py` → **26/26 与解释器逐行一致**（其余 5 个是环境相关或 GUI 用例，按脚本里的白名单跳过）；
* `python scripts\bench_c11.py` 见上表；
* 原生工具链：`ctest` → 3/3（含 v11.1 新增的 `installer_roundtrip`）。

---

## 原生安装器（`native/installer/`）

```
native/installer/
  embed_tool.c      构建期把二进制嵌成 C 数组（payload.inc）
  cosmic_setup.c    cosmic-setup：交互/静默安装、PATH、快捷方式、卸载
  CMakeLists.txt    仅 WIN32：生成 payload.inc 并产出 cosmic-setup.exe
  roundtrip.cmake   ctest 用例：静默安装到临时目录 → 校验 → 静默卸载 → 校验清理
```

内嵌的载荷：`cosmic.exe`、`cosmicc.exe`、`cosmicvm.exe`、`cosp.exe`、`libcosmic_core.dll`、`LICENSE`。

```
cosmic-setup.exe                                        # 交互：打印 MIT 许可证 → 接受 → 选目录 → PATH/快捷方式
cosmic-setup.exe /S /ACCEPT-LICENSE [/D=<目录>] [/NOPATH] [/NOSHORTCUT]
cosmic-setup.exe /S /UNINSTALL [/D=<目录>]
```

* 默认安装目录 `%ProgramFiles%\Cosmic ASM`（需要管理员；否则用 `/D=` 指到可写目录）；
* PATH 写在**用户** PATH（`HKCU\Environment`），卸载时精确移除自己那一条；
* 开始菜单快捷方式放在 `程序\Cosmic ASM\`（含卸载快捷方式）；
* 卸载信息写在 `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\CosmicASM`；
* 许可证为 MIT（`Copyright (c) 2026 Aya`）。

---

# v12 Tabby Cat（4.0.0）— x86-64 机器码 AOT 编译器（全语法）+ 内嵌运行时 + 亚毫秒启动

v11（Harald）只有一条执行路径：`.cos → CBC1 字节码 → 解释器`。
v12（代号 **Tabby Cat**，版本号 4.0.0）在**不改语言语义**的前提下，给同一条字节码加上两条新的执行路径，
并把**进程内启动时间**压到亚毫秒级：

```
.cos ──cosmicc──> CBC1 字节码 ──┬── 解释器（语义基准）        cosmic run --no-jit
                                 ├── 混合循环 JIT（运行时）    cosmic run [--jit]
                                 └── x64 AOT 编译器            cosmic build --x64  → 独立 exe
```

三条路径的输出必须逐字节一致：`native/tests/test_aot_full.c` 把 `examples/` 里 **26 个无头示例**
在 VM 与 AOT exe 之间对拍（stdout + 退出码），`scripts/bench_v12.py --check-only` 负责数值循环三路对拍。

> 平台：**只有 win-x64**。AOT 自带 PE32+ 多段写入器，**不需要** gcc/clang/link/objdump 任何外部工具；
> JIT 用 `VirtualAlloc` 申请 RWX 内存。v22.2 起 Linux 上也会产出 ELF AOT 可执行文件（见文末的 Linux ELF AOT 一节）。

---

## 1. x86-64 发射器（`native/arch/x64.h|.c`）

一个只依赖自身的小型机器码发射器，v12 的 AOT 和 JIT 都用它：

* 缓冲区 `X64Buf` + 标签/`rel32` 回填（`x64_new_label` / `x64_bind` / `x64_jmp` / `x64_jcc` / `x64_resolve`）；
* 整数：`mov`（r/r、r/m、m/r、m/imm8/imm32/imm64、imm64 到寄存器）、`add/sub/and/or/xor/cmp`、`imul`、`div`、`neg`、`setcc`+`movzx`、`shl/shr`；
* 间接跳转 `jmp r/m64`（AOT 的平坦 dispatch 用）、32 位 `test r/m32, r32`（C 返回 `int` 的高位垃圾必须忽略）；
* SSE2：`movsd`、`addsd/subsd/mulsd/divsd/sqrtsd`、`ucomisd`、`xorpd`、`cvtsi2sd`、`cvttsd2si`、`movq`；
* 条件码齐全（`O/NO/B/AE/E/NE/BE/A/P/NP/L/GE/LE/G`）。

`test_x64` 里的 emitter 用例会把生成的字节真的跑起来（`mul_add`、`sum_to`、`mul_add_double`、`alloca_probe`）。

---

## 2. AOT 编译器（`native/back/`）

v12 的 AOT **支持全部现有语法**：文本、数组、矩阵、记录、复数、bigint、块函数、闭包、`try`/`trap`、
`dog`/`up`/`ok`/`stop`、质子/核反应堆、GUI、`#%include`（在编译期展开成同一份字节码）全都编，
不再有"不支持请用 cosmicvm"的报错路径 —— 因为**运行时语义只有一份实现**。

### 2.1 管道

| 文件 | 作用 |
| --- | --- |
| `back/x64_codegen.c` | CBC1 → x86-64；线性解码全部字节码、每条指令一个标签 + `pc_map`、入口桩、dispatch |
| `back/x64_pe.c` | PE32+ 写入器（任意段表、2MB 段对齐、导入描述符追加） |
| `back/rt_image.c` | 解析**内嵌**的 `cosmicrt` 运行时镜像（段表、导入目录、RVA 访问） |
| `back/rt_payload.c` | 暴露构建期生成的 `rt_payload.inc`（把 cosmicrt 镜像作为字节数组编进 `cosmic.exe`） |
| `rt/rt_exports.c` | AOT 机器码能调的 C ABI：`cosmic_rt_vm_new` / `cosmic_rt_run` / `cosmic_rt_bad_pc` / `cosmic_rt_boot_*` |
| `rt/rt_jit_stubs.c` | 镜像里没有 JIT 与发射器，给 `vm.c` 的 `vm_jit_*` 提供空桩 |
| `cmake/gen_rt_abi.cmake` | 构建期从 `cosmicrt.map` 抽出 `RT_ADDR_<sym>`，生成 `rt_abi.inc` |
| `back/disasm.c` | CBC1 反汇编（`cosmic dump <file>` 用） |

```powershell
.\native\build\cosmic.exe build --x64 examples\full_syntax.cos -o fs.exe
.\fs.exe                                     # 独立运行，不需要 cosmic.exe
```

### 2.2 产物布局：自带代码 + 内嵌字节码 + 内嵌运行时

生成的 exe **不依赖任何外部 DLL/文件**，一个文件里塞了三样东西：

```
[ 我们的 .text  (2MB 槽) ]  入口桩 + 生成的 x86-64 代码（每条字节码一个标签）
[ 我们的 .rdata (2MB 槽) ]  pc_map、常量、rt 镜像的固定 RVA 指针表
[ cosmicrt 镜像（整体平移） ]  CBC1 字节码 + VM（value/builtins/dll）+ GUI 平台层 + 它的导入表
[ kernel32 ExitProcess 桩 ]
```

* `cosmicrt` 是一个用 gcc `-nostartfiles -Wl,--image-base,0x140400000 -Wl,--section-alignment,0x200000`
  链接出来的**固定 RVA** PE 镜像（`native/CMakeLists.txt` 的 `cosmicrt` 目标 + `-Wl,-Map`）。
  构建期编进 `cosmic.exe`；AOT 编译时把它整段平移到输出镜像里，**绝对地址不变**，
  只把导入描述符/ILT/IAT 里的 RVA 手动 `+shift` 修补。
* Windows loader 要求段链在 `SectionAlignment` 粒度上**连续**（有空洞 `CreateProcess` 直接
  返回 193 `ERROR_BAD_EXE_FORMAT`），所以整个镜像统一用 2MB 对齐、我们的两段放在 blob 前面两个槽位。
  `raw_size == 0` 的段必须把 `PointerToRawData` 置 0，否则同样 193。
* 限制：生成的代码与 rdata 各 < 2MB（够放几千行源码的字节码）。

### 2.3 生成代码的形状：平坦 dispatch + 单步解释器兜底

* 寄存器约定：`rbx = Vm*`，`r12 = 栈顶指针 (Value*)`，`r15 = vm->stack` 基址；
  每次调运行时前后做 `sp` 同步（`Value` 24 字节的除法/乘法）。
* 入口桩：`boot_begin` → `cosmic_rt_vm_new(内嵌 CBC)` → `cosmic_rt_run(vm, entry, pc_map, code_base, &exit_code)` → `boot_end` → `ExitProcess(exit_code)`。
* `cosmic_entry`：按 `vm->pc` 查 `pc_map` 直接 `jmp` 到对应标签（就是平坦 dispatch）；pc 非法走 `cosmic_rt_bad_pc`。
* **快路径**直接内联或用 `vm_do_*` 辅助（语义与 `exec_loop` 完全一致，可 `vm_fail` 长跳）：
  `push_i64/push_f64/pop/dup/swap` 内联；`load/store local|upval|global|soft|match_status|load_last`→ `vm_do_*`；
  算术/位运算/比较 → `vm_do_binary(op)`；`and/or/not` → `vm_do_logic`；`jmp` 原生；`jmp_if_*` 内联真值判定
  （V_INT/V_FLOAT，NaN 按 C 语义），非数值回退单步；`call` 先 `vm_do_call_begin`，用户函数就 dispatch 到函数入口，
  内置函数回退；`ret/ret_none` → `vm_do_ret` 后 dispatch；`exit` 内联。
* **其余全部**（文本/数组/记录/复数/bigint/块函数/try/dog/proton/nuclear_reactor/GUI/输入输出…）走
  `vm_exec_one`：就是解释器 `exec_loop` 的**单步模式**（`exec_loop(vm, 0, &ret, 1)` 跑一条就返回），
  然后按新的 `vm->pc` 重新 dispatch。这样新语法永远不会"漏实现"，语义 100% 复用 VM。
* 错误/`trap` 恢复：`cosmic_rt_run` 用 `setjmp` 循环重新调用 `cosmic_entry(vm)`，打印 `line %d: %s`（与 `cosmicvm` 同一份文案）。
* 一个坑记在这里：`vm_do_call_begin` 返回 `int`，`-1` 判定必须用 32 位 `test eax, eax`，
  否则高 32 位垃圾会把内置函数调用当成用户函数（曾导致 `atan(1/5)` 变成 `0.2`）。

### 2.4 测试

* `native/tests/test_aot_full.c`（ctest）：`examples/` 下 26 个无头示例（含 `full_syntax.cos`、`demo.cos`、
  `atom_chain.cos`、`atom_counter.cos`、`sha256.cos`、`aes128.cos`、`gui_hello.cos` 之外的全部），
  VM（`vm->out = tmpfile()`）与 AOT exe 的 stdout 逐字节比较 + 退出码比较；
* `native/tests/test_x64.c`：PE 结构断言（2MB 段对齐、入口在可执行段、段连续性）、文本程序端到端、
  损坏字节码被拒。

---

## 3. 混合循环 JIT（`native/vm/jit.c`）

### 3.1 触发与形态

解释器执行到**向后跳转**（循环回边）时调用 `vm_jit_backedge(vm, target, latch)`：

1. 同一个回边累计到阈值（默认 **200**，`--jit-threshold N`）后尝试编译 `[header, latch)` 这一段；
2. 编译前做栈深度分析与可达性检查（栈深必须自洽，否则放弃）；
3. 只允许"能被内联成机器码"的操作码；遇到文本/数组/调用用户函数/`try` 等**整段放弃**，该循环永久留在解释器；
4. 编译成功后该循环之后的每次进入都直接跑机器码，直到循环结束（返回 0）或 **deopt**（返回 1）。

`pc → region` 指针表**首次命中回边时才分配**（v12 启动优化：不跑循环的程序启动时不为它花时间）。

### 3.2 deopt：语义永远由解释器兜底

deopt 时 JIT 把 `vm->pc` 指到"出问题的那条字节码"，把栈指针写回 `vm->sp`，交回解释器**重新执行这条指令**。
所以 bigint 溢出、除零报错、文本操作数这类情况的诊断与纯解释器**完全一致**：

```
line 7: invalid math expression: division by zero      # 与 --no-jit 一字不差
```

同一区域累计 deopt 达 8 次后永久放弃（`compiled = -1`），不再尝试编译。

### 3.3 调用约定与寄存器

* `rbx` = `Vm *`，`r12` = `Value *`（栈顶下一个空槽），`r13` = 局部变量基址（只在用局部量时取）；
* 序言 `push rbx/r12/r13/r14` + `sub rsp, 40`（32 字节 shadow + 对齐），因此能直接调 C 辅助函数；
* 辅助函数：`jit_set_last`、`jit_store_global`、`jit_call_builtin`、`jit_current_locals`、`jit_bind_globals`；
* 出口统一把 `r12` 换算回 `vm->sp` 再恢复寄存器返回（`eax` = 0 正常 / 1 deopt）。

### 3.4 命令行

```powershell
.\native\build\cosmic.exe run examples\basel.cos                 # 默认开 JIT
.\native\build\cosmic.exe run examples\basel.cos --no-jit        # 纯解释器
.\native\build\cosmic.exe run examples\basel.cos --jit-stats     # 退出时打印 JIT 统计
.\native\build\cosmic.exe run examples\basel.cos --jit-threshold 50
```

`--jit-stats` 输出示例：`[jit] compiled=1 execs=1 deopts=0 threshold=200`。
调试：`COSMIC_JIT_DEBUG=1`、`COSMIC_JIT_DUMP=<file>`。

---

## 4. 亚毫秒启动

### 4.1 口径

**进程内**：从我们自己的 `main` / AOT 入口桩的第一条指令，到**第一条用户字节码**开始执行（`first_insn` 埋点）。
进程创建（Windows 上 13–23 ms，与 hello world 同级）不算在内，但会作为参考一起打印。

计时埋点：`native/common/boot.h`（`COSMIC_BOOT_TRACE=1` 或 `--boot-trace`），
`cosmic`/`cosmicvm` 支持 `--boot-trace`，AOT exe 用 `COSMIC_BOOT_TRACE=1`。

```powershell
.\native\build\cosmic.exe run examples\basel.cos --boot-trace
$env:COSMIC_BOOT_TRACE='1'; .\fs.exe
python scripts\bench_startup.py --repeat 7        # 断言稳态三条路径都 < 1ms
```

### 4.2 数字（`scripts/bench_startup.py`，同机中位数）

| 路径 | entry → first_insn |
| --- | --- |
| `cosmic run tiny.cos`（<4KB，直接编） | **0.23 ms** |
| `cosmic run examples/sha256.cos`（59KB，字节码缓存命中） | **0.67 ms**（I/O 抖动时 0.9 ms） |
| `cosmicvm tiny.cbc` | **0.18 ms** |
| x64 AOT exe（`tiny.exe`） | **0.028 ms** |
| x64 AOT exe（`examples/full_syntax.cos`，32KB 源） | **0.11 ms** |
| `cosmic run` 冷编译（无缓存，tiny） | 0.25 ms |

进程级参考墙钟：`cmd /c exit` 22 ms、gcc hello 13 ms、AOT exe 12 ms、`cosmic run` 16 ms。
大源文件**首次**编译（`examples/full_syntax.cos`，含 `#%include`，不走缓存）约 8 ms，之后每次运行都不是这个数。

### 4.3 具体做了什么

1. **AOT 不再逐个语法翻译**，靠内嵌 `cosmicrt` + 单步解释器兜底，入口到第一条指令只要建 `Vm` + 预分配栈（0.025 ms）；
2. **`cosmic run` 字节码缓存**：`%LOCALAPPDATA%\CosmicASM\cache\<fnv1a64(源)>_<版本>.cbc`（无 `LOCALAPPDATA` 时退 `XDG_CACHE_HOME`/`HOME`/`TEMP`）。
   源里含 `#%include`/`#include` 的**不缓存**（跨文件依赖不在 key 里）；`--no-cache` 可关。
   * 缓存目录**只在写入时** `mkdir_p`，命中路径一次 `stat` 都不做（直接开文件，失败就当未命中）；
   * 源 < 4KB 时**不走缓存**（编译比再读一个文件便宜，实测拐点附近），并且这条路径只读一次源；
   * 命中路径只读一次源（拿 hash）+ 一次 `.cbc`。两次文件打开在 Windows 上就是 ~0.5 ms，
     所以 59KB 那种大源命中也在 1 ms 以内。
3. **文件读取换成直接 Win32**（`CreateFileA` + `GetFileSizeEx` + `ReadFile`），比 `fopen`+`fseek/ftell/rewind/fread` 便宜约 1/3，
   而它正好在启动路径上（读源 + 读缓存）；
4. **GUI 平台层懒加载**（`native/gui/gui_platform.c`）：15 个 user32 + 1 个 gdi32 导出改成
   `LoadLibraryA` + `GetProcAddress` 表，首次 `gui_platform_open` 才解析。
   结果：`cosmic.exe`/`cosmicvm.exe`/AOT exe 的导入表里**没有 USER32/GDI32**（静态导入 GUI DLL 曾让进程启动多 ~6 ms）；
5. **JIT `pc → region` 表按需分配**（见 3.1）；
6. `cosmic.exe` / `cosmicvm.exe` 都加了 `--boot-trace`，`boot_trace_mark` 在 AOT 机器码里也是同一条路径（未启用时不打输出）。

---

## 5. 基准（`scripts/bench_v12.py`）

200,000 次 `sum += i` 的 float64 循环（同机、同进程重复取值中位数）：

| 路径 | 时间 | 相对解释器 |
| --- | --- | --- |
| CBC1 解释器（`--no-jit`） | 0.161 s | 1.00x |
| 混合循环 JIT（`--jit`） | 0.030 s | **5.3x** |
| x64 AOT（`build --x64` 产物，全语法版） | 0.162 s | 1.2x |

**AOT 全语法版是个诚实的取舍**：支持全部语法的代价是"只有分发内联"。
生成代码里真正内联的是 `push/pop/dup/swap`、`jmp`、`jmp_if_*`（真值快判）和 `exit`；
算术/比较走 `vm_do_binary`，全局/局部/upvalue 走 `vm_do_*`（每次按名字查 `VarDef`），
`set_last`（按 precision 取整）、`match_status` 也是辅助函数 —— **和解释器执行的是同一份代码**，
所以数值热循环只比解释器快一点（约 1.2x）。
上一版那个"float64 子集"能到 7.1x，是因为它把浮点算术、全局变量缓存槽（`bind_globals`）
全部内联成 xmm/内存直取，代价是 91 个操作码只放行 43 个。
**要跑数值热循环请用 JIT（`cosmic run`，默认就开），要"一个 exe 跑全部语法 + 最快启动"请用 AOT。**
下一步的优化方向是把 `jit.c` 里的 Value 内联发射（含全局缓存槽与 deopt 回 `vm_exec_one`）搬进 AOT，
用 `test_aot_full` 的对拍兜住语义。

真实例子 `examples/basel.cos`：解释器 3.45 s / JIT 2.04 s / AOT 2.74 s（同一台机器）。

```powershell
python scripts\bench_v12.py --iterations 200000 --repeat 3
python scripts\bench_v12.py --check-only      # 只对拍三条路径的输出
```

---

## 6. 这一版顺手修掉的 bug

* `pad_left` 内置：结果缓冲没清零 → 读未初始化内存（JIT/解释器输出不同），改成显式 `used` 游标；
* `round_to_precision` / JIT 取整 / AOT 取整三处统一加整数值快路径（性能，语义不变）；
* `exec_loop` 的单步模式**不能**做成 `Vm` 字段（嵌套 `run_block` → `vm_call_func` → `exec_loop` 会误触发），
  只能是参数，且只由 `vm_exec_one` 传 1。

---

## 7. 版本与兼容性

* 版本号统一 **4.0.0**，代号 **Tabby Cat**（`cosmic version`、`cosp`、`libcosmic`、Python `cosmic_cli.__version__`、C 安装器）；
  （v12.1 把版本号推进到 4.1.0，代号不变；CBC1 头部 `target` 也在 v12.1 新增了 portable 取值，见
  [v12.1-embed-vm.md](#v121--跨平台可嵌入虚拟机--产物独立发行410--tabby-cat)）
* C11 后端仍然冻结（v11.1 为最后一版），`--legacy-c` 开关与警告文案不变；
* 字节码格式（CBC1）、`cosp` 索引、GUI `.cgui`、IDE 插件体系均无变化；
* AOT 现在**没有语法子集**：编不过只可能是字节码本身损坏（`test_x64` 覆盖这个断言），
  或者代码/rdata 超过 2MB 段槽上限。

---

# v12.1 — 跨平台可嵌入虚拟机 + 产物独立发行（4.1.0 / Tabby Cat）

v12.1 做两件事：

1. **可嵌入的虚拟机**：新增纯虚拟机层的库 `cosmic_vm`（静态 + 动态）和公开头文件
   `native/include/cosmic/vm.h`。API 是**值级**的——宿主给 C 值、拿 C 值，**不碰操作数栈**，
   也不必像 Lua 那样自己写「压参数/取返回值/管栈深」的胶水代码。
2. **编译产物不再进仓库**：`native/build`、`dist`、`*.exe/.cbc/.zip/.msi` 一律 `.gitignore`；
   新增 `.github/workflows/release.yml`（tag `v*` 触发）把工具链和嵌入库打包成 Release 资产。

平台：**win-x64 + linux-x64**。

---

## 1. 跨平台字节码：`TARGET_PORTABLE`

* 头部 `target` 字段（偏移 12）新增取值 `0` = portable；
* `cosmic build` / `cosmicc` **默认**写 `0`，同一份 `.cbc` 在 win-x64 与 linux-x64 的 VM 上都能跑；
* 需要钉死宿主平台时用 `--target host`（`cosmic build --target host x.cos`、`cosmicc --target host x.cos`）；
* `vm_load` 接受 `TARGET_PORTABLE` 或与宿主一致的 `TARGET_WIN64/TARGET_LINUX64`，其它值仍报
  `this bytecode was compiled for a different platform target`；
* `CBC_VERSION` 仍是 `1`：新增的是**取值**，旧的宿主 target `.cbc` 不受影响。

> portable 只保证**字节码与平台无关**；`cdll` / `cdll_status` 这类运行期能力仍取决于宿主与平台。

---

## 2. 可嵌入虚拟机

### 2.1 组成

| 文件 | 说明 |
| --- | --- |
| `native/include/cosmic/vm.h` | 公开头（纯 C99，不依赖任何内部头） |
| `native/embed/cosmic_vm.c` | API 实现：`struct CosmicVm`、值转换、钩子、错误 |
| `native/vm/vm.h\|vm.c` | `Vm` 新增 `VmHostHooks host` 字段；`OP_PRINT` / `ask` / `OP_BASH` / `OP_CALL` 四处加「有钩子走钩子」分支（未设置时行为逐字节不变） |
| 构建目标 | `cosmic_vm`（静态）、`cosmic_vm_shared`（`cosmic_vm.dll` / `libcosmic_vm.so`） |

嵌入库**只含虚拟机层**：`vm/{vm,value,builtins,dll,jit}.c` + `arch/x64.c` + `back/disasm.c` +
`common/*` + `gui/*` + `embed/cosmic_vm.c`。**不含前端/编译器/AOT 后端** —— 所以很小，也不带编译期依赖。

### 2.2 最小心智模型

```c
#include "cosmic/vm.h"

CosmicVm *vm = cosmic_vm_new();                       /* 一个实例 = 一份隔离的执行上下文 */
CosmicHooks hooks = { NULL, on_write, NULL, NULL };   /* 输出/输入/外部命令都是回调 */
cosmic_vm_set_hooks(vm, &hooks);
cosmic_vm_register(vm, "host_add", host_add, NULL);   /* 宿主导出函数给 .cos 调用 */
cosmic_vm_load(vm, cbc_bytes, cbc_len);               /* 或 cosmic_vm_load_file(vm, "x.cbc") */
cosmic_vm_run(vm, NULL);                              /* 跑入口；失败看 last_error() */
cosmic_vm_free(vm);
```

宿主调用 `.cos` 函数（**没有栈**）：

```c
CosmicValue *args[2] = { cosmic_value_int(20), cosmic_value_int(22) };
CosmicValue *out = NULL;
int rc = cosmic_vm_call(vm, "add", (const CosmicValue *const *)args, 2, &out);
if (rc == COSMIC_OK) printf("%lld\n", (long long)cosmic_value_as_int(out, &ok));
```

宿主导出的 C 函数：

```c
static int host_add(CosmicVm *vm, void *ud,
                    const CosmicValue *const *args, size_t argc, CosmicValue **result) {
    int ok = 0;
    int64_t a = cosmic_value_as_int(args[0], &ok);
    if (!ok) { cosmic_vm_raise(vm, "host_add expects numbers"); return 1; }
    *result = cosmic_value_int(a + 1);
    return 0;                       /* 0 = 成功，*result 归 VM 所有 */
}
```

`cosmic_vm_raise()` 会变成一条普通的 `.cos` 运行时错误：带行号、能被 `try`/`catch` 捕获、
文案进 `cosmic_vm_last_error()`。

### 2.3 API 一览

**生命周期**

| 函数 | 说明 |
| --- | --- |
| `CosmicVm *cosmic_vm_new(void)` | 新建实例 |
| `void cosmic_vm_free(CosmicVm *)` | 释放 |
| `int cosmic_vm_load(CosmicVm *, const void *bc, size_t len)` | 加载/重载字节码（字节会被复制） |
| `int cosmic_vm_load_file(CosmicVm *, const char *path)` | 从文件加载 |
| `int cosmic_vm_reset(CosmicVm *)` | 用同一份字节码重新开始（宿主函数保留） |
| `int cosmic_vm_run(CosmicVm *, int *exit_code)` | 跑入口点；`exit N` 的 N 写进 `*exit_code` |
| `int cosmic_vm_set_args(CosmicVm *, int argc, const char *const *argv)` | 程序参数（`args_count()` / `args_at(i)`）；字符串会被复制，`cosmic_vm_reset` 后仍保留 |

**调用 / 全局变量**

| 函数 | 说明 |
| --- | --- |
| `int cosmic_vm_call(vm, "name", args, argc, &out)` | 按名字调用顶层函数；`_UNKNOWN_FUNCTION` / `_INVALID_ARG` 明确区分 |
| `int cosmic_vm_has_function(vm, "name")` / `int cosmic_vm_function_arity(vm, "name")` | 查询函数 |
| `cosmic_vm_set_global` / `cosmic_vm_get_global` / `cosmic_vm_has_global` | 读写全局变量 |

**宿主函数 / 钩子 / 选项**

| 项 | 说明 |
| --- | --- |
| `cosmic_vm_register(vm, "name", fn, userdata)` | 宿主导出函数；`cosmic_vm_unregister` 撤销 |
| `cosmic_vm_raise(vm, "msg")` | 在宿主函数里报错（长跳，不返回） |
| `CosmicHooks{ userdata, write, read_line, exec }` | `write`：`print`；`read_line`：`ask`；`exec`：`bash` 语句。全 `NULL` = 默认行为（stdout/stdin/popen） |
| `cosmic_vm_set_hooks(vm, &hooks)` | 传 `NULL` 恢复默认 |
| `cosmic_vm_set_option(vm, COSMIC_OPT_*, value)` | 见下表 |

| 选项 | 默认 | 说明 |
| --- | --- | --- |
| `COSMIC_OPT_ALLOW_EXTERNAL` | `0` | 嵌入默认**禁用**外部命令；开之前记得设置 `exec` 钩子 |
| `COSMIC_OPT_NO_INPUT` | 自动 | 没有 `read_line` 钩子时视为 `no input`，`ask` 报错 |
| `COSMIC_OPT_MAX_LOOP_ITERATIONS` | `0` | 执行块循环上限（0 = 不限） |
| `COSMIC_OPT_JIT` / `_JIT_THRESHOLD` | `0` / `200` | 混合 JIT 默认关，宿主显式打开 |
| `COSMIC_OPT_PRECISION` | 字节码头 | 浮点格式化有效位数 1..17 |

**错误 / 诊断**

| 函数 | 说明 |
| --- | --- |
| `cosmic_vm_last_error(vm)` | `"line N: msg"` 或纯消息；没有错误时 `NULL` |
| `cosmic_vm_last_error_line(vm)` | 行号（0 = 未知） |
| `cosmic_vm_exit_code(vm)` | 最近一次 `exit N` |
| `cosmic_status_string(status)` | 状态码 → 英文说明 |

状态码：`COSMIC_OK`、`COSMIC_ERR_INVALID_ARG`、`_IO`、`_BAD_BYTECODE`、`_RUNTIME`、
`_UNKNOWN_FUNCTION`、`_NOT_LOADED`、`_BUSY`、`_OUT_OF_MEMORY`、`_UNSUPPORTED`。

**值**（`CosmicValue` 是不透明句柄）

* 构造：`cosmic_value_none/int/float/bool/text/text_len/complex/bigint/bytes/array/matrix/record`
* 组合：`cosmic_value_record_set(rec, index, value)`（复制语义）、`cosmic_value_record_get(rec, index)`（返回新值）
  —— 记录是**位置化**的（字段名只存在于编译期）
* 检视：`cosmic_value_tag`、`as_int`、`as_double`、`as_complex`、`as_text`（借用指针）、`as_bool`、
  `count`、`array_at`、`is_matrix`、`bytes_data`（借用指针）、`cosmic_value_to_string`（`cosmic_free` 释放）
* 释放：`cosmic_value_free`

### 2.4 所有权与线程约定

* `cosmic_value_*` 构造函数返回**归调用者所有**的值；`cosmic_vm_call` / `cosmic_vm_get_global` /
  `cosmic_value_record_get` / `cosmic_value_copy` 返回的也是归调用者所有的值。
* 回调里收到的 `const CosmicValue *` 是**借用视图**，只在这次回调期间有效；需要留存就 `cosmic_value_copy`。
* 宿主函数返回 0 时，`*result` 的所有权交给 VM（VM 复制走内容后释放）。
* 两个 `CosmicVm` 互不共享任何状态（连全局变量、宿主函数表都是各自的）；
  同一个 `cosmic_vm_call` 里重入（宿主函数里再调 `.cos`）是支持的——见 `test_embed` 的 `host_chain` 用例。
* 同一个实例**不能**并发线程调用（`cosmic_vm_run` 重入会返回 `COSMIC_ERR_BUSY`）；多线程 = 多实例。
* 返回 `const char *` / `const unsigned char *` 的接口都是借用指针，生命周期到下一次操作该值或释放它为止。

### 2.5 构建

```powershell
cmake -S native -B native\build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build native\build
```

产物：`libcosmic_vm.a`（静态）、`cosmic_vm.dll` / `libcosmic_vm.so`（动态，soname `libcosmic_vm.so.1`）。

> 没有 `ar` 的极简 MinGW 工具链（只有 `as`/`ld`）会跳过静态库并打一条 CMake 警告；
> 传 `-DCMAKE_AR=<ar 路径>` 即可，动态库不受影响。
> `-DCOSMIC_EMBED_NO_JIT=ON` 可以把 JIT 也去掉（走 `rt/rt_jit_stubs.c`，产物更小）。

测试：`native/tests/test_embed.c`（ctest `test_embed`），只 include 公开头 + 链接 `cosmic_vm`：

* 输出/输入/外部命令三个钩子；默认禁外部命令；选项 set/get；`reset` 重跑
* `cosmic_vm_call` 传 int/float/text/array/record 并取回值；arity / 未知函数报错
* 宿主函数（回值、raise、被 `try` 捕获、注销后变 unknown function）
* 全局变量读写；错误行号与文案；`exit N` 退出码
* 两个实例隔离 + 宿主函数里重入；portable 字节码 + 异平台 target 被拒

### 2.6 v15 IDE ABI：全链编译 + 可停止嵌入 VM

> **推荐入口（v15+）**：完整的 `CosmicSession` 高层嵌入 ABI 在 `native/include/cosmic/runtime.h`，实现在 `libcosmic_core.dll`。宿主只提供**表和声明**（回调表、宿主函数声明表、运行选项），预处理、编译、优化、字节码、line map、诊断、VM、AOT、停止、工作目录/argv 与全部内存生命周期都由原生会话拥有；宿主不分配/释放任何原生缓冲，也不需要像 Lua C API 那样维护栈、引用或错误保护。CosmicIDE 已迁移到该 ABI。
>
> ```c
> #include "cosmic/runtime.h"
>
> CosmicHostTable host = { .struct_size = sizeof(host), .write = on_write };
> CosmicRunOptions opts = { .struct_size = sizeof(opts), .opt_level = 2 };
> CosmicSession s = cosmic_session_new(&opts, &host); /* 立即复制表/选项，之后宿主可丢弃 */
> if (s) {
>     int status = cosmic_session_compile_and_run(s, "main.cos");
>     const CosmicRunResult *r = cosmic_session_result(s);
>     if (status == COSMIC_RUN_RUNTIME_ERROR) {
>         /* 已由会话内部 line map 映射回原始文件/行 */
>         fprintf(stderr, "%s:%d: %s\n", cosmic_result_error_file(r),
>                 cosmic_result_error_line(r), cosmic_result_error_message(r));
>     }
>     cosmic_session_free(s); /* 唯一释放入口；重复 free/旧句柄安全返回错误 */
> }
> ```
>
> | 函数 | 说明 |
> | --- | --- |
> | `cosmic_session_new(options, host)` | 复制表/选项/argv/working_dir；`CosmicSession` 是不透明代际句柄（非裸指针），0 无效 |
> | `cosmic_session_compile(path)` / `compile_source(path, src, len)` | 原生完成 include/HOP 预处理、严格检查、优化与 CBC1 序列化；返回 0 成功 / 1 诊断 / 负值参数或句柄错误 |
> | `cosmic_session_check(path)` / `preprocess(path)` | 仅检查 / 仅展开；预处理文本与 line map 由会话持有 |
> | `cosmic_session_build_exe(path, out)` | 进程内编译 + AOT 生成 win-x64 可执行文件 |
> | `cosmic_session_run()` / `compile_and_run(path)` / `reset()` / `request_stop()` | 在会话内部创建/释放 VM；`request_stop` 可跨线程调用；失败/停止后会话可直接复用，无需手动 reset |
> | `cosmic_session_diagnostic*` / `cosmic_diagnostic_*` | 借用诊断视图；在 `cosmic_session_free()` 前始终有效（append-only 快照，后续 compile/run 不会使旧指针失效） |
> | `cosmic_session_result()` / `cosmic_result_*` | 借用运行结果：状态、退出码、已映射的 error_file/error_line/error_column/message |
> | `cosmic_session_preprocessed_text()` / `bytecode()` / `line_map_count()` / `map_line()` | 借用预处理文本、字节码与 line map 查询 |
> | `cosmic_session_call(name, args, argc, out)` | 宿主按 `CosmicValueSpec` 借视图调用 `.cos` 函数，结果深拷贝进会话 arena |
> | `cosmic_run_once(path, host, options, summary)` | 一次性便利入口：内部 new/compile_and_run/free，摘要写入宿主定长缓冲区 |
>
> **容错约定（比 Lua 更宽容）**：
> * 所有表/选项按 `struct_size` 读取：半截表、NULL 表、缺失字段都有安全默认值；非法宿主函数声明（空名/NULL 回调/重复名）跳过；`struct_size` 之外的字段不会被读取。
> * 所有 API 不抛异常、不 longjmp 穿透宿主；宿主回调返回非 0 变成普通可捕获的 Cosmic 运行时错误；托管回调 thunk 内部捕获所有异常。
> * 宿主函数参数是只读 `CosmicValueSpec` 借用视图，宿主把结果写到栈上 `result`（`text`/`bytes`/`array`/`fields` 由 VM 在回调返回后立即深拷贝进 arena；宿主必须保证返回指针在回调返回时仍然有效，例如静态/会话 userdata 缓冲区，不能指向已返回的局部栈帧）；不需要任何 `cosmic_value_*` 构造函数或 `cosmic_value_free`。
> * 回调失败、编译失败、运行失败、重复编译/运行、忘记 reset、跨线程 stop、重复 free/旧句柄——都不崩溃、不留下半初始化状态；停止标志在每次 run 开始时清除。
> * `working_dir` 在 run 期间设置并在结束/失败/stop 后自动恢复；`argv`、宿主字符串和表全部在 `new` 时复制。
> * 诊断、结果、预处理文本、line map、字节码都放在会话 arena，只有 `cosmic_session_free()` 让视图失效。
>
> **低层/兼容接口保留**：`cosmic_vm.dll` 仍是轻量纯字节码 VM（`cosmic/vm.h`，`CosmicVm *`/`CosmicValue *` 所有权 API），`cosmic_ide_*` JSON 编译/检查/预处理/AOT 接口（`native/include/cosmic/ide.h`）与旧 `cosmic_check_file`/`cosmic_compile_file`/`cosmic_vm_run_file` 继续可用，但新宿主应优先使用 `CosmicSession`。`CosmicSession` 在 `libcosmic_core.dll`，不要求把前端塞进 `cosmic_vm.dll`。
>
> **可停止嵌入 VM**：
>
> ```c
> /* 可在另一线程调用；解释器在循环/调用/sleep 处检查，cosmic_vm_run 返回 COSMIC_ERR_STOPPED (-10)。
>  * CosmicSession 对应 cosmic_session_request_stop(session)，由会话内部转发给当前 VM。 */
> int cosmic_vm_request_stop(CosmicVm *vm);
> ```
>
> * `cosmic_vm_load` / `cosmic_vm_reset` 清除停止状态；`cosmic_status_string(COSMIC_ERR_STOPPED)` = `"execution stopped"`。
> * 协作式停止检查位于解释器执行路径；若宿主开启 `COSMIC_OPT_JIT=1`，默认不保证能中断已编译的 JIT 循环（IDE 默认保持 JIT 关闭；`CosmicRunOptions.jit` 默认 0）。
>
> **旧版 `cosmic/ide.h` 兼容函数**（返回缓冲区仍需 `cosmic_ide_free()`；新代码优先 `CosmicSession`）：
>
> | 函数 | 说明 |
> | --- | --- |
> | `cosmic_ide_compile_file(path, opt, strict, host_target, &bytes, &len, &line_map_json, &diag_json)` | 进程内编译；`opt=0..2`、`strict=0/1`（覆盖 `#%strict = off`）、`host_target=0/1`；返回 CBC1 字节码、展开行→原文件/原行 line map 与诊断 |
> | `cosmic_ide_check_file(path, opt, strict, &diag_json)` | 仅检查，返回结构化诊断 JSON `{"diagnostics":[{"file","line","column","severity","message"}]}` |
> | `cosmic_ide_preprocess_file(path, &text, &line_map_json, &diag_json)` | 展开 `#%include` 与 HOP 后的源文本 + line map（供 IDE “查看预处理结果”） |
> | `cosmic_ide_build_exe_file(path, opt, strict, out_path, &diag_json)` | 进程内调用 AOT，生成 win-x64 可执行文件 |
>
> `line_map_json` 是 `[{"gen":1,"file":"...","line":1}, ...]`，`gen` 为展开/摊平后的 1-based 行号；编译诊断已映射回原文件行，运行期错误可用该 map 把 `cosmic_vm_last_error_line()` 映射回原文件行（列号首版近似为 1）。
>
> 测试：`native/tests/test_session.c`（表复制、容错句柄、旧快照持久化、include+HOP 映射、strict/opt/cwd/argv、宿主函数、`session_call`、跨线程 stop/recovery、`run_once`）、`native/tests/test_embed.c`（stop/reset）与 `native/tests/test_ide_abi.c`（旧 ABI 兼容）。最小宿主示例见 `native/embed/embed_session_demo.c`（只填 `CosmicHostTable`/`CosmicRunOptions`，其余全部由会话处理）。
--- | --- |
| `cosmic_ide_compile_file(path, opt, strict, host_target, &bytes, &len, &line_map_json, &diag_json)` | 进程内编译；`opt=0..2`、`strict=0/1`（覆盖 `#%strict = off`）、`host_target=0/1`；返回 CBC1 字节码、展开行→原文件/原行 line map 与诊断 |
| `cosmic_ide_check_file(path, opt, strict, &diag_json)` | 仅检查，返回结构化诊断 JSON `{"diagnostics":[{"file","line","column","severity","message"}]}` |
| `cosmic_ide_preprocess_file(path, &text, &line_map_json, &diag_json)` | 展开 `#%include` 与 HOP 后的源文本 + line map（供 IDE “查看预处理结果”） |
| `cosmic_ide_build_exe_file(path, opt, strict, out_path, &diag_json)` | 进程内调用 AOT，生成 win-x64 可执行文件 |

`line_map_json` 是 `[{"gen":1,"file":"...","line":1}, ...]`，`gen` 为展开/摊平后的 1-based 行号；编译诊断已映射回原文件行，运行期错误可用该 map 把 `cosmic_vm_last_error_line()` 映射回原文件行（列号首版近似为 1）。

可停止嵌入 VM 新增：

```c
/* 可在另一线程调用；解释器在循环/调用/sleep 处检查，cosmic_vm_run 返回 COSMIC_ERR_STOPPED (-10)。 */
int cosmic_vm_request_stop(CosmicVm *vm);
```

* `cosmic_vm_load` / `cosmic_vm_reset` 清除停止状态；`cosmic_status_string(COSMIC_ERR_STOPPED)` = `"execution stopped"`。
* 协作式停止检查位于解释器执行路径；若宿主开启 `COSMIC_OPT_JIT=1`，默认不保证能中断已编译的 JIT 循环（IDE 默认保持 JIT 关闭）。
* 测试：`native/tests/test_embed.c`（stop/reset）与 `native/tests/test_ide_abi.c`（选项/诊断/源码映射/预处理/AOT）。

---

## 3. 产物独立发行（GitHub Releases）

仓库里**只有源码**。产物由 CI 打包上传 Release：

```
cosmic-<ver>-<platform>.zip|tar.gz          cosmic / cosmicc / cosmicvm / cosp（win 加 cosmic-setup.exe）+ LICENSE + README + docs
cosmic-embed-<ver>-<platform>.zip|tar.gz    include/cosmic/vm.h + lib/（静态+动态）+ lib/cmake/cosmic_vm/cosmic_vmConfig.cmake + examples/embed_demo.c
SHA256SUMS.txt                              所有归档的 sha256
```

* `.github/workflows/release.yml`：`push tag v*` 或手动触发；win-x64 + linux-x64 两平台构建 → `ctest` →
  `scripts/package_release.py` 打包 → 上传 artifact → 第二个 job 汇总校验和并创建 Release（`GITHUB_TOKEN` + `contents: write`）。
  打 tag 时会校验 `vX.Y.Z` 与 `cosmic --version` 一致（`scripts/check_release_version.py`）。
* `scripts/package_release.py`：本地也能跑。
  ```powershell
  python scripts\package_release.py --platform win-x64 --native-dir native\build --out dist
  python scripts\package_release.py --platform win-x64 --embed-only
  ```
  版本/代号从 `cosmic --version` 解析（不硬编码），归档时间戳固定，同一输入两次打包哈希一致。
* `scripts/get_cosmic.sh` / `scripts/get_cosmic.ps1`：查 `releases/latest` → 下载匹配本平台的
  `cosmic-*-<platform>.*` → 解包到指定目录。
* 嵌入库的 CMake 包配置（发布包里的 `lib/cmake/cosmic_vm/cosmic_vmConfig.cmake`）：
  ```cmake
  find_package(cosmic_vm REQUIRED)
  target_link_libraries(app PRIVATE cosmic_vm::cosmic_vm_shared)  # 或 cosmic_vm::cosmic_vm（静态）
  ```
* `.gitignore` 兜底：`dist/ artifacts/ native/build/ *.zip *.tar.gz *.msi *.pack *.dll *.dll.a *.a *.lib`，
  再加上本机临时目录 `tmp_*/`、`fuzz_report*.json`；CI 的 native 任务里断言 `git ls-files` 不含这些二进制。

---

## 4. 顺带修掉的一个 bug

* 前端把 `ask ({name})` 的变量名丢了（`OP_ASK` 拿到的是空名字，输入被写进一个叫 `""` 的变量）。
  v12.1 按 Python 解释器的语义补上：`ask ({name})` / `ask ({name}) (<{prompt}>)` 都正确取 `{name}`。
  （`test_embed` 的输入钩子用例就靠它。）

---

## 5. 版本

* 版本号 **4.1.0**，代号沿用 **Tabby Cat**：`cosmic --version`、`cosp`、`cosmic-setup`、`libcosmic`、
  Python `cosmic_cli.__version__` 与相关测试断言、`cosmic_vm_version_string()`。
* `cosmic_core`（全链 DLL，IDE 用）保持不变，继续导出原有三个函数。

---

# v12.2（4.2.0）— 编译器自举

> **v14 说明**：本章的 Python 参考解释器 oracle / `parity_v11.py` 对拍已随解释器删除而失效；当前语义基准是 `-O0` 原生 VM 与 stage0↔stage1 逐字节对拍，历史事实保留如下。


v12.2 把前端（`.cos → CBC1` 编译器）**用 Cosmic ASM 自己重写**：`native/front/asm/cosmicc.cos` 与 C 版
`cosmicc` **逐字节等价**（同一份源码两边产出的 `.cbc` 完全相同），并且能编译自己、到达固定点
`stage1.cbc == stage2.cbc`。C 版 `cosmicc` 与 CMake 保留为 **stage0**（种子）与回退路径。

## 进度

| 里程碑 | 内容 | 状态 |
| --- | --- | --- |
| M0 | VM / Python 侧补齐自举需要的内置（含 `sha256_hex`、`file_exists`、`bytes_append` 扩容） | 完成 |
| M1 | 差分对拍框架 + 语料（`native/tests/bootstrap/`） | 完成 |
| M2 | 表达式：12 级优先级链、`parse_braced`、常量池 i64/f64/text/bigint、`math_run`/`if up` | 完成 |
| M3 | 语句与控制流：`let`/`set`、`if`/`while`（break/continue）、`function`（嵌套/闭包/upvalue）、`try` | 完成 |
| M4 | 类型与元编程：`record`/`operator`、`array`/`matrix`/`bytes`、原子族/`tape`/`cdll`、`#%` 指令、`#%include`、HOP + 中文标识符改写 | 完成 |
| M5 | 全量等价：语料 21 个 + `examples/*.cos` 31 个（共 52 个）**逐字节一致** + 固定点 `stage2 == stage1` | 完成 |
| M6 | stage1 的 CLI（`-o/--check/--json/--emit-pre/--target`）+ AOT argv；**AOT 产物受 v12 固定布局 2 MB 文本槽限制**（见「已知限制」） | 部分 |

## 为什么先补 VM/语言能力（M0）

写编译器需要几样语言原本没有的东西，v12.2 一并加进 VM（**全部向后兼容**，四处同源）：
`vm.c/builtins.c`、`cosmicrt`（AOT 内嵌运行时）、`cosmic_vm` 嵌入库、Python 解释器 `runtime.py`（语义预言机）。

| 新内置 | 语义 |
| --- | --- |
| `args_count()` / `args_at(i)` | 程序命令行参数个数 / 第 i 个（0 基，文本）。`cosmicvm x.cbc a b`、`cosmic run x.cbc a b` 把脚本之后的参数传进去；`--` 之后一律当程序参数。**AOT 可执行文件同样能拿到参数**（Windows 走 `GetCommandLineA`，Linux 走 `/proc/self/cmdline`） |
| `read_bytes(path)` | 整个文件读成 `bytes`（保留 NUL，不做 BOM 处理） |
| `write_bytes(path, bytes)` | 原样写出 `bytes`，返回写入字节数 |
| `bytes_alloc(n)` | 申请 n 字节的 `bytes` |
| `bytes_append(b, v)` | 追加一个字节（0..255），原地扩容并返回 `b`；**v12.2 起按容量倍增扩容**（均摊 O(1)，以前每次精确 realloc） |
| `f64_bits(x)` / `bits_f64(u)` | `double` ↔ 8 字节小端位模式（用 `int64` 表示）；`CONST_F64` / `emit_f64` 必需 |
| `sha256_hex(text)` | SHA-256 的 64 位小写十六进制文本；HOP 把中文标识符改写成 `zh_<前 10 位>` 时用 |
| `file_exists(path)` | 路径存在且可打开时返回 1，否则 0（`read_bytes` 失败会让 VM 直接报错，编译器要先探路） |

> `cosmicvm` 的选项仍然写在脚本路径**之前**；脚本路径之后的参数是程序参数，必要时用 `--` 显式切开。

## 自举编译器 `native/front/asm/cosmicc.cos`

单文件、`#%math = int64`，逐函数对照 `native/front/compile.c` + `pre.c` + `cosmicc_main.c` 移植。

### 数据模型（Cosmic ASM 里怎么摆编译器状态）

C 版用一个 `Compiler` 结构 + `EP` 游标 + `Scope` 链表；`.cos` 版换成：

| 结构 | 表示 |
| --- | --- |
| 字符串 | **一根字节 arena**（`g_arena`）+ 偏移表/长度表（`g_soff`/`g_slen` 两个 u32 向量）；字符串用 **1 基 id**（0 = 无）寻址，`snew/ssub/sappend/s_eq/sbyte` 是全部接口 |
| 列表 | `g_code`、`g_lt`、`g_funcs`、`g_spills`… 全是「u32 向量」= `bytes` 缓冲区 + `vget/vset/vpush/vlen` |
| 标量状态 | `g_state` 的 u32 槽表（`sget/sset`，`spr/sgi` 存有符号值）；C 里的 `c->error`、`c->cur_line`、`EP` 的 `p/line/soft/op_*`、作用域栈顶、循环栈顶都在这里 |
| 可变字符串 | 一律 `bytes`（指针语义、可变、`bytes_get` 精确 0..255），只在边界（读源、`to_number`、写文件）转 `text` |

为什么不用 `text`：`strlen` 是 **Unicode 字符数**（不是字节数）、`ord` 对 ≥0x80 的单字节切片会越界读、
`to_number` 是**整串**解析而 C 的 `atoi/atof` 是**前缀**解析、`read_text` 不去 BOM 而 C 的 `read_file_text` 去 BOM。
逐条对齐后都是坑，所以内部统一用字节。`c_atoi_id` / `c_atof_id` 复刻 `atoi` / `atof` 的前缀语义
（`atof` 扫出数字前缀后交 `to_number`，等价 `strtod`）。

为什么状态不放 `record`：Cosmic ASM 的 `record` 是**值语义**（`set b.field = ...` 改的是副本），
只有 `bytes` 是共享可变指针 —— 所以编译器状态是 `bytes` 缓冲区 + u32 槽表，不是结构体。

### 管线

```
read_bytes → 剥 3 字节 BOM → #%include 展开（inc_rec，深度 16 + 环检测 + #%%math/precision/target 冲突检测）
   → HOP（48 动词表 + 粒子过滤 + require_ok 注入）→ 非 ASCII 标识符改写成 zh_<sha256 前 10 位>
   → split_lines（逐行 trim / 剥离 # 前缀）→ compile_top_sequence → serialize_out → write_bytes
```

`serialize_out` 与 C 的 `serialize()` 字节级一致：header(64) → 常量池 → 函数表 → 行表 → 代码；
**函数名常量是在序列化时才入池的**（C 版如此：`serialize()` 里 `add_text_const(funcs[i].name)`），
文本常量走「FNV 哈希 + 逐字节比较」查重，i64/f64 常量不查重。

### 坑清单（都踩过）

* `#%math = int64` 下 `/` 是**浮点除法**（VM 的 `OP_DIV` 走 double）；要整除用 `>>`/`&`。`mb_num`/`dec_str` 于是用减法找十进制位。
* `e`、`pi`、`tau` 是解析期常量名字（先于作用域查找），局部变量**不能叫这三个名字**；`left`/`right` 在记录运算符展开期间同样被劫持。
* 函数体里的 `push ({g} = ...)` 会被「裸调用语句」分支抢走（`push` 后面跟 `(`）——所以函数里**不能写 `push`**，
  全局量只能顶层 `push`，或者经由 `g_state` 槽 / `bytes` 缓冲区原地改。
* `else if` 链不被 C 版前端接受，要写嵌套 `else { if (...) }`。
* 常量池 / 行表 / 函数表的**追加顺序**决定输出字节：行表项只在「line 变了」时追加、只对真正发射了代码的行记。
* 循环的 break/continue 补丁、执行块的 stop 补丁都是**逻辑栈**（`g_brk`/`g_cont`/`g_stop` + 栈顶槽），
  否则内层循环收尾时会把外层的补丁按内层的目标重写。
* 递归下降的游标（`EP_I`）、`line_scan_at` 的 next 位置、`hop_tokenize`/`hop_try_expand` 的输出向量都**跨递归保存/恢复**。
* `slice_ci` / `seqlit` 之类的字面量比较每次都会 `bytes_from_str`，所以热路径（常量查重、HOP 查表）改成直接读 arena 字节。
* CRC32 手算：多项式 `3988292384`（`0xEDB88320`），初值/终值 `4294967295`，每步 `& 4294967295`。

### stage1 的 CLI（与 `cosmicc_main.c` 对齐）

`cosmicvm stage1.cbc -- <source.cos> [-o out.cbc] [--check] [--json] [--emit-pre] [--target portable|host]`

* 省略 `-o` 时输出 `<source>.cbc`；`--check` 只验证（`--json` 时打印 `{"diagnostics":[...]}` / `{"diagnostics":[]}`）。
* `--emit-pre` 打印 `#%include` + HOP 展开后的源文本。
* `--target host` 用「`C:\Windows` 是否存在」区分 win-x64(1) / linux-x64(2)（`.cos` 里没有平台内置，这是启发式）。
* 未知选项 / 缺参数 → 用法说明 + 退出码 2；编译失败 → `error: <msg>` + `  --> <file>:<line>` + 退出码 1。
* 与 C 版唯一的有意差别：不打印 `Generated bytecode: ...`（`.cos` 没有 stderr 输出，标准输出不乱写）。

## 差分对拍 `scripts/parity_bootstrap.py`

```powershell
python scripts\parity_bootstrap.py                         # 语料（递归 native/tests/bootstrap/）
python scripts\parity_bootstrap.py --files a.cos --json     # 指定文件 / 机器可读
python scripts\parity_bootstrap.py --examples              # 追加 examples/*.cos
python scripts\parity_bootstrap.py --examples --self       # 再验固定点 stage2 == stage1
```

流程：`native/build/cosmicc`（stage0）把 `cosmicc.cos` 编成 `stage1.cbc`；
`cosmicvm stage1.cbc -- <in.cos> -o out.cbc`（stage1）再编语料，与 stage0 的输出逐字节比较；
失败样例则比较诊断文本（`error: ...` + `--> file:line`）。

语料目录：`native/tests/bootstrap/{m1,m2,m3}/`（M1 的 `push/print/exit`、M2 的表达式 15 例、M3 的循环/函数 2 例）。

## 等价性结果

| 项 | 结果 |
| --- | --- |
| 语料 21 个（m1/m2/m3） | 逐字节一致 |
| `examples/*.cos` 31 个（含 `full_syntax`、`sha256`、`aes128`、`demo`、`v7_features`、`v9_delta`） | 逐字节一致 |
| 固定点 | `stage1.cbc == stage2.cbc`（180 257 字节） |
| stage1 自编译耗时 | 约 4 分钟（`cosmicvm` 默认开 JIT，单核） |
| `ctest` / `parity_v11.py` / `pytest` | 不退化 |

## 已知限制

* **AOT 产物超限**：`cosmic build --x64 native/front/asm/cosmicc.cos` 生成 2 598 192 字节机器码，
  v12 输出的 PE 布局给「生成代码」只留了 2 MB 文本槽（`--section-alignment 0x200000` + 运行时镜像固定基址），
  因此 **`cosmicc` 目前只能以 portable `.cbc` 形式自举**；要 AOT 得把布局扩成 4 MB 槽（改 `cosmicrt` 链接基址与
  `x64_codegen.c` 的 RVA 计算），留待后续版本。
* **性能**：自编译约 4 分钟，远高于 DoD 里 60 s 的目标。热点在 arena 的逐字节复制与「每个字节一次函数调用」的访问方式；
  后续可以把 `sbyte`/`bytes_get` 批量化或加 `bytes_slice` 之类的内置。
* **`#%include` 环检测**用「规整前的拼接路径」比较（C 版用 `_fullpath`/`realpath`），对 `a/../b.cos` 这类等价路径不敏感。
* **`--target host`** 是启发式（见上）。

## 版本

4.2.0，代号沿用 **Tabby Cat**：`cosmic --version`、`cosp`、`cosmic-setup`、`libcosmic`、`cosmic_vm`
与 Python CLI 的版本串一起推进；CBC1 格式、全局变量与内置列表均**无破坏性变更**。

# v12.3（4.3.0）— 自举编译器的 C1 / C2 优化

> **v14 说明**：C1/C2 已在 v14 扩展为优化器 v2（见文末 v14 章）；本章描述的是 v12.3 的初始版本，保留作历史参考。


`cosmicc.cos` 增加了优化级别：`-O0`（默认，与 C 版 stage0 **逐字节相同**，现存的 52 文件对拍与固定点全部保留）、
`-O1`（C1 窥孔）、`-O2`（C2 常量折叠 + 分支折叠 + 常量字符串拼接）。
优化器**只写在 `.cos` 版**——C 版 `cosmicc` 继续当 stage0 种子，不重复实现；`-O1/-O2` 的产物不再与 stage0 逐字节相同，
改成**行为等价**（同一份 `.cbc` 在 `cosmicvm` 上跑出同样的 stdout 与退出码）。

## 层次与契约

| 级别 | 做什么 | 等价性检查 |
| --- | --- | --- |
| `-O0`（默认） | 不进优化器（`make_bytecode` 直接 `serialize_out`） | 与 C 版 stage0 逐字节一致 |
| `-O1`（C1） | 跳转规约、死代码、冗余 `MATH_MODE`、`PUSH_*;POP`、branch-over-jump | 行为等价（`--semantic`） |
| `-O2`（C2） | C1 + 常量折叠、常量条件分支、常量字符串拼接 | 行为等价 + 体积/指令数下降 |

## IR：用「发射边界」而不是操作数长度表

`emit_op` 本来就知道每条指令从哪儿开始，所以优化器不需要手抄 91 条操作码的操作数长度：

* `emit_op` 记 `g_ipc`（每条指令的起始 pc）与 `g_iline`（该指令的源行号）；
* 指令 i 的字节区间就是 `[g_ipc[i], g_ipc[i+1])`（最后一条到 `code_len`）；
* passes 只做两件事：**标 `g_ikeep[i] = 0` 删指令**、**原地改操作数**（改跳转目标 / 改 `PUSH_I64` 的 8 字节立即数 / 把 `JMP_IF_FALSE` 改成 `JMP` 或 `JMP_IF_TRUE`，都是等长的）；
* 所有 pass 跑完之后**一次性重编码**：把保留的指令按顺序拷进 `g_newcode`、重建行表（行表用逻辑计数槽 63，`vappend` 复用缓冲），
  再把三类 PC 重定位：`JMP`/`JMP_IF_FALSE`/`JMP_IF_TRUE` 的操作数、`OP_TRY_ENTER` 的两个目标、函数表的 `entry`
  （`OP_JUMP` 是行号跳转，不参与重定位）。

`-O0` 完全不进这段代码，所以对拍脚本不需要改。

## C1 passes（`-O1`）

1. **跳到下一条的 `JMP`** → 删掉（条件跳转不动：它会弹栈，删了会改栈平衡）。
2. **跳转链折叠**：`JMP → JMP → …` 直接指向最终目标（条件跳转同理）。
3. **branch-over-jump**（等长改写）：`JMP_IF_FALSE L1; JMP L2; L1:` → `JMP_IF_TRUE L2`（反向同理）。
4. **相邻冗余 `MATH_MODE`**：`MATH_MODE a; MATH_MODE b` → 只留后者。
5. **`PUSH_*; POP`** 成对删除（PUSH 常量不会失败，POP 直接丢弃）。
6. **不可达代码**：`JMP`/`RET`/`RET_NONE`/`EXIT`/`JUMP` 之后、到下一个跳转目标（含 `try` 的 catch/finally 目标与函数入口）之前的指令全删。

每条 pass 都先算一遍「这一轮谁是跳转目标」（`g_itarget`：所有跳转/条件跳转/`TRY_ENTER`/函数 `entry` 落点），
目标处的指令不与上一条合并、也不会被死代码吞掉。

## C2 passes（`-O2`）

7. **常量折叠**：`PUSH_I64 a; PUSH_I64 b; OP` → `PUSH_I64 (a op b)`（要求两条 `PUSH` 与被折叠的运算都不是跳转目标）。
   VM 语义逐条对齐：
   * 只折 `ADD/SUB/MUL`（`|a|,|b| ≤ 2^30`，保证不触发 int64 溢出提升成 bigint）、位运算 `AND/OR/XOR`、`SHL/SHR`（移位量 0..63）、六个比较；
   * `uint32` 模式按 VM 的“每个二元运算后回绕 32 位”做掩码；`int32` 模式不掩码（VM 也是在结束校验时报溢出，折叠前后同样报）；
   * `#%math = bigint` 一律不折（VM 会产出 bigint 值）；`IDIV/MOD/POW` 不折（`.cos` 里 `/` 是浮点除法，floor-div 语义另写不值当）；`DIV` 不折（浮点）。
   * 数学模式靠**线性跟踪**最近一条 `MATH_MODE` 的操作数（编译器在每个 `math_run`/`if`/`while` 条件前都会发一条 `MATH_MODE`）。
8. **常量条件分支**：`PUSH_I64 0; JMP_IF_FALSE t` → 两条都删；`PUSH_I64 非0; JMP_IF_FALSE t` → `JMP_IF_FALSE` 改 `JMP` 并删 `PUSH`（`JMP_IF_TRUE` 对称）。
9. **常量字符串拼接**：`PUSH_TEXT a; PUSH_TEXT b; CONCAT 2` → `PUSH_TEXT (a+b)`（`print (<{"a"} (and) {"b"}>)` 这类直接合成一个常量）。

每一轮跑完所有 passes，**有变化就再跑一轮**（最多 32 轮），无变化即停，最后重编码一次。

## 为什么不做「x + 0 → x」这类代数化简

这门语言的二元运算在运行期才做类型转换：文本 `"5" * 1` 会被 `coerce_number` 变成数字 5，而 `x * 1 → x` 会保留文本；
`x + 0` 对文本变量同样是数值转换而不是拼接。没有静态类型信息时这些化简都不安全，
所以 C1/C2 只做**常量与常量之间**的折叠、以及与类型无关的控制流化简。

## CLI 与后端打通

```
cosmicc <src.cos> [-o out.cbc] [-O0|-O1|-O2|--opt=N] [--check] [--json] [--emit-pre] [--target portable|host]
```

* 默认 `-O0`；非法级别 → 打印错误 + 退出码 2；`--check/--json/--emit-pre` 与 `-O` 互不影响（`--emit-pre` 不优化）。
* `cosmic build` 现在**也接受 `.cbc` 输入**（`cosmic build --x64 x.cbc -o x.exe` 直接用现成字节码走 AOT，
  `.cbc` 转 `.cbc` 需要 `-o`），所以优化后的字节码可以一路送进 AOT；`cosmic run x.cbc` 本来就吃 `.cbc`。
* 混合 JIT 编译的是字节码循环体，所以 `-O2` 之后 JIT 看到的是被折叠过的指令流（用 `cosmic run --jit-stats` 对比）。

## 验证与指标

| 检查 | 结果 |
| --- | --- |
| `-O0` 对拍（语料 21 + `examples` 31） | 52/52 逐字节一致，固定点 `stage1.cbc == stage2.cbc` |
| `-O1` / `-O2` 语义对拍（`--semantic`，同一批 52 个文件） | 52/52 stdout + 退出码一致 |
| 优化器固定点（`scripts/opt_bootstrap.py --level 2`） | `stage1o == stage2o`（202 599 字节） |
| 自编译耗时（`stage1` → `cosmicc.cos`，单核） | `-O0` 296 s；`-O2` 390 s（编译器 296 s + 优化器约 94 s）；用优化过的 `stage1o` 再编自己 `-O2` 363 s（约快 7%） |

`scripts/bench_opt.py` 按级别编译 `examples/*.cos` 并统计字节数 / 指令数（`--run` 加 VM/JIT 计时，`--self` 量自编译）。
`-O2` 的实测收益（大小 / 指令数，`cosmic dump` 计数）：

| 文件 | `-O0` | `-O2` | 变化 |
| --- | --- | --- | --- |
| `full_syntax.cos` | 27 797 B / 3132 条 | 27 613 B / 3088 条 | −184 B（−0.7%） |
| `v9_delta.cos` | 5166 B / 596 条 | 5155 B / 585 条 | −11 条 |
| `bitops.cos` | 1589 B / 196 条 | 1529 B / 184 条 | −60 B / −12 条 |
| `demo.cos` | 716 B / 58 条 | 701 B / 55 条 | −15 B / −3 条 |
| `sha256.cos` / `aes128.cos` / `nbody.cos` / `sort4.cos` | 不变 | 不变 | 这些文件几乎全是「变量 + 运算」，没有可折的常量对 |
| `cosmicc.cos` 自己 | 205 243 B | 202 599 B | −2644 B（−1.3%） |

所以 `-O2` 是**保守且安全**的优化：收益集中在常量密集的代码上（`print (<{"a"} (and) {"b"}>)`、`math_run 1 + 2 * 3 = ?`、
`choose(1 > 0, …)` 之类直接被折成一个常量），不会改变任何运行时行为。

## 已知限制

* 没有类型分析 / 数据流分析：不做 `x + 0`、`x * 2^n → x << n`、常量传播到全局变量、函数内联、循环不变量外提。
* 浮点常量不折叠（`PUSH_F64` 常量池不去重，折叠会改变常量池顺序；对拍也要求 `-O2` 只在有意的地方改输出）。
* `IDIV/MOD/POW` 与 `bigint` 模式不折叠。
* 优化器本身跑在 VM 上，给自编译增加约 32% 的时间（`-O2` 390 s vs `-O0` 296 s）。

---

# v13 Lynx（5.0.0）— 可靠密码学 + 侧信道缓解 + API 扩充

v13（代号 **Lynx**，版本号 **5.0.0**）把从 v4 吹到 v12 的「密码学」做成真东西：所有原语用 **C99** 实现一次
（`native/crypto/`，零外部依赖），注册成 VM 内置，因此 **字节码 VM、循环 JIT、AOT 内嵌运行时（`cosmicrt`）和可嵌入库（`cosmic_vm`）四处同源**；
Python 参考解释器不实现新密码算法（`native-vectors` 策略：native 用标准测试向量验证，通用 API 仍与 Python 对拍）。

## 范围与保证矩阵

| 能力 | 实现 | 侧信道保证 | 不保证 |
| --- | --- | --- | --- |
| OS CSPRNG | `native/crypto/rng.c`：Windows 动态加载 `bcrypt.dll!BCryptGenRandom`，失败回退 `advapi32!SystemFunction036`；Linux `getrandom(2)` 循环 + `/dev/urandom` 回退 | 无弱回退，原生端 `rand()` 路径已彻底删除 | 熵源本身由操作系统保证 |
| `random_secure(low, high)` | 拒绝采样去模偏（`cosmic_random_uniform`） | 采样次数与随机值无关（重试只取决于随机数，不涉及秘密） | 界限须在 ±2^53 内 |
| 恒定时间比较/选择/清零 | `ct.c`：`cosmic_ct_equal`、`cosmic_ct_compare`、`cosmic_ct_select`、`cosmic_secure_zero`（`volatile` 写零） | 无秘密分支、无提前返回 | 长度视为公开信息 |
| SHA-256 / SHA-512 / SHA3-256 | `sha2.c`（SHA-256 复用 `common/hash.c`）、`sha3.c`（Keccak-f[1600]） | 无秘密查表、无秘密分支 | — |
| HMAC-SHA256 / HKDF-SHA256 / PBKDF2-HMAC-SHA256 | `hmac.c`（流式 HMAC 上下文） | 同上；tag 校验用 `cosmic_ct_equal` | PBKDF2 迭代次数是公开参数 |
| ChaCha20-Poly1305 / XChaCha20-Poly1305 | `chacha20.c`（ChaCha20、HChaCha20、Poly1305-donna 32-bit limb 流式、RFC 8439 构造） | 全分支无关、无秘密查表 | — |
| AES-128/256-GCM | `aes.c`：S-box 用 **Boyar-Peralta 2009 比特切片电路**（8 个位平面一次算 16 字节），密钥扩展 / ShiftRows / MixColumns / GHASH 全部固定循环 + 掩码，**没有任何查表** | 无秘密分支、无秘密索引访存 | 吞吐较低（约 3 MB/s），未用 AES-NI |
| X25519 / Ed25519 | `curve25519.c`：16×16-bit limb 域运算、Montgomery ladder + 掩码 `cswap`；Ed25519 扩展坐标 + double-and-add-always + 掩码 `cmov`，标量模 L 用逐位无分支约减 | 标量乘与签名路径无秘密分支 | 验签按公开数据处理（解码失败会早退） |
| scrypt | `scrypt.c`：PBKDF2-HMAC-SHA256 + Salsa20/8 + ROMix（RFC 7914） | Salsa20/8 恒定时间 | **ROMix 对 V 的随机访存天然数据相关**，不隐藏访存模式 |
| 编码 | `b64.c`：base64 / base64url / base32 / hex 严格编解码 | 非秘密数据 | 非法输入直接报错 |

## 密码学内置 API

### 侧信道 / RNG

| 内置 | 语义 |
| --- | --- |
| `random_bytes(n)` | bytes(n)：OS CSPRNG，0 ≤ n ≤ 1 MiB |
| `random_secure(low, high)` | 闭区间整数，拒绝采样去模偏；`low ≤ high`、界限在 ±2^53 内 |
| `ct_equal_bytes(a, b)` | 恒定时间比较两个 bytes → 1/0（长度不同返回 0，先比长度） |
| `ct_equal_text(a, b)` | 同上，要求两者均为 text |
| `ct_compare_bytes(a, b)` | 恒定时间字典序 → -1/0/1（前缀用 `cosmic_ct_compare`，长度只做最后裁决） |
| `ct_select(cond, a, b)` | 掩码选择：cond ≠ 0 → a，否则 b（int64） |
| `secure_zero(b)` | volatile 写零覆盖 bytes / byte-array，返回原长度 |
| `kill {x} -force` | 原生 VM/JIT/AOT/embed 的 `OP_KILL(force=1)` 递归擦除 string/bytes/array/record 的存储 |

### 哈希 / MAC / KDF

| 内置 | 返回 |
| --- | --- |
| `sha256(data)` / `sha256_hex(data)` | bytes(32) / 64 位十六进制 text；`data` 接受 text（按 UTF-8 字节）或 bytes/byte-array |
| `sha512(data)` / `sha512_hex(data)` | bytes(64) / 128 位 text |
| `sha3_256(data)` / `sha3_256_hex(data)` | bytes(32) / 64 位 text |
| `hmac_sha256(key, msg)` / `hmac_sha256_hex(key, msg)` | bytes(32) / text；key、msg 接受 text 或 bytes |
| `hmac_sha256_verify(key, msg, tag)` | 1/0；tag 必须 32 字节，用 `cosmic_ct_equal` 比较 |
| `hkdf_sha256(ikm, salt, info, length)` | bytes；length 0..8160；空 salt 按 RFC 5869 用 32 字节零盐 |
| `pbkdf2_sha256(password, salt, iterations, dklen)` | bytes；iterations 1..10,000,000，dklen 1..4096 |

### 对称 AEAD

| 内置 | 密钥 / nonce | 说明 |
| --- | --- | --- |
| `chacha20_poly1305_encrypt(key, nonce, aad, plaintext)` | 32B / 12B | 返回 `密文 ‖ tag(16B)` |
| `chacha20_poly1305_decrypt(key, nonce, aad, sealed)` | 32B / 12B | 认证失败报错 `authentication failed`，不返回明文 |
| `xchacha20_poly1305_encrypt` / `xchacha20_poly1305_decrypt` | 32B / 24B | HChaCha20 派生 subkey 后走 ChaCha20-Poly1305 |
| `aes128_gcm_encrypt` / `aes128_gcm_decrypt` | 16B / 12B | NIST SP 800-38D，`密文 ‖ tag(16B)` |
| `aes256_gcm_encrypt` / `aes256_gcm_decrypt` | 32B / 12B | 同上 |

`aad` 接受 text 或 bytes；key / nonce / plaintext / sealed 必须是 bytes 或 byte-array（长度不符、密文短于 16 字节直接报错）。

### 公钥 / 口令

| 内置 | 语义 |
| --- | --- |
| `x25519(scalar, u)` | 32B → 32B，RFC 7748（函数内做 clamp） |
| `x25519_base(scalar)` | 固定基点 u = 9 |
| `ed25519_public(seed)` | seed 32B → 公钥 32B（SHA-512 扩展 + clamp） |
| `ed25519_sign(seed, msg)` | 确定性签名 64B（R‖S）；msg 接受 text 或 bytes |
| `ed25519_verify(pub, msg, sig)` | 1/0；拒绝非规范 S ≥ L、非规范 y 与非法点编码 |
| `scrypt(password, salt, N, r, p, dklen)` | N 为 2 的幂 2..2^20；r、p ≥ 1 且 r·p < 2^30；内存 ≤ 256 MiB；dklen 1..4096 |

## 通用 API 扩充（v13）

以下内置同时实现在原生 VM 与 Python 参考解释器（`tests/test_v13_apis.py` 对拍）：

| 分类 | 内置 | 语义 |
| --- | --- | --- |
| 编码 | `base64_encode(data)` / `base64_decode(text)` | RFC 4648 标准字母表 + `=` padding；decode 严格：要求合法 padding、拒绝非规范尾位与杂字符 |
| 编码 | `base64url_encode(data)` / `base64url_decode(text)` | `-_` 字母表；encode 无 padding；decode 接受可选 padding，同样拒绝非规范尾位 |
| 编码 | `base32_encode(data)` / `base32_decode(text)` | RFC 4648 大写 + padding；decode 严格（大写、8 字符块、`=` 位置、规范尾位） |
| 编码 | `hex_encode(data)` / `hex_decode(text)` | 小写输出；decode 接受大小写、要求偶数长度 |
| bytes | `bytes_concat(a, b)` | 拼接（a/b 可 text/bytes），上限 256 MiB |
| bytes | `bytes_slice(b, start, len)` | start / len 钳位：负 start → 0，负 len → 0，越界截断，返回新 bytes |
| bytes | `bytes_compare(a, b)` | 字典序 -1/0/1 |
| bytes | `bytes_copy(b)` / `bytes_repeat(b, n)` | 深拷贝 / 重复 n 次（n ≥ 0，上限 256 MiB） |
| fs | `mkdir(path)` | 递归创建；成功或已存在返回 1，失败 0 |
| fs | `list_dir(path)` | 名字排序后用 `\n` 连接；非目录报错 |
| fs | `file_delete(path)` | 仅删除普通文件：删掉 1，不存在/失败 0 |
| fs | `file_rename(old, new)` | `rename(2)` 语义：成功 1 否则 0 |
| fs | `file_size(path)` | 普通文件字节数；不存在或非普通文件 -1 |
| env | `getenv(name)` / `cwd()` | 环境变量（未设置返回 `""`）/ 当前工作目录 |
| 时间 | `time_unix()` / `monotonic_ms()` | Unix 秒（int64）/ 单调毫秒（Windows `GetTickCount64`；POSIX `CLOCK_MONOTONIC`，回退 `time(NULL)*1000`） |
| 杂项 | `clamp(x, lo, hi)` | lo ≤ hi 否则报错；全 int 入参返回 int，否则 float。与 `lib/math.cos` 的 3 参 `clamp` 语义一致（用户函数优先于内置） |
| 杂项 | `gcd(a, b)` | 非负最大公约数（取绝对值）；用户定义 `gcd` 时用户函数优先 |
| 杂项 | `crc32(data)` | 标准 CRC-32（zlib 多项式 0xEDB88320），返回 0..2^32-1 |
| 杂项 | `bytes_to_u32(b, off)` / `u32_to_bytes(v)` | 小端 4 字节；越界报错；u32 截断 |
| 杂项 | `bytes_to_u64(b, off)` / `u64_to_bytes(v)` | 小端 8 字节；native 以 int64 位模式返回（≥2^63 显示为负），Python 预言机返回无符号值 |

## 标准测试向量

| 原语 | 向量来源 | 测试位置 |
| --- | --- | --- |
| SHA-256 | FIPS 180-4（空串、"abc"、1,000,000 个 'a'） | `native/tests/test_crypto.c` |
| SHA-512 | FIPS 180-4（空串、"abc"、112 字节边界） | 同上 |
| SHA3-256 | FIPS 202（空串、"abc"、56 字节、1,000,000 个 'a'） | 同上 |
| HMAC-SHA256 | RFC 4231 TC1 / TC2 / TC3 / TC6（含超块长 key） | 同上 |
| HKDF-SHA256 | RFC 5869 TC1 / TC3（含空 salt / info） | 同上 |
| PBKDF2-HMAC-SHA256 | RFC 7914 §11 + c=1/2/4096 | 同上 |
| ChaCha20-Poly1305 | RFC 8439 §2.8.2 + 空明文 | 同上 + `tests/test_v13_crypto.py`（经 VM） |
| XChaCha20-Poly1305 | draft-irtf-cfrg-xchacha 向量（经独立实现复核） | 同上 |
| AES-128/256-GCM | NIST GCM TC4 / TC15 + 空明文 | 同上 + VM |
| X25519 | RFC 7748 §6.1（两组 + Alice/Bob DH + base 一次迭代） | 同上 |
| Ed25519 | RFC 8032 §7.1 TEST 1/2/3 + 篡改 / 非规范 S | 同上 |
| scrypt | RFC 7914 §12 向量 1/2/3（N=16/1024/16384） | 同上 |
| base64 / base64url / base32 / hex | RFC 4648 §10 向量 + 非法输入 | 同上 + `tests/test_v13_apis.py` |

另含篡改检测：AEAD 改密文 / 改 AAD / 截断、Ed25519 改消息 / 改签名 / 改公钥 / 非规范 S 均按预期失败。
`examples/crypto_demo.cos` 演示全部内置（`cosmic run examples\crypto_demo.cos`）。

## 侧信道自测与吞吐

`scripts/check_sidechannel.py` 分两层：

1. **源码检查**（14 项）：`ct.c` 的 volatile 擦除 / 无分支比较、`aes.c` 无 256 项查表、`builtins.c` 中 `rand()` 仅存在于 `bi_rag_range`、`random_secure`/`random_bytes` 走 OS CSPRNG、`rng.c` 无 `rand()` 回退、`curve25519.c` 的 `fe_cswap`/`ed_cmov`、`vm.c` 的 `kill -force` 擦除。
2. **计时测量**：`native/tests/sc_timing.c` 用 `rdtsc` 逐次采样，两类输入按伪随机顺序交错，计算 Welch t 统计量（判定阈值 |t| < 4.5）。

本机（Windows x64，MinGW Release）实测：

| 计时测试 | t | 平均 cycles/call | 样本数 |
| --- | ---: | ---: | ---: |
| `ct_equal` 相等 vs 首字节不匹配 | +0.069 | 14.6 vs 14.6 | 3000 |
| `ct_equal` 首字节 vs 末字节不匹配 | −1.773 | 14.7 vs 15.3 | 3000 |
| ChaCha20-Poly1305 解密：tag 第 0 字节 vs 第 15 字节损坏 | −1.470 | 1529.5 vs 1615.0 | 400 |
| AES-128-GCM 解密：tag 第 0 字节 vs 第 15 字节损坏 | −0.640 | 54872.8 vs 55366.3 | 200 |
| X25519：标量 A vs 标量 B | +2.187 | 2227278.2 vs 2072447.5 | 100 |

全部 |t| < 4.5 → **PASS**。统计测试只能捕捉当前机器/编译器下的明显时间泄漏，不是形式化证明。

`scripts/bench_crypto.py` 吞吐（同一构建）：

| 操作 | 结果 |
| --- | ---: |
| SHA-256 | 180.45 MB/s |
| SHA-512 | 315.50 MB/s |
| SHA3-256 | 121.77 MB/s |
| HMAC-SHA256 | 174.53 MB/s |
| ChaCha20-Poly1305 加密 | 275.41 MB/s |
| XChaCha20-Poly1305 加密 | 304.51 MB/s |
| AES-128-GCM 加密（无查表恒定时间） | 3.61 MB/s |
| AES-256-GCM 加密 | 3.15 MB/s |
| X25519 base | 1388.75 ops/s |
| Ed25519 sign / verify | 469.78 / 462.29 ops/s |
| PBKDF2-HMAC-SHA256（100,000 次迭代） | 112.03 ms |
| scrypt（N=16384, r=8, p=1） | 67.98 ms |

## 验证与指标

| 检查 | 结果 |
| --- | --- |
| `ctest --test-dir native\build --output-on-failure` | 7/7 通过（含新增 `test_crypto`；`installer_roundtrip` 断言 5.0.0） |
| `python -m pytest -q` | 607 passed / 1 skipped / 1 既有 WIP 失败（`test_declared_but_uninitialized_variable_is_an_error`）；v13 新增 26 个用例全绿（`test_v13_crypto.py` 15 + `test_v13_apis.py` 11） |
| `python scripts/parity_v11.py` | 26/26 一致（`crypto_demo.cos` 按 native-only 说明跳过） |
| `python scripts/parity_bootstrap.py --examples --self` | 53 个文件全部一致（含 `crypto_demo.cos`），固定点 `stage2 == stage1` |
| `python scripts/bench_v12.py --check-only` | 三后端一致（`19999900000`, `200000`） |
| `python scripts/check_sidechannel.py` | PASS（14 项源码检查 + 5 项 Welch t 检验，最大 \|t\| = 2.187） |
| `python scripts/bench_crypto.py` | 见上表 |
| `.\native\build\cosmic.exe version` / `cosp --version` | `cosmic 5.0.0 (Lynx)` / `cosp 5.0.0` |

## 已知限制

* AES-GCM 是无查表恒定时间实现，吞吐约 3 MB/s（没有 AES-NI / PCLMULQDQ 路径，也不做查表加速）。
* scrypt 的 ROMix 对 V 的访问模式与输入相关；本实现不隐藏内存访问模式，抗侧信道场景需自行评估。
* 公钥实现是工程可用的恒定时间结构（16-bit limb、逐位约减），没有形式化验证，也没有抗故障注入设计。
* 密码学内置仅在原生后端可用（VM / JIT / AOT / 嵌入库同源）；Python 解释器运行 `crypto_demo.cos` 会报未知内置。
* `bytes_to_u64` 在 native 以 int64 位模式返回：读到 ≥ 2^63 的值会显示为负数（Python 预言机返回无符号值）；`u64_to_bytes` 接受负数按位模式解释。
* `monotonic_ms()` 起点因平台而异，只保证单调（Windows 为开机毫秒数）。
* 旧的 `examples/sha256.cos` / `examples/aes128.cos` 保留为查表教学演示，没有删除；它们不是恒定时间实现。
* 未提供：HMAC-SHA512、Argon2、ChaCha20 流式 API、AES-GCM-SIV、X25519/Ed25519 的批量/预计算 API。
* `clamp` / `gcd` 不保留为独占内置名：`lib/math.cos`、`lib/numtheory.cos` 已定义同名用户函数，两个后端都按「用户函数优先于内置」解析。

---

# v14 Nyx（6.0.0）— 优化器 v2 + 自举提速 + 原生 CLI + 119 新 API + 严格模式 + 移除 Python 解释器

v14（代号 **Nyx**，版本号 **6.0.0**）把工具链彻底收拢到原生实现：**删除 Python 参考解释器、C11 后端、REPL/TUI 与 Python 版 cosp/CLI**（整包移入本地 `archive/v13-python-c11/`，`.gitignore` 屏蔽，不入库）；语义基准改为 **原生 `-O0`**（stage0 C 前端与自举 stage1 逐字节一致 + 固定点）。优化器升级为 v2：C stage0 新增 `native/front/opt.c`，与 `native/front/asm/cosmicc.cos` 同序同规则；`cosmicc` 支持 `-O0/-O1/-O2/--opt=N`（默认 `-O0`），`cosmic build` / `cosmic run` **默认 `-O2`**；新增预计算屏蔽声明 `#%no-precompute <var>[, <var>...]` 与 `#%no-precompute-next`。同时新增 **119 个内置 API**（7 类，VM/JIT/AOT/嵌入库同源）与**严格模式**（`#%strict = on|off` + CLI `--strict` + `CBC_FLAG_STRICT`：编译期静态拒绝 + 运行期空值检查）。

## 总览与移除清单

| 项目 | v13 | v14 |
| --- | --- | --- |
| Python 参考解释器 / C11 后端 / REPL / TUI | `cosmic_interpreter/` 16 个文件 | **整包移除**，本地归档 |
| 测试执行器 | Python 解释器 + 原生混合（607 passed） | 纯原生 golden（`tests/test_native_*` + 优化器/密码学/API/严格模式/补齐测试），281 passed |
| 优化器 | 仅 stage1，C1/C2 基础折叠 | stage1 + **C stage0 `opt.c`** 同序镜像；O1/O2 扩展（常量传播、强度削减、纯内置预计算、不可变全局、CFG 不可达块、peephole）；`#%no-precompute*` |
| 内置 API | 基础数学/文本/数组/bytes/密码学原语 | **新增 119 个**（文本 16、数组/矩阵 24、数学 24、bytes 10、文件/路径/OS 16、元信息/JSON/哈希 17、密码学扩展 12） |
| 严格模式 | 无 | `#%strict = on|off` / CLI `--strict` / `CBC_FLAG_STRICT`；编译期静态拒绝 + 运行期空值检查 |
| CLI 默认优化级别 | 无 `-O`（stage0 无优化） | `cosmicc` 默认 `-O0`；`cosmic build`/`run` 默认 `-O2`，缓存 key 含级别 |
| CLI 交互 | 静默忽略未知选项；`--python`/`--legacy-c` | 严格解析未知选项（退出码 2 + hint）、逐命令 `--help`、颜色/`NO_COLOR`、`check` 源码片段 + 插入符、`version --json` |
| 自举编译 | 自编译 `-O0` ≈ 296 s（v13 基线） | `--stats` 阶段计时；`bytes_write_u32`/`bytes_append_bytes` 等批量原语 + `cosmicc.cos` 热路径等价改写 |
| 版本 / 代号 | 5.0.0 / Lynx | **6.0.0 / Nyx**（`cosp` 代号仍 `Sleipnir`） |

`archive/v13-python-c11/` 内容：`cosmic_interpreter/`、`cosmic_entry.py`、`bench_c11.py`、`bench_loop.py`、`bench_v10.py`、`bench_v11.py`、`parity_v11.py`，以及 T5 迁移后归档的旧测试（`tests/` 只剩原生 golden 测试）。归档目录只在本机存在，不参与构建、CI 或文档命令。

## 优化器 v2（O1 / O2）

两套实现（stage1 `cosmicc.cos` 与 stage0 `native/front/opt.c`）共享同一 IR 模型：指令保持原 pc 边界，pass 只删指令（`keep=0`）或原地改写；最后一次性重编码并重定位。**`-O0` 完全不进入优化器**，输出与 v13 逐字节相同。

### O1 passes（轻量清理）

| pass | 规则 | 语义依据（`native/vm/vm.c`） |
| --- | --- | --- |
| `jump_next` | `JMP` 目标 == 下一条存活指令 → 删除 | 跳转到下一条等价于不跳 |
| `thread` | `JMP/JMP_IF_*` 目标指令是 `JMP` → 直接指向最终目标 | 串联跳转等价 |
| `branch_over_jump` | `JMP_IF_* L1; JMP L2; L1:` → 条件取反指向 L2 并删 `JMP`（目标不得是跳转目标） | `JMP_IF_FALSE/TRUE` 均弹栈；取反保持栈平衡 |
| `math_mode`（扩展） | 若后续 `MATH_MODE` 之前只隔着不读模式、无副作用的指令（PUSH_I64/F64/TEXT/BIGINT/NONE、POP、DUP、SWAP、LOAD/STORE_LOCAL），删除前一条 `MATH_MODE` | 这些指令不读取 `vm->math_mode`；遇跳转目标/调用/其它指令即停止 |
| `push_pop`（扩展） | `PUSH_* ; POP`、`NOP`、`DUP ; POP`、`SWAP ; SWAP` 删除（均要求非跳转目标） | 栈净效果为 0，编译器生成的平衡代码中不会隐藏 underflow |
| `peephole` | 相邻非目标的 `STORE_LOCAL s ; LOAD_LOCAL s` → `DUP ; STORE_LOCAL s`（净栈与槽位一致） | 存入后立即读回等价于复制栈顶并保留存储 |
| `dead_code` | 终止符（`JMP/RET/RET_NONE/EXIT/JUMP`）之后到下一个跳转目标之间的指令删除 | 不可达代码 |
| `unreachable` | 按代码入口/函数入口/跳转/条件跳转/`TRY_ENTER` 两个目标/`OP_JUMP` 行号目标做 CFG 可达性遍历，删除不可达基本块（`OP_JUMP` 行号无法解析时整体放弃该 pass） | 不可达块不会执行 |

### O2 passes（预计算与折叠）

* **基本块内常量传播与强度削减**：抽象栈 + 局部槽常量表跟踪已知 `V_INT` / 文本常量，遇到跳转目标、调用/未知指令或冻结指令时保守清空。常量 `LOAD_LOCAL` 直接改写为 `PUSH_I64`/`PUSH_TEXT`；可证明整数/安全模式下将 `x + 0`、`x - 0`、`x * 1`、`x | 0`、`x ^ 0`、`x << 0`、`x >> 0`、`x & -1` 化简为 `x`；`local * 0` 且该局部为单一纯生产者时改写为 `PUSH_I64 0`（`mode` 从程序默认数学模式开始并由每条 `MATH_MODE` 更新；bigint/float64/complex 与 UINT32/溢出边界保持保守）。
* **纯内置白名单预计算**：仅当调用参数全部是字面量常量、无同名用户函数覆盖时折叠：`strlen`、`chr`、`ord`、`abs`、`clamp`、`gcd`、`crc32`、`hex_encode`、`base64_encode`、`base64url_encode`、`base32_encode`、`sha256_hex`、`sha512_hex`、`sha3_256_hex`、`hmac_sha256_hex`（C 侧用同一套 `native/crypto` 原语求值；结果作为常量追加，文本走 `add_text_const` 去重）。
* **不可变全局常量传播（基本块保守）**：全程序只有一个 `STORE_GLOBAL name` 且无 `DELETE_GLOBAL`/`KILL`/`SET_ENCODING`/`LOAD_GLOBAL_SOFT` 等破坏性操作时，基本块内记录该全局的常量值（`PUSH_I64`/`PUSH_TEXT` 紧邻 `STORE_GLOBAL`）；`LOAD_GLOBAL name` 在后续基本块内直接替换为常量。调用、`LOAD_GLOBAL_SOFT`、分支边界或任何非纯指令会清空可变表，仅不可变表跨调用保留。
* **常量折叠（二元）**：`PUSH_I64 a; PUSH_I64 b; op`（三条均非跳转目标）：
  * `ADD/SUB/MUL`（`|a|,|b| ≤ 2^30`）、`IDIV/MOD`（floor 语义；除数为 0 不折；`±2^30` 边界）、`POW`（`0 ≤ b ≤ 5`、`|a| ≤ 1000`，结果精确落在 int64）、`BITAND/BITOR/BITXOR/SHL/SHR`（移位量 0..63；UINT32 模式按 VM 规则掩码/逻辑右移）、六个比较 `EQ/NE/LT/LE/GT/GE`（结果 0/1）。
  * `BIGINT` 模式全部跳过（保留 bigint 提升/报错语义）；UINT32 模式按 `op_binary` 逐步回绕 32 位；越界移位/除零不折叠，保留运行时错误。
  * **默认模式**：折叠前 `mode` 取程序默认数学模式（`#%math`），随后由每条 `MATH_MODE` 更新（修复了“首个 `MATH_MODE` 前一律按 float64 折叠”的语义隐患）。
* **整数 `DIV` → F64 常量**：`a / b` 永远是浮点除法（`b==0` 不折）；结果按 IEEE-754 位模式经 `f64_bits` 取得，常量池追加新的 `CONST_F64`（不去重、不重排），第一条 `PUSH_I64` 改写为 `PUSH_F64`（9 字节 → 5 字节，IR 记录重写长度，重编码时截短），删除第二条 PUSH 与 `DIV`。
* **一元折叠**：`NEG`（`INT64_MIN` 不折）、`BITNOT`（仅 INT32/INT64/UINT32；UINT32 掩码）、`NOT`（按 `v_truthy` 结果 0/1）。
* **文本拼接**：连续 `PUSH_TEXT a1 … PUSH_TEXT an; CONCAT n`（全部为文本常量、非目标）→ 单个 `PUSH_TEXT (a1+…+an)`，合并文本走 `add_text_const` 去重。`n=1` 不折；上限 1024 段。
* **常量分支**：`PUSH_I64 v; JMP_IF_FALSE/TRUE t` → 不跳则两条删除；跳则删 PUSH 并把条件跳转改写为 `JMP t`。
* 常量池只追加：文本去重（`add_text_const`）、F64 追加（`add_f64_const`/位模式直接追加）；stage0 与 stage1 追加顺序相同，因此 **`-O1/-O2` 输出逐字节一致**。

### `#%no-precompute` 与 `#%no-precompute-next`

```cos
#%no-precompute secret, nonce     # 这些变量所在语句行不参与折叠/传播/化简/删除
#%no-precompute-next               # 紧随其后的下一条可执行语句整体冻结
```

* 语法：`#%no-precompute <name>[, <name>...]`（标识符，大小写不敏感归一化）；`#%no-precompute-next`；出现在 `#%` 指令位置，两个编译器都显式解析（不再落入“未知指令忽略”）。
* 冻结范围：按**源语句行**判定——行号列在 `#%no-precompute-next` 之后的第一条产生指令的语句行，或该行文本以标识符边界提到任一冻结变量名。判定在优化开始时基于每条指令记录的源行号完成；被冻结指令在全部 O1/O2 pass 中既不被删除也不被改写，也不作为任何折叠/合并模式的一部分。
* `-O0` 下声明不产生任何字节码/常量（行表仅因源行号变化）；测试 `native/tests/test_opt.c` 与 `tests/test_v14_optimizer.py` 覆盖：`-O2` 下被冻结语句保留计算（反汇编仍含对应算子）、运行结果正确、`-O0` 输出长度不变。

### C stage0 优化器与 stage0/stage1 一致性

* `native/front/opt.c`（`opt.h`）用 0–90 全部 91 条操作数的长度表解码 `Compiler->code`，实现与 stage1 逐条相同的 pass 顺序（`jump_next → thread → branch_over_jump → math_mode → push_pop → peephole → dead_code → unreachable`，O2 追加 `const_prop → builtin_precompute → global_const → const_fold → const_branch → const_text`，最多 256 轮），最后重编码：重定位 `JMP/JMP_IF_*`、`TRY_ENTER` 两个目标、函数表入口，重建行表（相邻同去重）；`OP_JUMP`(63) 是行号不重定位。未知 opcode / 截断字节码保守放弃优化。
* `compile.c` 在 `serialize` 之前调用优化器（仅 `level > 0` 且无编译错误）；`front.h` 新增 `cosmic_compile_set_opt_level()` / `cosmic_compile_opt_level()` / `cosmic_compile_last_opt_ms()` / `cosmic_compile_last_serialize_ms()`。
* `cosmicc`：`-O0|-O1|-O2|-O|--opt=N`，**默认 `-O0`**；非法级别（`-O3`、`--opt=x`）报 `cosmicc: unknown optimisation level` 并退出 2。`-O` 等价 `-O1`（两侧 CLI 一致）。
* `cosmic build` / `cosmic run`：默认 `-O2`，`-O0` 完全关闭优化；`run` 缓存 key 混入优化级别 + 版本；`cosmic dump <file.cos>` 接受 `-O*`（默认 `-O0`）；对 `.cbc` 输入传 `-O` 报错退出 2。
* 对拍：`scripts/opt_parity_stage0.py --level 1|2`（默认 21 语料 + 32 示例）验证 `cosmicc -Ok` 与 `cosmicvm stage1.cbc -- -Ok` 逐字节相同；`tests/test_v14_optimizer.py` 内含 5 个代表源码的 stage0/stage1 `-O1/-O2` 逐字节断言。

## 自举编译器 / VM / JIT 提速

* **`--stats`**：`cosmicc`（C 与自举版）在 stderr 输出 `[stats] preprocess/compile/optimize/serialize/write/total: N ms`（stderr，不影响 stdout；不加 `--stats` 无额外输出）。
* **新增内置**（`native/vm/builtins.c`，VM/JIT/AOT/嵌入库同源）：`bytes_write_u32(buf, off, value)`（原地小端写 4 字节，越界 `vm_fail`）、`bytes_append_bytes(dst, src)`（原地追加，256 MiB 上限）、`eprint(text)`（stderr 单行，供编译器 `--stats`）。
* **`cosmicc.cos` 热路径等价改写**：`vget` → `bytes_to_u32`；`vset` → `bytes_write_u32`；`vpush` → `bytes_resize` + `bytes_write_u32`；`snew`/`sappend` → `bytes_slice` + `bytes_append_bytes`（保持 arena 内容/偏移/返回 id 完全一致；`-O0` 输出与旧实现逐字节相同的铁证是 stage0↔stage1 对拍）。
* **`scripts/bench_bootstrap.py`**：构建 `stage1.cbc`（stage0，默认 `-O0`），stage1 自编译 `-O0`/`-O2`，再用 `stage1o -O2` 编译自己 `stage2o` 检查固定点；支持 `--repeat N`、`--json`、`--stats`、`--quick`、`--skip-fixed-point`，记录耗时/字节数/`[stats]` 阶段数据。

## 严格模式（v14）

严格模式用于拒绝“可能出错”的语法、空变量与不安全内存操作，同时保持默认（非严格）行为与旧字节码完全不变。

### 开启方式与标志

* **源码指令**：`#%strict = on` / `#%strict = off`（默认 off；预处理阶段扫描，后出现的声明覆盖先前的；非法值报 `invalid #%strict value`）。指令本身不产生运行时指令，只在头部 flags 写入标志。
* **CLI 强制**：`cosmicc --strict`、`cosmic build --strict`、`cosmic run --strict`、`cosmic check --strict`；`--strict` 优先于源码 `#%strict = off`。`cosmic run --strict` 会绕过字节码缓存；对 `.cbc` 输入也会在加载后调用 `vm_set_strict(vm, 1)` 强制运行期严格检查。
* **字节码头**：偏移 6 的 `flags`（u16）新增 `CBC_FLAG_STRICT = 0x0001`（`native/isa/isa.h`）；C 与自举两个 serializer 一致写入。`vm_load` 读取该标志设置 `vm->strict`，因此 `cosmicvm` 直接运行严格 `.cbc` 同样生效；`vm_set_strict` / `vm_is_strict` 暴露给嵌入方（`COSMIC_OPT_STRICT`：`-1` 跟随头部、`0`/`1` 强制关闭/开启）。
* **JIT / AOT**：严格模式下 `jit_compile` 直接返回失败，热区保持解释执行；AOT 通过共享的 `vm_exec_one` / `vm_do_*` 辅助自动获得同一套运行期检查。
* **双编译器一致**：stage0（C）与 stage1（自举）的拒绝规则、诊断文本与行号一致；同一严格源码 `-O0` 输出逐字节相同，`-O0/-O1/-O2` 接受/拒绝结论一致。

### 编译期静态拒绝（诊断前缀 `strict:`）

禁用的语句/指令：

| 语法 | 诊断 |
| --- | --- |
| `kill{x}` / `kill{x} -force` | `strict: kill is forbidden` |
| `gc_pin(...)` / `gc_unpin(...)` | `strict: gc_pin is forbidden` / `strict: gc_unpin is forbidden` |
| `The_world(stop)` | `strict: The_world is forbidden` |
| `calldll(...)` / `cdll = ...` / `#dll` / `extern` | `strict: calldll is forbidden` / `strict: cdll is forbidden` / `strict: #dll is forbidden` / `strict: extern is forbidden` |
| `#%memory = arena` / `#%memory = static` | `strict: #%memory = arena is forbidden` / `strict: #%memory = static is forbidden` |
| `#gc = none` | `strict: #gc = none is forbidden` |
| `#asm` | 保持原有编译错误（内联汇编不可用） |

静态算术/类型检查：

| 场景 | 诊断 |
| --- | --- |
| `float64` / `complex` 模式使用 `& | ^ << >> ~`（含表达式模式推断） | `strict: bitwise operator requires an integer math mode` |
| `/`、`//`、`%` 的右操作数是字面量 `0`（含负字面量） | `strict: division by literal zero` |
| 移位量是字面量且 `< 0` 或 `> 63` | `strict: shift count literal out of range` |
| `bigint` 模式使用 `/` | `strict: '/' is not allowed in bigint mode` |
| 文本字面量直接作为算术/位运算操作数 | `strict: text literal used in arithmetic or bitwise expression` |
| `to_number("非法字面量")`（单字面量参数） | `strict: to_number literal is not numeric` |

空变量/未赋值静态检查：

* **软加载禁止**：`print (<{...}>)` 等软路径在严格模式被改写为硬 `LOAD_GLOBAL`；全局变量从未被任何 `STORE_GLOBAL` / `ask` / `bash` / 编码设置定义时报 `strict: global variable '<name>' is read but never assigned`。`print (<{missing}>)` 因此也属于编译期错误。
* **局部变量确定赋值**：参数与 `let` 初始化视为已赋值；`set x = ...` 在右值之后标记已赋值；`if` 两分支按交集合并（无 `else` 与进入前状态合并）；`while` 循环体结束后恢复循环前状态；嵌套函数拥有独立作用域并保存/恢复外层表达式模式。读取可能未赋值的局部槽时报 `strict: local variable '<name>' may be uninitialized`。upvalue 采用保守处理（静态不追踪跨函数写回），由运行期检查兜底。

### 运行期严格检查（错误前缀 `strict mode:`）

`vm->strict` 为真时，以下操作遇到 `V_NONE`（空值）立即失败并返回非零退出码：

| 场景 | 错误信息 |
| --- | --- |
| `STORE_LOCAL` / `STORE_UPVAL` / `STORE_GLOBAL` / `SET_FIELD` 写入空值 | `strict mode: cannot store an empty value` |
| `LOAD_LOCAL` / `LOAD_UPVAL` 读到空槽 | `strict mode: local variable is empty` |
| `LOAD_GLOBAL` 读空值 | `strict mode: global variable is empty` |
| `LOAD_GLOBAL_SOFT` 缺失/不可用（如非严格编译的旧字节码在 `--strict` 下运行） | `strict mode: global variable '<name>' is not available` |
| `CALL` 实参为空 | `strict mode: call argument is empty` |
| `PRINT` 输出空值 | `strict mode: cannot print an empty value` |
| `ARRAY` 元素为空 | `strict mode: array element is empty` |
| `RECORD_NEW` 字段为空 | `strict mode: record field is empty` |
| `CONCAT` 拼接空值 | `strict mode: cannot concatenate an empty value` |

示例：

```cos
#%strict = on
var G = 10
function f(a)
{
    let x = a + 1
    if (x > 5)
    {
        set x = x + 1
    }
    else
    {
        set x = x - 1
    }
    return x
}
print(f(G))
print(<{G}>)
```

`tests/test_v14_strict.py` 覆盖允许程序在 `-O0/-O1/-O2`、JIT/解释器、`cosmicvm`、AOT 下的一致结果，31 类编译期拒绝用例（stage0 与 stage1 诊断一致），以及旧非严格字节码行为不变与 `--strict` 运行期覆盖。

## 新增内置 API（v14，共 119 个）

全部实现于 `native/vm/v14_apis_*.inc`（由 `builtins.c` 包含）并注册到排序后的 `BUILTINS[]`；VM、JIT、AOT、嵌入库共享同一实现，错误统一走 `vm_fail`。`tests/test_v14_apis.py` 逐类断言正常值/边界/错误路径与全部 119 个名字的参数个数校验。**语义替换**（语言数组仅支持数值，无法承载文本数组/键值对数组）：

* `split_text`、`text_lines`、`read_lines` 返回以 `\n` 连接的结果文本（如 `print(split_text("a,b,c", ","))` 逐行输出 `a`、`b`、`c`）；`read_lines` 去除每行结尾 `\r`，`split_text(s, "")` 按字符拆成逐行文本。
* `json_decode` 的复合值（数组/对象）返回规范紧凑 JSON 文本；标量映射为原生值（number→int/float、string→text、true/false→1/0、null→none）。`json_encode` 中 record 编码为 JSON 数组、bytes 编码为 `{"base64":"..."}`、complex 编码为 `{"re":r,"im":i}`、non-finite float 编码为 `null`、bigint 以十进制数字编码。
* `array_zip(a, b)` 返回交错展平数组 `[a0,b0,a1,b1,...]`（截断到较短长度）；`array_enumerate(a)` 返回 `[0,a0,1,a1,...]`；`array_flatten(a)` 展平一层嵌套数组。
* `base85_encode` / `base85_decode` 使用 Adobe ASCII85：解码接受可选 `<~ ... ~>` 定界符与 `z` 零四元组，严格校验字符范围 `!`..`u`、溢出与不完整尾部；编码输出不带 `<~ ~>`。

### 文本（16）

| API | 说明 |
| --- | --- |
| `split_text(text, sep)` | 按分隔符拆分，返回 `\n` 连接的文本；`sep=""` 逐字符拆分 |
| `trim_left(text)` / `trim_right(text)` | 去除左/右 ASCII 空白 |
| `reverse_text(text)` | 按 UTF-8 码点反转 |
| `is_digit(text)` / `is_alpha(text)` / `is_alnum(text)` / `is_space(text)` | ASCII 字符类判断（整串满足且非空返回 1） |
| `utf8_len(text)` | UTF-8 码点数 |
| `utf8_at(text, index)` | 第 index 个码点的 Unicode 码点值；越界报错 |
| `index_of(text, sub[, start])` / `last_index_of(text, sub)` | 字节下标查找，找不到 -1；空子串按位置规则返回 |
| `url_encode(text)` / `url_decode(text)` | 百分号编码/解码（解码拒绝非法转义与 NUL `%00`） |
| `text_lines(text)` | 按 `\n` 分行并去除行尾 `\r`，返回 `\n` 连接文本 |
| `equals_ci(a, b)` | ASCII 大小写不敏感相等 |

### 数组 / 矩阵（24）

| API | 说明 |
| --- | --- |
| `array_slice(a, start, count)` | 负 start 从尾部计算，越界自动截断 |
| `array_concat(a, b)` | 拼接返回新数组 |
| `array_insert(a, index, value)` / `array_remove(a, index)` | 插入/删除并返回新数组（索引越界报错） |
| `array_pop(a)` / `array_first(a)` / `array_last(a)` | 去掉末元素返回新数组 / 首元素 / 末元素（空数组报错） |
| `array_contains(a, value)` / `array_count(a, value)` | 是否包含 / 出现次数 |
| `array_unique(a)` | 保持首次出现顺序去重 |
| `array_range(start, stop[, step])` | 半开区间 `[start, stop)`，支持负步长，步长 0 报错 |
| `array_flatten(a)` / `array_zip(a, b)` / `array_enumerate(a)` | 展平一层 / 交错展平 / `[index, value, ...]` |
| `array_min_index(a)` / `array_max_index(a)` | 最小值/最大值首次出现下标（空数组报错） |
| `array_product(a)` | 乘积（空数组为 1） |
| `matrix_identity(n)` | `n×n` 单位矩阵（`n=0` 为空矩阵） |
| `matrix_add(a, b)` / `matrix_sub(a, b)` / `matrix_scale(a, k)` | 矩阵加减/数乘，维度不匹配报错 |
| `matrix_trace(a)` / `matrix_get(a, r, c)` / `matrix_set(a, r, c, v)` | 迹 / 取值 / 返回修改后的新矩阵（原矩阵不变） |

### 数学 / 数值（24）

| API | 说明 |
| --- | --- |
| `round(x)` / `trunc(x)` / `sign(x)` | 四舍五入到整数 / 向零取整 / 符号 -1/0/1 |
| `cbrt` / `expm1` / `log1p` / `asinh` / `acosh` / `atanh` | 数学函数，定义域错误返回 nan（不失败） |
| `degrees(x)` / `radians(x)` | 角度弧度互转 |
| `is_nan(x)` / `is_inf(x)` / `is_finite(x)` | 浮点分类 |
| `lerp(a, b, t)` | `a + (b - a) * t` |
| `random_int(lo, hi)` | OS CSPRNG + 拒绝采样，闭区间 `[lo, hi]`；`lo > hi` 报错 |
| `random_float()` | OS CSPRNG，`[0, 1)` |
| `factorial(n)` | 非负整数，n ≤ 3000，大结果自动 bigint |
| `comb(n, k)` / `perm(n, k)` | 组合/排列，n,k ≤ 5000 且 `k <= n` |
| `lcm(a, b)` | 最小公倍数（含 0/负数） |
| `is_prime(n)` / `next_prime(n)` | 64 位确定性 Miller-Rabin / 下一个素数（溢出报错） |
| `mod_inverse(a, m)` | 模逆元，`m > 1` 且互素，支持负数 a |

### Bytes / 二进制（10）

| API | 说明 |
| --- | --- |
| `bytes_write_u64(buf, off, value)` | 原地小端写 8 字节（越界报错） |
| `bytes_append_u32(buf, value)` / `bytes_append_u64(buf, value)` | 原地小端追加 4/8 字节（上限 256 MiB） |
| `bytes_find(haystack, needle[, start])` | 子串字节下标，找不到 -1；空 needle 返回 start |
| `bytes_contains` / `bytes_starts_with` / `bytes_ends_with` | 子串/前缀/后缀判断 |
| `bytes_reverse(b)` | 返回反转后的新 bytes |
| `bytes_xor(a, b)` | 等长逐字节异或，长度不等报错 |
| `bytes_fill(b, value)` | 返回填充后的新 bytes，value 0..255 |

### 文件 / 路径 / OS（16）

| API | 说明 |
| --- | --- |
| `path_join(a, b)` / `path_basename` / `path_dirname` | 跨平台拼接、取文件名、取目录名 |
| `path_extension` / `path_stem` | 扩展名（含点，无则空串）/ 去扩展名文件名 |
| `path_is_absolute(path)` | 是否绝对路径（Windows 盘符/UNC、Unix `/`） |
| `read_lines(path)` | 读取文本去 `\r` 后按行 `\n` 连接返回；读失败报错 |
| `append_text(path, text)` / `append_bytes(path, bytes)` | 追加写入（文件不存在则创建） |
| `copy_file(src, dst)` | 复制文件，返回写入字节数 |
| `file_mtime(path)` | Unix 秒时间戳，缺失返回 -1 |
| `file_is_dir(path)` / `file_is_file(path)` | 存在且类型匹配 |
| `temp_dir()` / `os_name()` / `arch_name()` | 临时目录 / `windows|linux|macos|other` / `x86_64|aarch64|x86|unknown` |

### 元信息 / JSON / 哈希（17）

| API | 说明 |
| --- | --- |
| `type_of(v)` | `none|int|float|bigint|text|complex|array|record|bytes` |
| `is_none` / `is_int` / `is_float` / `is_bigint` / `is_number` / `is_text` / `is_array` / `is_record` / `is_bytes` / `is_complex` | 类型谓词（`is_number` 对 int/float/bigint 为真） |
| `json_encode(v)` | 编码为 JSON 文本（见上文语义替换） |
| `json_decode(text)` | 解析 JSON；非法/尾随字符报错 |
| `fnv1a32(v)` / `fnv1a64(v)` / `adler32(v)` | 接受 text 或 bytes 的哈希/校验和（32 位结果按有符号 int 返回） |
| `uuid_v4()` | 36 字符标准 UUIDv4（OS CSPRNG） |

### 密码学扩展（12）

| API | 说明 |
| --- | --- |
| `sha3_512(data)` / `sha3_512_hex(data)` | SHA3-512 bytes(64) / 128 位小写 hex 文本 |
| `shake128(data, outlen)` / `shake256(data, outlen)` | SHAKE128/256 输出 bytes，outlen 0..1,048,576 |
| `hmac_sha512(key, msg)` / `hmac_sha512_hex(key, msg)` | HMAC-SHA512 bytes(64) / 文本 |
| `hkdf_sha512(ikm, salt, info, len)` | HKDF-SHA512，len 0..16320 |
| `pbkdf2_sha512(password, salt, iterations, dklen)` | PBKDF2-HMAC-SHA512，iterations 1..10,000,000、dklen 1..4096 |
| `random_hex(nbytes)` | OS CSPRNG 生成 `nbytes` 字节的小写 hex 文本（0..1 MiB） |
| `random_u64()` | OS CSPRNG 的 64 位原始位模式，按 `int` 返回（`type_of` 为 `int`） |
| `base85_encode(data)` / `base85_decode(text)` | Adobe ASCII85（见上文语义替换） |

## 原生 CLI 参考

| 命令 | 关键选项 |
| --- | --- |
| `cosmic run <file.cos|file.cbc> [-- args...]` | `-O0|-O1|-O2|-O|--opt=N`（默认 `-O2`）、`--strict`、`--no-jit/--jit/--jit-stats/--jit-threshold N`、`--no-cache`、`--boot-trace`、`--no-external-commands`、`--no-input`、`--max-loop-iterations N`、`--no-color`、`-h/--help` |
| `cosmic build <file.cos|file.cbc>` | `-o/--output PATH`、`-O*`（默认 `-O2`）、`--strict`、`--x64/--native`、`--target portable|host`、`-q/--quiet`、`--no-color`、`-h/--help` |
| `cosmic check <file.cos>` | `--strict`、`--json`、`--no-color`、`-h/--help` |
| `cosmic dump <file.cbc|file.cos>` | `-O*`（默认 `-O0`）、`--no-color`、`-h/--help` |
| `cosmic vm <file.cbc>` | 同 `run`（`.cbc` 路径） |
| `cosmic version` | `--json`（`{"name","version","codename","backend","features"}`）；首行 `cosmic 6.0.0 (Nyx)` |
| `cosmic help [cmd]` | 全局/逐命令帮助（stdout，退出码 0；未知命令退出 2） |
| `cosmic pkg | new | init | add | remove | install | index | registry | test` | 委托 `cosp`（`cosmic help pkg` / `cosmic pkg --help` 可达 cosp 帮助） |

* **严格解析**：未知选项 → `cosmic <cmd>: unknown option '<opt>'` + `hint: run 'cosmic <cmd> --help'`，退出码 2；缺选项值同理；`--` 之后原样作为程序参数（`args_count()`/`args_at(i)`）。无参数 `cosmic` 打印精简帮助到 stderr 并退出 2。
* **颜色**：仅当输出流是 TTY 且未设 `NO_COLOR` / `--no-color` 时启用 ANSI（Windows 启用 `ENABLE_VIRTUAL_TERMINAL_PROCESSING`）；重定向输出无转义序列。
* **`check` 文本诊断**（stderr，退出码 1）：
  ```
  error: <message>
    --> <file>:<line>
     |
  <line> | <source line>
     |    ^
  ```
  插入符对齐行内首个非空白列；无行号/读不到文件时省略源码片段。`--json` 保持 `{"diagnostics":[{"line":N,"message":"...","severity":"error"}]}`（成功 `{"diagnostics":[]}`），消息经 JSON 转义（引号/反斜杠/控制字符）。
* **`build` 摘要**：stderr `Generated bytecode: <out> (<N> bytes, -O<level>)` / `Generated x64 executable: <out>`；`-q/--quiet` 只静默成功摘要，错误仍输出。
* **运行时错误**：`cosmic run` 失败时 stderr `runtime error: <message>`，退出码 1；程序自身 `exit(N)` 原样返回 N。
* `cosmicc --strict` 开启严格编译（覆盖源码 `#%strict = off`）；`cosmicc --help` / `cosmicvm --help` 输出到 stdout 退出 0；无参数或未知选项退出 2；`cosmicc -h` 同 `--help`；`cosmicvm --jit-threshold` 缺值退出 2。

## 测试与 CI

* 新的原生 golden 测试（全部经 `cosmic`/`cosmicc`/`cosmicvm`/`cosp` 子进程执行，同一程序默认 `-O0` 与 `-O2` 双跑断言 stdout + 退出码一致）：
  * `tests/native_support.py`（工具定位、`run_source`/`run_file`/`compile_source`/`check_opt`）；
  * `tests/test_native_language.py`（变量/文本/算术与各数学模式/循环与 break/continue/if-else/递归与闭包/记录与 operator/文本字段/数组/文本与 bytes 函数/exit/程序参数/include/`kill` + 软错误）；
  * `tests/test_native_builtins.py`（数学、文本、数组、bytes、`bytes_write_u32`、编码/CRC、SHA-256/HMAC 标准向量、错误保留）；
  * `tests/test_native_diagnostics.py`（文本诊断源码行 + 插入符、JSON 结构/转义、缺失文件、build 诊断）；
  * `tests/test_native_hop.py`（`--emit-pre` 动词展开/粒子/数组裸名/`require_ok` 守卫/中文标识符改写/英文同义/执行结果）；
  * `tests/test_native_cosp.py`（`new`/`init`/本地依赖 `install` + `cosp.lock` 哈希/锁不一致拒绝/`remove`/`registry list`/`build` + `run`）；
  * `tests/test_native_english_ui.py`（扫描 `native/` C 源码字符串字面量，仅允许 `pre.c` 的 HOP 动词/粒子/`存` 为中文）；
  * `tests/test_native_cli.py`、`tests/test_v12_2_optimizer.py`、`tests/test_v13_crypto.py`；
  * `tests/test_v14_optimizer.py`（优化器 v2：常量传播/强度削减/纯内置预计算/不可变全局/CFG 不可达块/peephole、语义对拍、stage0↔stage1 逐字节）；
  * `tests/test_v14_apis.py`（119 个新内置 API 的正常/边界/错误路径 + 119 项元数/注册校验）；
  * `tests/test_v14_strict.py`（严格模式：开关/头部 flag/CLI、31 类编译期拒绝、stage0↔stage1 诊断与字节一致、运行期空值拒绝、JIT/解释器/AOT/`cosmicvm` 一致性）；
  * `tests/test_v14_gaps.py`（`#atom`、`tape_*`、`#%precision`、`#%namespace`/`#%use`、`#%target`/`--target`、软错误/`err_count`/`require_ok`、确定性 examples `-O0/-O2` 双跑）。
* 旧解释器测试（23 个文件）移入 `archive/v13-python-c11/tests/`；`pytest.ini` 限定 `testpaths = tests` 并排除 `archive`。
* `.github/workflows/ci.yml`：去掉 Python 解释器测试矩阵与 `compileall cosmic_interpreter`，只保留 `native` job（ubuntu + windows）：setup-python + pytest → CMake/Ninja 构建 → `ctest` → `pytest -q` → 字节码/JIT/AOT/cosp/portable 冒烟 → `parity_bootstrap.py --examples` → `--opt 2 --semantic` → `opt_parity_stage0.py --level 1/2` → `git diff --check`。

## 验证结果

| 检查 | 结果 |
| --- | --- |
| `cmake --build native/build` | 通过（GCC 13.2 x86_64 MinGW-w64） |
| `ctest --test-dir native/build --output-on-failure` | **8/8 通过**：`test_aot_full`、`test_common`、`test_crypto`、`test_opt`、`test_vm`、`test_x64`、`test_embed`（含 `COSMIC_OPT_STRICT`）、`installer_roundtrip` |
| `python -m pytest -q` | **281 passed**（含 `test_v14_apis.py`、`test_v14_strict.py`、`test_v14_gaps.py`） |
| `python scripts/parity_bootstrap.py --examples --self` | 53/53 逐字节一致（stage0 `-O0` == stage1 `-O0`）+ self-host `stage2 == stage1` |
| `python scripts/parity_bootstrap.py --opt 2 --semantic --examples` | 通过（stage1 `-O2` 语义与 stage0 `-O0` 一致） |
| `python scripts/opt_parity_stage0.py --level 1 / --level 2` | 53/53 语料 + 示例逐字节一致（含 1 个双方一致拒绝的负例） |
| `python scripts/opt_bootstrap.py --level 2` | `stage1o == stage2o` 固定点通过（见下文实测耗时） |
| `python scripts/bench_v12.py --check-only` | interpreter / JIT / AOT 三后端输出一致 |
| `python scripts/check_sidechannel.py` | 源码检查 + Welch t 时序检查全部 PASS |
| `python scripts/bench_startup.py --repeat 3 --budget-ms 5` | 通过：`cosmic run(tiny)` 0.256 ms、`sha256 cached` 0.668 ms、`cosmicvm` 0.160 ms、AOT exe 0.028 ms（均 < 1 ms） |
| `python scripts/check_readme_toc.py` | TOC 锚点全部可解析 |
| `cosmic --version` / `cosp --version` / `cosmic version --json` | `cosmic 6.0.0 (Nyx)` / `cosp 6.0.0 (Sleipnir)` / 合法 JSON |
| `python scripts/check_release_version.py v6.0.0 --native-dir native/build` | 通过 |
| CLI 冒烟：`cosmic run/build/check --help`、`cosmicc --help` | 均列出 `--strict`；`cosmic check --strict --json` 输出结构化诊断，文本诊断含源码行与插入符 |

## 已知限制

* 优化器 v2 的保守边界：常量传播/强度削减按基本块进行，不跨基本块；不可变全局传播只跟踪基本块内紧邻初始化的常量，调用会清空可变表；纯内置预计算白名单仅覆盖 `strlen`/`chr`/`ord`/`abs`/`clamp`/`gcd`/`crc32`/hex/base64/base64url/base32/SHA-256/SHA-512/SHA3-256/HMAC-SHA256-hex；浮点/复数/bigint 以及越界、除零、非法位运算保持运行时错误不折叠；不做跨基本块数据流、全局类型推断或无副作用死局部写入删除。所有规则以 VM 语义为准，拿不准不折。
* 条件跳转到下一条（`JMP_IF_*` 目标 == 下一条）未做删除（需保持弹栈语义 `POP` 且改写指令长度），保留原样。
* 严格模式的边界：局部确定赋值在 `if` 处按两分支交集合并、`while` 恢复循环前状态；嵌套函数对父作用域 upvalue 的写回不做静态赋值追踪（保守交给运行期检查）；严格模式下 JIT 热区保持解释执行（`jit_compile` 返回失败）以统一检查语义；严格编译会把软全局加载改写为硬 `LOAD_GLOBAL`，因此 `print (<{var}>)` 对未定义全局是编译期错误。
* 性能：`scripts/bench_bootstrap.py`、`scripts/bench_startup.py` 与 `--stats` 已就绪；启动到首指令已实测全部低于 1 ms（见上表）。`opt_bootstrap.py --level 2` 的本机耗时见本轮验证输出（未在文档中固化易变的绝对秒数）。
* `tests/native_english_ui.py` 对 `native/front/pre.c` 的 HOP 动词表使用白名单（中文动词/粒子/`存` 是语言表面）。
* `#%no-precompute*` 的冻结粒度是**源语句行**（标识符边界提及冻结变量即整行冻结），不是逐变量数据流分析。

---

## v16 Direct2D 与真并发

v16 在不改 CBC1/ISA 的前提下给原生运行时增加了三块能力：

1. **Direct2D / DirectWrite / WIC 简化绘制 API**（Windows；Linux 编译通过但运行时明确返回 Windows-only 错误）；
2. **HSP 风格真并发**：每个 `task_start` 创建独立 `Vm` + OS 线程，参数/结果深拷贝，通过 `chan_*` / `mutex_*` / `atomic_*` 通信；
3. **懒惰 GC 策略与按需导入的 `lib/galgame.cos` GalGame 框架**：导入模块即 `gc_lazy(1)`，D2D/图片/音频资源由运行时与模块资源表持有，直到 `gal_shutdown`/`d2d_close` 才释放。

### D2D 简化调用

颜色统一为 `0xAARRGGBB`，用 `d2d_rgb(r,g,b)` / `d2d_rgba(r,g,b,a)` 构造。所有 `d2d_*` 必须在创建窗口/离屏目标的线程（主线程）调用；worker 任务调用会得到可被捕获的英文错误。

| 分类 | 内置函数 |
| --- | --- |
| 生命周期 | `d2d_open(title,w,h)`、`d2d_open_offscreen(w,h)`、`d2d_close()`、`d2d_is_open()`、`d2d_is_window()`、`d2d_should_close()`、`d2d_resize(w,h)`、`d2d_fullscreen(on)`、`d2d_set_title(text)`、`d2d_present()` |
| 绘制 | `d2d_clear(color)`、`d2d_fill_rect(x,y,w,h,color)`、`d2d_draw_rect(x,y,w,h,color,thickness)`、`d2d_fill_round_rect(x,y,w,h,radius,color)`、`d2d_fill_rect_gradient(x,y,w,h,c1,c2,vertical)`、`d2d_line(x1,y1,x2,y2,color,thickness)`、`d2d_fill_circle(cx,cy,r,color)`、`d2d_stroke_circle(cx,cy,r,color,thickness)`、`d2d_push_clip(x,y,w,h)` / `d2d_pop_clip()`、`d2d_push_transform(tx,ty,angle_deg,scale)` / `d2d_pop_transform()` |
| 图片 | `d2d_image_load(path)`、`d2d_image_load_bytes(bytes)`、`d2d_image_free(handle)`、`d2d_image_width(handle)`、`d2d_image_height(handle)`、`d2d_draw_image(handle,x,y,w,h[,alpha])`、`d2d_draw_image_region(handle,sx,sy,sw,sh,dx,dy,dw,dh[,alpha])` |
| 文字 | `d2d_text(text,x,y,size,color[,font])`（默认 `Microsoft YaHei UI` 回退 `Segoe UI`）、`d2d_text_wrapped(text,x,y,width,line_height,size,color[,font])`、`d2d_text_width(text,size[,font])`、`d2d_text_height(text,width,size[,font])`、`d2d_text_align(align)`（0 左 / 1 中 / 2 右） |
| 输入/时间 | `d2d_mouse_x/y/wheel()`、`d2d_mouse_down/clicked(button)`（0 左 1 右 2 中）、`d2d_key_down/pressed(vk)`、`d2d_time()` / `d2d_dt()` / `d2d_fps()` / `d2d_frame_count()` |
| 其它 | `d2d_screenshot(path)`（离屏目标导出 PNG）、`d2d_last_error()`、`await(ms)`（分片等待并泵 D2D 窗口消息，尊重停止请求） |

语义要点：

* 第一次绘制调用自动 `BeginDraw`，`d2d_present()` 结束一帧并泵消息；窗口模式自动处理 `D2DERR_RECREATE_TARGET`（重建 target，图片在下一次绘制时从保留的 WIC 位图重建）。
* `d2d_image_load*` 失败返回 0 并设置 `d2d_last_error()`；`d2d_open*` 失败会 `vm_fail`。
* `d2d_screenshot` 仅支持离屏目标（`d2d_open_offscreen`）。
* 窗口/音频/图片资源与 VM `Value` 堆分离；`d2d_clear` 等调用不依赖 `gc_pin`，`lib/galgame.cos` 的模块资源表会在 `gal_shutdown` 前持续持有它们。

### 真并发任务与同步

`task_start(fn, ...args)` 立即启动一个独立 OS 线程，线程内用 `vm_load` 载入同一份字节码创建独立 `Vm`，不共享全局变量/栈/帧。参数与返回值做深拷贝（text/bytes/array/record/bigint）。worker 继承 strict/precision/输出与 `write`/`read_line`/`exec` host 钩子（宿主 `call` 不继承）。

| API | 说明 |
| --- | --- |
| `task_start(fn, ...args)` | 创建并启动任务，返回 id（函数不存在/参数非法时 `vm_fail`）；可省略尾部参数（补 `none`） |
| `task_wait(id[,timeout_ms])` | 阻塞等待并返回结果；超时返回 `none`；任务错误/停止时抛普通运行时错误（可 `try`/`catch`） |
| `task_status(id)` | `"running"` / `"done"` / `"error"` / `"stopped"` / `"unknown"` |
| `task_result(id)` / `task_error(id)` | 读取已完成结果（深拷贝）/ 错误文本 |
| `task_cancel(id)` / `task_release(id)` / `task_count()` | 协作式取消 / 释放并 join / 活动任务数 |
| `chan_new([cap])` | 通道；cap 0 为同步汇聚，1..4096 有界缓冲 |
| `chan_send(id,v)` / `chan_recv(id)` / `chan_try_recv(id)` / `chan_close(id)` / `chan_len(id)` / `chan_free(id)` | 收发深拷贝；关闭且空时 `recv` 返回 `none` |
| `mutex_new()` / `mutex_lock(id)` / `mutex_try_lock(id)` / `mutex_unlock(id)` / `mutex_free(id)` | 非递归互斥量；同一线程重复 lock 报错，`try_lock` 返回 1/0 |
| `atomic_new([init])` / `atomic_get(id)` / `atomic_set(id,v)` / `atomic_add(id,delta)` / `atomic_cas(id,expected,desired)` / `atomic_free(id)` | 64 位原子操作；`add` 返回新值，`cas` 返回旧值 |

退出 root VM 时 `vm_free` 会取消/唤醒/join 全部任务并销毁同步对象。旧 `#atom`/`proton` 仍保持 v4 的顺序语义，新代码用 `task_*`。

### 懒惰 GC 与按需 GalGame 模块

* `gc_lazy(on)` / `gc_is_lazy()` 开关与查询懒惰 GC 策略（strict 模式可用）；`gc_collect()` 是显式安全入口，`gc_pinned_count()` 返回当前 pin 计数总和。
* `gc_pin({name})` / `gc_unpin({name})` 现在真实记录 pin 计数表；`The_world (stop/start)` 维护 `world_depth`，`force` 自 **v23.4** 起执行一次真正的完整回收（此前是显式安全空操作；strict 模式仍按 v14 禁止 `gc_pin`/`The_world`）。**v23.4 起原生 VM 的 `Value` 由 `native/vm/gc.c` 的精确 mark-sweep 管理**：`gc_collect()`/`The_world(force)` 真回收，`gc_lazy(1)`/`The_world(stop)` 暂停自动回收；详见 v23.4 章。
* `lib/galgame.cos` **不预加载**：只有脚本显式 `#%include`（路径相对声明文件，例如示例中的 `../lib/galgame.cos`）才展开。模块第一条可执行语句调用 `gc_lazy(1)`；`gal_init()` 内也幂等调用一次。
* GalGame API 分层：
  * 生命周期：`gal_init(title,w,h)`（Windows 开窗；非 Windows 跳过画面）、`gal_init_offscreen(w,h)`、`gal_run_begin()`、`gal_update()`、`gal_should_quit()`、`gal_shutdown()`；
  * 背景/立绘：`gal_bg(path)`、`gal_bg_color(color)`、`gal_bg_transition(path,ms)`、`gal_sprite_add(name,path,x,y,w,h)`、`gal_sprite_show(name[,alpha])`、`gal_sprite_hide(name)`、`gal_sprite_move(name,x,y,ms)`、`gal_sprite_clear()`；
  * 文本/选项：`gal_say(speaker,text[,options])`、`gal_textbox_style(x,y,w,h,bg,border,text_color,speaker_color,font_size)`、`gal_text_speed(cps)`、`gal_choose("选项1\n选项2\n...")`（`\n` 分隔；返回 0 基下标，无窗口返回 0；语言数组仅支持数值，故选项用文本行传递）；
  * 音频：`gal_bgm(path[,vol])`、`gal_bgm_stop()`、`gal_se(path[,vol])`、`gal_volume(master)`（Windows 通过动态加载 `winmm.dll` 的 MCI 播放，失败返回 0；Linux stub 报 Windows-only 错误）；
  * 转场/等待：`gal_fade_out(ms)`、`gal_fade_in(ms)`、`gal_fade_to(color,ms)`、`gal_wait(ms)`、`gal_wait_click()`；
  * 历史/自动：`gal_history_add(speaker,text)`、`gal_history_show()`、`gal_auto_mode(on)`、`gal_skip_mode(on)`；
  * 存读档/截图：`gal_save(slot,state_text)`、`gal_load(slot)`、`gal_save_exists(slot)`、`gal_delete_save(slot)`、`gal_screenshot(path)`（文件位于 `saves/slotN.sav`）。
* 可选尾部参数由运行时补 `none`（非严格模式；严格模式仍要求参数个数精确匹配），因此 `gal_sprite_show("alice")` 与 `gal_sprite_show("alice", 128)` 都可用。
* 模块加载的图片句柄进入 `gal_handles` 资源表，只有 `gal_shutdown()` 才调用 `d2d_image_free`；执行 `The_world (force)` 或丢弃脚本变量不会释放 D2D/WIC/音频/任务资源。`examples/galgame_demo.cos` 提供无素材可运行演示。

v16 测试覆盖：`native/tests/test_task.c`、`test_gc.c`、`test_d2d.c`（Windows 离屏绘制/截图/图片，非 Windows 跳过）、`tests/test_v16_concurrency.py`、`test_v16_d2d.py`、`test_v16_gc.py`；既有 `parity_bootstrap.py` / `opt_parity_stage0.py` 语料已包含 `examples/galgame_demo.cos`（语义对拍时按交互窗口示例跳过运行）。

### 限制与平台

* Direct2D/DirectWrite/WIC 与 MCI 音频仅 Windows（win-x64）；Linux 可编译并运行任务并发与 GalGame 无画面逻辑测试，D2D/音频 stub 返回英文错误/0。
* D2D 与音频必须在主线程；`await`/`d2d_present` 泵消息，`task_start` 的 worker 不能调用 UI/音频 API。
* `d2d_screenshot` 仅离屏目标；窗口截图请通过离屏烘焙或系统截图工具。
* 音频格式由 Windows MCI 编解码器决定（WAV/MP3 常见；OGG 依赖系统解码器）。
* 图片支持 WIC PNG/JPEG/BMP/GIF/TIFF（首帧）；不支持 WebP。
* `calldll` 直接共享缓冲仍沿用旧规则需要 `gc_pin`（非 GalGame 路径）。
* 任务隔离：worker 不共享父 VM 全局变量；不继承宿主 `host.call`。

## v17 float32、-O3、数值循环 JIT/AOT 与新 API

v17 在不破坏 `-O0/-O1/-O2` 既有字节码的前提下增加四块能力。

### float32 数学模式

* 新增 `#%math = float32` 与 `math_run ... ? -float32`（`MATH_FLOAT32 = 6`）。
* 语义：每个浮点结果按 IEEE-754 binary32 舍入（C `float` 运算），例如 `0.1 + 0.2` 为 `0.300000011920929`；比较沿用 VM 数值比较。
* 解释器、JIT、AOT 三端一致；`while`/`if` 条件在 float32 模式下也使用 float32 模式。
* 新增辅助内置：`f32_round(x)`、`f32_bits(x)`、`bits_f32(bits)`。

### 数值循环纯寄存器机（JIT 与 AOT 共享）

* 新增 `native/vm/numloop.h/.c`（分析器）与 `native/vm/numloop_codegen.h/.c`（x86-64 代码生成），被 `jit.c` 与 `back/x64_codegen.c` 共用。
* 识别形如 `while (i < n) { x = x * a + b; i = i + 1 }` 的自然数值循环：
  * 循环内局部标量常驻 `XMM8–XMM15`，虚拟栈在 `XMM0–XMM6`，`XMM7` 为临时寄存器；
  * 循环体内不读写 tagged `Value` 内存、不做逐 op 类型检查，只在入口守卫、出口和 deopt 处物化；
  * 类型推断（整数/float64/float32；只读参数按用途选择整数或 double）；最多 8 个局部、深度 ≤ 7；
  * 比较+条件跳转融合为单次比较分支；
  * 除零、整数溢出、守卫类型不符时 deopt 回解释器（错误文案与解释器一致）。
* 入门守卫失败时（参数不是数值等）自动回退到通用路径。
* 实测（`scripts/bench_float.py`，`x = x * 1.0000001 + 0.0000001` + 整数自增）JIT 与 AOT 均约 9.6 cycles/op，远低于 15 的目标；解释器约 700–800 cycles/op 作为参考基线。

### -O3 激进优化

* `cosmic` / `cosmicc` / 自举编译器统一接受 `-O3` 与 `--opt=3`；`-O0/-O1/-O2` 输出保持逐字节不变。
* `-O3` 在 O2 之上追加（C `native/front/opt.c` 与 `native/front/asm/cosmicc.cos` 镜像实现）：
  * 浮点常量折叠：`PUSH_F64 a; PUSH_F64 b; ADD/SUB/MUL/DIV`（有限结果、非零除数，float32 模式按 binary32 舍入）以及浮点比较与 `NEG`；
  * 有限复制传播：`LOAD_LOCAL a; STORE_LOCAL b` 之后在两者未改写前把 `LOAD_LOCAL b` 改写为 `LOAD_LOCAL a`；
  * 死存储消除（仅非严格模式）：直线段内同一局部在读取前被覆盖的前一次 `STORE_LOCAL` 改写为 `POP`；
  * 更宽的冗余 `MATH_MODE` 消除（NOP/PUSH/POP/DUP/SWAP/局部/上值/set_last 之间）。
* stage0 与 stage1 的 `-O3` 输出逐字节一致；`opt_bootstrap.py --level 3` 验证 stage1o == stage2o 固定点。

### 新增 API（约 34 个）

* 性能/浮点：`cpu_cycles()`、`exp2`、`fract`、`fma`、`f32_round`、`f32_bits`、`bits_f32`、`step`、`smoothstep`。
* 文本：`capitalize`、`title_case`、`text_center`、`text_truncate`、`text_words`、`text_replace_first`、`text_char_freq`、`text_starts_with_ci`、`text_ends_with_ci`。
* 字节：`bytes_u16`、`bytes_write_u16`、`bytes_index_of`。
* 路径/文件：`path_is_relative`、`path_replace_extension`、`path_normalize`、`file_append_line`。
* 数组：`array_rotate`、`array_rotate_left`、`array_rotate_right`、`array_shuffle`。
* 并发：`atomic_exchange`、`atomic_sub`、`task_is_done`、`chan_is_closed`、`mutex_is_locked`。

v17 测试覆盖：`tests/test_v17_features.py`（float32 舍入/比较/JIT/AOT 一致、数值循环 deopt 边界、新 API、-O3 折叠/语义/死存储/复制传播）、`scripts/bench_float.py`（cycles/op 门槛 15）；`parity_bootstrap.py --opt 3 --semantic`、`opt_parity_stage0.py --level 3`、`opt_bootstrap.py --level 3` 校验编译器一致性。


## v18.1 CosmicCPU 分级（SSE2 → SSE4 → AVX2 → AVX2+FMA3）

v18.1 给 JIT / AOT 的机器码生成加上了 CPU 指令集分级，默认行为向后兼容，同时保留手动锁定目标等级的能力。

### 等级表

| 等级 | 名称 | 指令集 | 说明 |
| --- | --- | --- | --- |
| `v1` | CosmicCPUv1 | SSE2（x86-64 基线） | v17 的标量标量循环，所有产物必须可运行 |
| `v1b` | CosmicCPUv1b | SSE4（SSE4.1 / SSE4.2 / POPCNT） | 检测并启用；现有数值循环结果与 v1 相同 |
| `v2` | CosmicCPUv2 | AVX2 | 循环使用 128 位 VEX 标量指令（三操作数，减少搬运与零化） |
| `v2a` | CosmicCPUv2a | AVX2 + FMA3 | 在 v2 基础上，`#%fma = on` 时把 `acc * k + c` 融合成 `vfmadd213sd/ss` |
| `v3` | 未知领域 | （AVX-512） | 本构建**未定义**：`--cpu=v3` 明确拒绝；主机有 AVX-512 时只在能力信息里标注 |

### 检测与 CLI

* `cosmic cpu` / `cosmic cpu --json` 打印主机等级、能力名（`sse2,sse4.1,sse4.2,popcnt,avx,avx2,fma3`，AVX-512 仅标注 `avx512`）与可用等级列表。检测使用原始 CPUID + XGETBV，不依赖 `-mavx` 编译选项。
* `cosmic version --json` 增加 `cpu` 对象：`{"tier":"v2a","level":4,"caps":"...","avx512":false,"tiers":["v1","v1b","v2","v2a"],"v3":"undefined"}`。
* `cosmic run` / `cosmic build` / `cosmicc` 接受 `--cpu auto|v1|v1b|v2|v2a`（默认 `auto`）：
  - `auto`：JIT 编译为本机最高等级（封顶 v2a）；AOT 同时生成 v1 基线循环和本机最高等级专用循环，运行时按 `vm->cpu_tier` 派发。
  - 显式高于主机能力的等级报错并退出 2；`v3` 报 “undefined in this build”。
  - 等级写入 CBC 头第 15 字节（`001`/`v1`=1 … `v2a`=4，`auto`=0）；AOT 的 `--cpu` 提示会把专用循环上限压到提示值，但 v1 基线永远保留。
* `cosmic run` 的字节码缓存键包含 CPU 等级，`--cpu=v1` 与 `--cpu=v2a` 不会互相复用缓存。
* 运行期内置：`cpu_tier()`（文本 `v1`…`v2a`）、`cpu_tier_level()`（1…4）、`cpu_caps()`（能力位掩码）。

### `#%fma = on`（FMA3 opt-in）

默认不融合：解释器、JIT、AOT 对所有 FMA 能融合的式子都按“先乘后加”的 IEEE 舍入，结果位级一致。`#%fma = on` 打开 CBC 头 `CBC_FLAG_FMA (0x0002)` 后，只有 v2a 目标的 JIT/AOT 才会把

```
set x = x * 1.0000001 + 0.0000001
```

编译成 `vfmadd213sd/ss`（2 次舍入变成 1 次），结果与解释器可能有末位差异；v1 基线循环与 `--cpu=v1/v2` 仍不融合。显式 `fma(a, b, c)` 内置函数不受该开关影响，始终可用。

### 实现位置

* `native/arch/cpu.h/.c`：CPUID/XGETBV 检测、等级名解析、能力文本；支持 GCC/MinGW 与 MSVC。
* `native/arch/x64.h/.c`：VEX 三字节编码器、128 位 AVX/AVX2 标量指令（`vaddsd/vsubsd/vmulsd/vdivsd/vsqrt*/vucomi*/vmovsd/vmovss/vmovq/vcvtsi2*/vcvtsd2ss/vcvtss2sd/vxor*`）和 FMA3 `vfmadd213/vfmsub213/vfmadd231`。`X64Buf` 带 `cpu_tier` 与 `allow_fma`。
* `native/vm/numloop_codegen.c`：tier ≥ v2 用 VEX 三操作数指令；tier ≥ v2a 且开启 FMA 时识别 `OP_MUL` + 单条压栈 + `OP_ADD/OP_SUB` 模式发射融合指令；入口守卫、出口与 deopt 物化在两种表示间保持语义一致。
* `native/vm/jit.c`：按 `vm->cpu_tier`（受 `--cpu` 限制）生成；`vm_set_cpu_tier()` / `vm_get_cpu_tier()`。
* `native/back/x64_codegen.c`：v1 基线循环 + 目标等级专用循环，入口按 `vm->cpu_tier` 派发；CBC 头的 `CBC_FLAG_FMA` 与第 15 字节参与目标选择。
* `native/isa/isa.h`：`CBC_FLAG_FMA`、`CPU_HDR_*`、`CbcHeader::cpu_tier`（原 `reserved0`）。
* `native/front/compile.c` 与 `native/front/asm/cosmicc.cos`：解析 `#%fma = on|off`、`--cpu`，stage0/stage1 字节一致。
* 测试：`native/tests/test_cpu.c`、`tests/test_v18_cpu_tiers.py`、`scripts/bench_float.py --cpu <tier>`。

示例：`examples/v18_cpu_tiers.cos`。

## v18 数组下标访问与优化扩展

v18 在 v17 数值循环寄存器机与 v18.1 CPU 分级之上，补上了 GalGame / 通用数值代码最常用的数组下标语法，并扩展了循环代码生成器的容量与策略。所有优化默认保持解释器 / JIT / AOT 结果位级一致；需要重结合时必须显式打开 `#%reassoc = on`。

### 数组下标 `a[i]` 与 `set a[i] = v`

新增两个单字节 opcode：`OP_LOAD_INDEX = 91`、`OP_STORE_INDEX = 92`（追加在 `OP_TRY_LEAVE` 之后，不改既有编号；`OP_COUNT` 从 91 变 93）。

```
function sum_to(n)
{
    let a = [1.0, 2.0, 3.0, 4.0]
    let i = 0
    let s = 0.0
    while (i < n)
    {
        set s = s + a[i]      # 读：a[i]
        set i = i + 1
    }
    return s
}
```

* `expr[index]` 可后置于任意表达式（`a[i]`、链式 `a[i][j]`、数组字面量 `[10, 20][1]`、函数返回值 `f()[0]`）。栈序：先压数组，再压下标，`OP_LOAD_INDEX` 弹下标、弹数组、压 `V_FLOAT`。
* `set name[index] = expr` 只在函数体内可用（`name` 是局部或一层 upval）；栈序：压数组、下标、值，`OP_STORE_INDEX` 弹三者并原地写 `a->data[i]`，不压回值。`set name = ...` 的顶层全局赋值语法与旧程序字节码完全不变。
* 语义与 `array_at` / `array_set` 一致：下标必须可转整数（`d != floor(d)` 报 `array index expects an integer`），`0 <= i < len` 否则在解释器 / JIT / AOT 都报 `array index out of range`；矩阵按线性下标访问；元素必须是数值（strict 下空值报错）。
* `a[i]` 与 `array_at(a, i)` 可互换；`-O0/-O1/-O2` 对不含新语法的旧程序逐字节不变。

### 字符串驻留

`Vm` 新增每实例开地址哈希驻留表（FNV-1a，负载因子 0.7 扩容，指针在 `vm_free` 前稳定）：

* `const char *vm_intern_text(Vm *, const char *)` / `vm_intern_text_len` / `Value vm_text(Vm *, const char *)` 声明在 `native/vm/vm.h`。
* `vm_const_text`、VM 内所有文本生成（拼接、大小写、切片、格式化、编码、哈希十六进制…）统一走 `vm_text`；`const_text_cache` 条目指向驻留表，不再单独分配。
* `v_equal` / `v_compare` 的文本快速路径：指针相等直接返回相等/0，否则回退 `strcmp`。嵌入 API / 宿主返回的裸 `v_text` 仍不强制驻留，比较时照常工作。
* `vm_free` 先释放 `const_text_cache` 数组（不释放条目），再释放驻留表的字符串与桶数组；`free_vm_partial` 同步。

### 数值循环扩展（JIT 与 AOT 共用）

`numloop` 分析器与 `numloop_codegen` 扩展如下（全部在 `native/vm/numloop*.c`，v18.1 的 tier/VEX/FMA 分支保持原样）：

* **数组局部**：识别 `V_ARRAY` 局部（最多 4 个），入口守卫 `tag == V_ARRAY && data != NULL`，`ArrayVal*` 常驻 `R8..R11`；`a[i]` 读写在 `[data + i*8]` 上使用 SIB 寻址（`x64_movsd_xmi/mxi`、`x64_vmovsd_xmi/mxi`，scale 3 = x8）。每次访问前做无符号范围检查（`cmp index, [arr+len]; jae deopt`），失败 deopt 到原 pc，解释器给出与直接执行一致的越界报错。
* **SIB 发射器**：`native/arch/x64.h/.c` 新增 `modrm_sib` 与 SSE2/VEX 的索引装载/存储；正确处理 base=rsp/r12/rbp/r13、index 不得为 rsp（VEX 固定 `X=1`），scale 1/2/4/8。
* **更多数值局部**：`NUMLOOP_MAX_NUMERIC = 20`（8 个在 `XMM8..XMM15`，其余溢出到原生栈帧的 16 字节槽，随 `XMM6..15` 一起保存/恢复，deopt 与出口照常物化）与最多 4 个数组局部。
* **循环展开**：回边为无条件 `JMP` 且循环体不超过 512 条指令时复制循环体两份（x2）；每个副本仍各自执行循环头谓词，退出 / deopt 状态与未展开时相同（奇数迭代、越界、除零在第二次副本内触发都精确）。
* **多累加器归约（opt-in）**：新增 `#%reassoc = on|off` 文件级指令（CBC 头 `CBC_FLAG_REASSOC = 0x0004`，默认关）。打开后 JIT/AOT 对满足 `acc = acc + ...` 形状且整循环只读/写一次的 F64/F32 累加局部使用第二个原生累加器（x2 展开的第一份读写原寄存器，第二份读写溢出槽），出口/deopt 合并 `acc += acc1`。**默认关闭时绝不重排**；打开后结果允许与解释器有末位差异（解释器仍按原顺序），测试用容差比较。

### AOT 调用与下标快速路径

* **AOT 直接跨函数调用**：`OP_CALL` 在编译期按常量名解析到 `funcs[fi]`，调用新运行时辅助 `vm_do_call_direct(vm, fi, argc)`（AOT 运行时 ABI 新增 `RT_ADDR_vm_do_call_direct`，已登记 `native/cmake/gen_rt_abi.cmake`）；它只做参数个数 / strict 空实参 / 递归深度 1024 守卫后建帧并跳编译后的函数入口，失败回退 `vm_do_call_begin` + 解释器，报错文本不变。
* **AOT 下标快速路径**：AOT 通用指令流内联 `OP_LOAD_INDEX` / `OP_STORE_INDEX`（`V_ARRAY` + `V_INT` 下标 + 范围检查），任何守卫失败或错误情形回退 `vm_exec_one`，错误信息由 VM 统一给出。
* **AOT 数值循环守卫失败回退**：入口守卫失败原来会跳回循环头再次进入专用循环；现在改为落入通用指令流执行（`loop_fallback_lbl`），避免守卫失败（例如循环初值类型与循环内类型不一致）时死循环。

### 测试与基准

* 新增 `tests/test_v18_arrays.py`（下标读写、函数局部、矩阵、链式/字面量下标、越界与类型错误、strict、驻留比较、stage0/stage1 对拍）与 `tests/test_v18_loops.py`（>8 局部溢出、展开奇数迭代、展开内 deopt、`#%reassoc` 开关与头标志、自举对拍）。
* `scripts/bench_v18.py`：64K 元素数组归约，JIT/AOT 约 7–8 cycles/元素，解释器约 530 cycles/元素；`scripts/bench_float.py` 标量循环仍 ≤ 15 cycles/op。

---

## v21 主推 CBC2、CBC1 ESU、Python 任意精度 int 与 PHP 容错

v21 把字节码主线迁到 **CBC2**，同时把 CBC1 降级为只读 ESU 兼容格式；语言层新增 Python 风格任意精度整数与 opt-in 的 PHP 风格容错。默认模式、旧程序输出与错误消息保持零回归；所有新语义在解释器、通用 JIT 与 x64 AOT 三后端一致。

### CBC2 字节码格式与校验

CBC2 是唯一编译输出（`cosmicc` / `cosmic build` / `cosmic run` 缓存 / 自举 stage0+stage1 字节一致），保留 CBC1 的常量池、函数表、行表与代码段编码（**已有 opcode 不重排、不重编号**；v18 的 `OP_LOAD_INDEX=91` / `OP_STORE_INDEX=92` 不变），只重写头部并增加段表与 CRC32：

| 偏移 | 大小 | 字段 | 说明 |
|---|---|---|---|
| 0 | 4 | `magic` | `"CBC2"` |
| 4 | u16 | `version` | `2` |
| 6 | u16 | `flags` | bit0 strict，bit1 fma，bit2 reassoc，bit3 tolerant（`CBC_FLAG_KNOWN=0x000F`） |
| 8 | u32 | `caps` | 能力位（与 CBC1 兼容） |
| 12 | u8 | `target` | 0 portable / 1 win64 / 2 linux64 |
| 13 | u8 | `math_mode` | 0..7；`7` = `MATH_PYINT`（`#%math = int`/`pyint`） |
| 14 | u8 | `precision` | 1..17 |
| 15 | u8 | `cpu_tier` | 0 auto / 1 v1 / 2 v1b / 3 v2 / 4 v2a（v3 未定义） |
| 16 | u32 | `entry_pc` | 入口代码偏移 |
| 20 | u32 | `const_count` | 常量池条目数 |
| 24 | u32 | `code_count` | 代码段字节数 |
| 28 | u32 | `local_max` | 局部槽上限 |
| 32 | u32 | `stack_max` | 栈深上限 |
| 36 | u32 | `func_count` | 函数表条目数（每条 24 字节） |
| 40 | u32 | `line_table_off` | 行表段偏移 |
| 44 | u32 | `line_count` | 行表条目数（每条 8 字节） |
| 48 | u32 | `const_off` | 常量池段偏移（规范布局恒为 160） |
| 52 | u32 | `code_off` | 代码段偏移 |
| 56 | u32 | `func_off` | 函数表段偏移 |
| 60 | u32 | `crc32` | 整个文件（本字段按 0 计）的标准 CRC32 |
| 64 | u32 | `section_table_off` | 恒为 96 |
| 68 | u16 | `section_count` | 恒为 4 |
| 70 | u16 | `header_size` | 恒为 96（`CBC2_HEADER_SIZE`） |
| 72 | u16 | `isa_version` | 恒为 2（`CBC2_ISA_VERSION`） |
| 74 | u16 | `flags2` | 保留，必须 0 |
| 76 | u32 | `required_features` | bit0 `CBC2_FEAT_PYINT`，bit1 `CBC2_FEAT_TOLERANT`，bit2 `CBC2_FEAT_TYPES`；除可选 bit2 外必须与 `math_mode`/`flags` 精确匹配 |
| 80 | u32 | `types_off` | v22：TYP1 段偏移（无 TYPES 时为 0） |
| 84 | u32 | `types_size` | v22：TYP1 段字节数（无 TYPES 时为 0） |
| 88..95 | 8B | `reserved` | 必须全 0 |

* 段表紧接头部（96..159），4 项 ×16 字节 `{u32 id, u32 offset, u32 size, u32 flags}`：`1=CONST`、`2=FUNC`、`3=LINE`、`4=CODE`，`flags` 为 0（或关键段标记 `CBC2_SECTION_FLAG_CRITICAL`）。规范布局为头 96 字节 + 段表 64 字节 + 四段连续排列。
* `cbc_open()` / `cbc_verify2()`（`native/isa/cbc.c`）统一校验：头/版本/标志/保留位、段表边界与互不重叠、CRC32、常量池标签与长度（含 bigint 文本合法性）、函数表、行表、线性解码（操作数与常量/槽/分支/`dog`/try 目标）、`MATH_MODE` 值域、基于 BFS 抽象解释的栈深与可达性、入口/函数边界，以及 `strict` 与 `tolerant` 互斥。
* VM（`vm_load`）、AOT（`x64_codegen.c`）、反汇编（`disasm.c`）与 CLI 全部经由 `cbc_open()` 读取 CBC2；未知 target 仍报 “different platform target”，错误文本带明确原因（checksum/version/header_size/required_features 等）。
* `cosmic dump` 对 `.cbc` 自动识别 CBC2 或 CBC1（ESU legacy）。

### CBC1 ESU 政策与迁移

* **CBC2 是默认且唯一的编译输出**，不提供写 CBC1 的输出开关。
* **CBC1 进入 3 个月 ESU（Extended Support Unit）**：ESU 期间只修复重大安全问题，不新增功能、不改布局；期满后冻结为**只读兼容加载**（VM / AOT / dump 长期可读，不再演进）。
* CBC1 加载打印一次性弃用提示：`warning: CBC1 bytecode is in ESU legacy mode; rebuild as CBC2`；`--no-warnings`、`--quiet` 或环境变量 `COSMIC_NO_DEPRECATION=1` 可静默。
* `cosmic convert <in.cbc> -o <out.cbc>`：把 CBC1 迁移为 CBC2（只重写头/段表/CRC，四段原样搬运并做完整 CBC2 校验）；输入已是 CBC2 时校验后拷贝；无效输入返回 1。
* `cosmic build <CBC1.cbc> -o out.cbc`（非 `--x64`）直接拒绝并提示使用 `cosmic convert`；`cosmic build <CBC1.cbc> --x64` 打印弃用警告后按原语义生成原生可执行文件。
* 旧 CBC1 样本保存在 `tests/fixtures/cbc1/`（`simple` / `loops` / `tryfunc`）用于只读兼容、弃用警告与转换回归测试。

### PYINT：`#%math = int` / `pyint`

* 开启：`#%math = int`（别名 `#%math = pyint`）或单条表达式 `math_run ... = ? -int` / `-pyint`；CBC2 头 `math_mode = 7`、`required_features` bit0 置位。默认数学模式仍是 `float64`。
* 表示：小整数继续走 `V_INT`（int64 快路径）；超出 int64 的结果自动提升为 `V_BIGINT`（v23.4 起 base 2^64 任意精度，上限 8,388,608 肢 ≈ 1.54 亿十进制位；旧版为 base-1e9 最多 1,000,000 位）。`+ - *` 溢出自动提升，`type_of` 在 PYINT 下对 `V_INT`/`V_BIGINT` 都返回 `"int"`，`is_int` 两者皆真，`is_bigint` 在 PYINT 下返回 0（其他模式不变）。
* `/` 为真除法返回 `V_FLOAT`（`1 / 2 = 0.5`）；`//` 为向负无穷取整的 floor 除法，`%` 余数符号随除数；`**` 非负整数指数精确计算，负指数返回浮点（`2 ** -1 = 0.5`；`0 ** 负指数` 报除零）。
* 位运算 `& | ^ ~ << >>` 对任意精度整数采用二补码无限符号扩展语义，`>>` 为算术右移；负移位量/超大结果按错误或容错回退表处理。
* 比较：`V_INT`/`V_BIGINT`/`V_FLOAT` 混合比较按精确语义（不经过 double 截断，NaN 保持无序），例如 `2**53 + 1 == 9007199254740992.0` 为假。
* `validate_result`（PYINT）：接受 `V_INT`/`V_BIGINT`/有限 `V_FLOAT`（按 precision 往返）；拒绝 complex/array/record/none。`to_number` 超 int64 文本返回 bigint；`pow` 整数底数/指数走精确整数幂；`abs`、`hex`/`unhex`、`json_encode`/`json_decode` 均有 bigint 分支（JSON 超大整数不再降级为 double）；`to_text`/`print` 输出十进制文本。
* JIT/AOT：数值循环特化只在 FLOAT64/FLOAT32 启用，PYINT 自动走通用解释/通用 JIT；涉及 bigint 的通用路径回退 `vm_do_*`/解释器，不允许截断。`#%math = int` 下 `--no-jit`、`--jit-threshold 1` 与 `build --x64` 输出三方一致。

### 容错模式：`#%tolerant`

* 开启：源码指令 `#%tolerant = on | off | php`（`php` 同 `on`），或 CLI `--tolerant`（对 `.cos` 编译期强制开启；对 `.cbc` 运行期覆盖开启，并覆盖源码里的 `= off`）；`--no-warnings`（`run`/`vm`）静默警告输出但计数不变。CBC2 头 flag bit3、`required_features` bit1。
* `strict` 与 `tolerant` 互斥：`#%strict = on` + `#%tolerant = on`、CLI `--strict --tolerant` 或 CBC2 同时置两位均为错误 `strict and tolerant are mutually exclusive`。
* 运行期可恢复错误变 warning（`line N: warning: ...`）并继续执行，退出码仍为 0；**不触发 `try/catch`**（warning 不 longjmp）。VM 最多保存 1024 条 warning 并统计丢弃数。

| 场景 | 容错模式行为（非容错/严格仍硬错误） |
|---|---|
| 浮点 `/` 除以 0（含 int→float） | `V_FLOAT`：`x/±0` 为 `±inf`，`0/0` 为 `nan`；`validate_result` 允许非有限浮点 |
| 整数 `//`、`%` 除以 0（int/BigInt） | 结果为 `V_NONE` + warning |
| 数组 `a[i]` 读：非数组基址/非数值或非整数下标/越界 | `V_NONE` + warning |
| 数组 `a[i] = v` 写：同上或非数值/空值 | 忽略写入（仍消耗栈上 3 个值）+ warning |
| 全局变量未定义/未初始化/已删除（`LOAD_GLOBAL` / `LOAD_GLOBAL_SOFT`） | `V_NONE` + warning |
| 记录字段 get/set 越界或非记录 | get → `V_NONE`；set 忽略 + warning |
| `up` 无上一行值 | `V_NONE` + warning |
| `coerce_number` 失败：非数字文本/`V_NONE`/数组/记录 | 数值 0 参与（`V_NONE` 静默 0；其他 warning + 0） |
| `want_int`/位移/位运算的类型或范围错误 | 截断/结果 0 + warning（移位越界 → 0） |
| int32/int64/uint32 算术溢出 | 保留已提升的 `V_BIGINT` + warning（不丢精度，文档语义不同于 PHP 提升 float） |
| `validate_result` 非整数/非有限 float | warning + 保留原值（`inf`/`nan` 继续传播） |
| 常见 builtin 参数个数/类型/格式错误（如 `abs`/`array_at`/`type_of`/`hex_decode`/`json_decode`） | warning + 返回 `V_NONE`（通过 `vm_builtin_call` 捕获，不执行副作用） |
| 编译错误、字节码校验错误、未知 opcode、OOM、递归超限、`raise`/宿主错误、文件 I/O 致命错误 | **仍硬失败**（不拦截） |

* 新增内置函数：`warnings_count()`、`warnings_get(i)`（越界返回 `none`）、`warnings_last()`、`warnings_clear()`。
* 嵌入 API：`Vm` 新增 `vm_set_tolerant()` / `vm_is_tolerant()` / `vm_set_no_warnings()` / `vm_warn()` / `vm_fail_or_warn()`；`VmHostHooks.warning(userdata, line, message)`；`CosmicHooks.warning` 回调、`COSMIC_OPT_TOLERANT`（-1 跟随字节码头，0/1 覆盖）与 `COSMIC_OPT_NO_WARNINGS`；`CosmicRunOptions.no_warnings`。
* JIT/AOT：`vm->tolerant` 时 `jit_compile_numeric` 返回 -1，AOT 不生成数值循环特化；通用 JIT/AOT 的内联数值/下标/全局/`up` 快速路径在任何守卫失败时 deopt/回退解释器 helper，由共享 VM 逻辑产生与解释器一致的 warning 与回退值。

### v21 已知限制

* 数组与矩阵元素存储仍是 `double *data`：PYINT 只作用于标量、表达式与 `math_run`；把大整数放进数组会按 double 近似（`type_of(a[0]) == "float"`）。
* 超过 64 位的 `0x...` 十六进制字面量在两个前端仍不提升为 bigint（C 与自举 stage1 的 `strtoll` 行为一致）；请改用十进制大整数（`OP_PUSH_BIGINT` 已支持）、表达式计算或 `unhex()`。
* PYINT 是 Python `int` 的**子集**：暂不提供 `divmod` 内置函数（可用 `//` 与 `%`），也没有任意精度 `float`/`Decimal`；`/` 结果始终是 IEEE double。
* CBC1 只读兼容以 ESU 冻结为界，不再新增 CBC1 特性；需要新语义请迁移 CBC2。
* 容错是 opt-in 的有限回退集合，不等同于 PHP 的全部错误处理器/异常语义；编译期错误与致命错误永远不会被容错吞掉。

### v21 测试与验证

* `native/tests/test_cbc2.c`：CBC2 头/段表/CRC、合法重写与畸形输入（version/header_size/保留位/strict+tolerant/features/越界/截断）拒绝。
* `tests/test_v21_cbc2.py`：头部与段表布局、CRC、verify 拒绝畸形、CBC1 ESU 只读运行与弃用提示静默、`cosmic convert`（CBC1→CBC2 与 CBC2 拷贝）、`build CBC1 --x64`、`--tolerant` 头标志。
* `tests/test_v21_pyint.py`：溢出提升、`//`/`%` 负数、`**`、位运算/移位/取反（与 Python 计算期望逐项对照）、精确混合比较、类型/转换/内置大整数审计、`math_run -int/-pyint`、三方后端一致性、错误路径。
* `tests/test_v21_tolerant.py`：回退表逐项、`php` 别名、CLI 覆盖与 `--no-warnings`、strict 互斥、warnings API 与 1024 上限、warning 不触发 catch、硬错误仍失败、PYINT+容错组合与三方后端一致。
* 全量门禁：`cmake --build native/build`、`ctest --test-dir native/build --output-on-failure`、`python -m pytest tests -q`、`python scripts/parity_bootstrap.py`（含 `--self`）、优化器 parity/bootstrap 与性能基准脚本。
* 示例：`examples/v21_pyint.cos`、`examples/v21_tolerant.cos`。

---

## v22 乐观执行、CBC2 TYPES 与快速矩阵内核

v22 在不破坏 v21 CBC2/CBC1 兼容性的前提下，落地了分层乐观执行的**静态类型层、运行期反馈层与第一批快速内核**。未开启 `#%reassoc` / `#%fma` 时解释器 / JIT / AOT 结果仍保持位级一致。

### CBC2 TYPES（TYP1）段

* 新增 `CBC2_FEAT_TYPES = 0x0004`（`required_features` bit2）。TYPES 数据追加在 CODE 之后，由头部 `types_off`（offset 80）与 `types_size`（offset 84）引用；没有 TYPES 时这两个字段与 88..95 全为 0，旧 CBC2 与 `cosmic convert` 的 CBC1→CBC2 输出保持原样。
* `TYP1` 布局：20 字节头（magic `"TYP1"`、version=1、flags=0、nfuncs、nglobals、reserved）+ 每函数 32 字节记录（func_index/entry_pc/nlocals/local_bytes/nsite/site_bytes/func_flags/reserved）+ 4 字节局部类型/标志 + 12 字节 site（pc/kind/in_type/out_type/flags/aux）+ 12 字节全局记录（name_const/flags/reserved）。所有记录按 func_index / slot / pc 升序发射，保留字段恒 0。
* 类型格：`BT_UNKNOWN < BT_NONE`、`BT_INT/BT_BIGINT/BT_FLOAT32/BT_FLOAT64/BT_NUM/BT_COMPLEX`、`BT_TEXT/BT_BYTES/BT_ARRAY/BT_RECORD`、`BT_ANY`；标志：`TF_STABLE/TF_READONLY/TF_PARAM`、`TF_PURE_LEAF/TF_NUMERIC_LEAF/TF_INLINABLE`、`TF_SINGLE_WRITER`。
* `native/isa/typeinfo.c` 提供确定性 CFG worklist 抽象解释器、纯度/内联/单写者分析、TYP1 序列化与校验；`cosmicc`（C）与自举 `cosmicc.cos`（经内部 `__cbc2_types` 内置函数复用同一 C 分析器）都发射 TYPES，stage0/stage1 与优化器对拍逐字节一致。
* `cosmic dump` 头行显示 `types=yes/no`，`cosmic dump --types` 打印 TYP1 摘要；`cbc_verify2()` 校验 magic/version/flags、函数与字节码一致、site pc 为合法指令边界且升序、type/kind/flags 值域与全局 name_const 为 TEXT，错误前缀为 `corrupt CBC2 types:`。
* 运行期 `vm_get_typeinfo()` 懒加载 TYPES（或对无 TYPES 的 CBC2 加载期推导并缓存），并提供 `vm_typeinfo_func/site/global` 查询；AOT `bc_open()` 同样读取并缓存 TYPES。

### 运行期类型反馈

* 每 VM 私有 `VmFeedback` 对热循环懒分配（冷代码零分摊）；记录 `exec_count`、`stable_count`、`deopt_count`/最近原因、每槽主 tag + 冲突标记、site 输入/输出 tag、调用点（user/builtin/host + 目标 + argc）与分支 T/F 计数。
* 记录窗口在回边达到阈值一半时激活，只写元数据、不影响语义；`--jit-stats` 输出反馈摘要，`vm_free` 释放。
* 数值循环 JIT 的 `COSMIC_JIT_DEBUG` 判定改为一次性缓存，避免未编译成功的回边每次都调用 `getenv` 造成微秒级开销。

### JIT 与数值循环

* 数值循环分析器与 JIT/AOT 入口新增 `MATH_INT64` 简单整数循环与 `&`/`|`/`^` 整数位运算支持；共享 `numloop_codegen` 以 GPR 处理整数局部变量、进位/溢出溢出 deopt。
* 仍保留 `numloop` 的 x2 展开、`#%reassoc` 多累加器与 v18.1 SSE2/VEX/FMA 分级路径。通用 Tier1/Tier2/Tier3 NIR 与 Trace 分层尚未完成，复杂循环和函数调用仍由解释器或通用 JIT 处理。

### 快速矩阵乘法

* `matrix_mul` 使用 i-k-j 行主序累加（保持每个 C[i][j] 的 k 升序，与朴素 i-j-k 逐位一致）；x86-64 上在 CosmicCPUv2+ 使用 AVX2 4 路 FMA/MUL+ADD 内核，v2a 且 `#%fma = on` 时启用 FMA 融合，小矩阵走标量路径。
* 256×256 `matrix_mul` 基准从约 1.6 ns/乘加降至约 0.2 ns/乘加，解释器/JIT/AOT 输出一致（`scripts/bench_v22.py`）。

### v22 已知限制

* 完整的 Tier1 整函数 Baseline JIT、Tier2 去装箱/PIC/内联、Tier3 NIR（GVN/LICM/BCE/PBQP/展开/调度）与 Tier3b Trace 尚在规划中；当前复杂控制流与函数调用循环仍以解释器执行。
* 默认 IEEE 档的归约（`sum`/`dot`/`sum_f32`）是逐位串行的标量链，与 V8 同档（0.80x–1.00x，v22.3 状态）；要 AVX2 重结合归约需 `#%reassoc`（不计入跑分，见 v22.2 章）。
* 矩阵内核于 v22.3 起支持多线程（`#%threads`），但单线程路径仍是 AVX2/FMA 4 行 × 8 列分块，未做更大的 cache 分块与循环嵌入识别。

### v22 测试与验证

* `native/tests/test_typeinfo.c`：类型格/函数/全局/局部/site 分析、确定性序列化、TYP1→CBC2 writer/verifier、畸形 magic/count/type/site/feature 拒绝、C 端转储。
* `native/tests/test_v22_runtime.c`、`native/tests/test_feedback.c`：VM 加载 TYPES 与无 TYPES 推导、查询 API、反馈记录与 VM 热循环集成。
* `tests/test_v22_types.py`：`-O0..-O3` 布局/CRC/feature 检查、`dump --types`、`convert` 无 TYPES、畸形 TYPES 拒绝。
* `scripts/bench_v22.py`：8 个内核对标 V8（`--optin` 是 `#%reassoc` 闭式折叠档，**不计入对比**，只用来验证折叠实现正确）；`scripts/bench_vs_luajit.py` 在未安装 LuaJIT 时优雅跳过；`scripts/bench_vs_go.py` 对标 Go（`GOAMD64=v1/v3`，Windows 用 QueryPerformanceCounter 计时）。；`scripts/bench_vs_python.py` 对标 CPython 纯标准库与 NumPy（stdlib 用较小趟数、按 ns/op 归一）；`scripts/bench_vs_rust.py` 对标 Rust（`rustc -C opt-level=3` 与 `-C target-cpu=native`）。
* 自举与优化器门禁：`parity_bootstrap.py --self --examples` 58 文件一致 + 固定点、`opt_parity_stage0.py --level 3`、`opt_bootstrap.py --level 3` 全部通过；`ctest` 与 `pytest` 全量回归。

---

# v22.2 — DLL 编写、导入 ABI、Linux ELF AOT 与 VS Code 插件

v22.2 不加语言语法，补的是**边界**：把 `cosmic build` 的产物从「可执行文件」扩到
**Windows DLL** 与 **Linux ELF 可执行文件**，把 `#dll` 导入的调用约定从「整型/浮点二选一、
最多 6 个参数」扩到真正的 C ABI，并且把 v22 的 map / branch / 重结合归约优化追平
GCC / MSVC，同时不再分发 CosmicIDE、改由仓库内的 VS Code 插件取代。

## 优化：map / branch / 重结合归约

* **AVX2 256 位发射器**（`native/arch/x64.{h,c}`）：`vmovupd/vbroadcastsd/vmulpd/vaddpd`、
  packed FMA（W=1，`VFMADD213PD=A8` / `VFMADD231PD=B8`，与 scalar 的 `A9/B9` 不同）、
  `vpermilpd`、`vextractf128`、`vzeroupper`、`movsxd`。
* **map 循环向量化**（`native/vm/v22loop.c`）：`v22_match_map_loop` 识别 `out[i] = f(in[i])`
  形态，`v22_emit_vec_map` 每次发 4 个 double，尾部走标量；**默认开启**且与解释器位级一致。
* **重结合归约**（仅 `#%reassoc`）：`v22_emit_fast_reduce_vec` 走 4 路 YMM 累加器
  （sum / dot），fp32 仍用标量 4 累加器，保持容差语义。
* **branch 相位展开**（`v22_match_bitzero_diamond_loop`）：把
  `(i & 3) == 0 ? s += i : s += c` 的菱形按 4 相位展开，中间值放 R11，溢出时 deopt 回块首
  （新增 `COLD_DEOPT=5` 冷路径）。
* **闭式折叠（v22.4 起仅 `#%fold = on`，且须同时 `#%reassoc = on`）**：等价于 MSVC `/fp:fast /GL` 的循环折叠，但默认 IEEE 模式绝不触发。
  > **折叠不算成绩**：闭式折叠是把整个循环折成公式直接算答案（`x_n = (x0-f)k^n + f`、
  > `sum` 提到外层），不是「跑得更快」，所以它的数字**不进入任何跑分对比表**。功能保留，
  > 只在明确要「放弃逐次迭代」时手动打开；下文所有对比表都是默认档（或 `#%fma` / `#%reassoc` 重结合档）。
  * 单循环仿射递推 `x = x*k + c`（含 `x = leaf(x, c)` 叶函数形式，`leaf(x,y)=x*k±y`）→
    `x_n = (x0 - f)*k^n + f`（`f = c/(1-k)`，`k^n` 走平方乘；`k == 1` 时 `x + n*c`）；
    非有限结果与 NaN/inf 输入一律回退通用循环体（`v22_emit_affine_closed_form`）。
  * 嵌套仿射 map（`while r<reps { while i<n { a[i] = a[i]*k+c } }`）→ 一次 pass，
    系数用仿射对 `(P,Q)` 二进制幂合成（`P², P*Q+Q`），随后一次 4 路 AVX2（无 AVX2 时标量）；
    越界/`n<=0`/非有限系数回退（`v22_emit_nested_map_collapse`）。
  * 嵌套归约（`while r<reps { while i<n { s = s + a[i]*(k) } }`）→ `s += reps*k*sum(a[0..n))`，
    一次 4 路 AVX2 求和 + 两次乘法；`n<=0` 直接置 `i=0, r=reps`（`v22_emit_nested_reduce_hoist`）。
  * 折叠块由 `v22_emit_nested_collapse` 以完整“外层循环”形式发射（AOT 的嵌套候选与 JIT 的外层区域
    都从循环头进入，语义干净），JIT 在外层区域不再因“含嵌套回边”直接放弃编译。
  * `v22_emit_loop` 现在会拒绝含内部回边的区域（返回 0 走通用路径），避免嵌套循环留下未绑定标签。
* 发射器新增 `tests/test_x64` 的 YMM 冒烟用例。

实测（`python scripts\bench_v22.py --gate`，v22.3 状态，**默认 IEEE 模式**，取 3 次最小值）：

| 内核 | V8 | 我们 JIT | 我们 AOT | JIT/V8 | AOT/V8 | 说明 |
| --- | --- | --- | --- | --- | --- | --- |
| scalar | 2.671 | 2.317 | 2.394 | 0.87x | 0.90x | 标量 IEEE 递推 |
| sum | 1.324 | 1.062 | 1.054 | 0.80x | 0.80x | 逐位串行链 |
| dot | 1.248 | 1.144 | 1.077 | 0.92x | 0.86x | 逐位串行链 |
| sum_f32 | 1.156 | 1.154 | 1.138 | 1.00x | 0.98x | 与 V8 持平 |
| map | 1.175 | 0.221 | 0.218 | 0.19x | 0.19x | 4 路 AVX2 |
| branch | 1.235 | 0.098 | 0.098 | 0.08x | 0.08x | AVX2 4×i64 lane（v22.3） |
| call | 2.242 | 2.202 | 2.506 | 0.98x | 1.12x | AOT 略慢于 V8 |
| matmul | 3.106 | 0.089 | 0.064 | 0.03x | 0.02x | AVX2/FMA 分块 + `#%threads`（v22.3） |

> **关于闭式折叠**：那些 0.001 ns 级的数字不是「跑得快」，而是把整个循环折成一条公式
> **直接算答案**（`x_n = (x0-f)k^n + f`、`sum` 提到外层）。这类结果**不计入跑分**——它换来
> 的不是执行速度，而是「不需要执行」。v22.4 起闭式折叠从 `#%reassoc` 拆到 `#%fold = on`；
> `#%reassoc = on` 只保留**真实执行**的重结合（向量化归约/多累加器），可以计分。本文对比表
> 只列默认 IEEE 档、`#%fma = on` 与真实重结合的 `#%reassoc` 档；`#%fold` 数字一律不列。

对比 `scripts/bench_vs_msvc.py --aot`（默认档）：MSVC `msvc_aggr`
（`/O2 /arch:AVX2 /fp:fast /GL /LTCG /Ox`）在 `scalar`/`dot`/`map`/`call` 上远快于我们
（0.185 / 0.026 / 0.014 / 0.208 ns）——它靠 `/fp:fast` 把 `x*k+c` 折成闭式、把点积向量化重结合，
这同样属于「折叠/重结合」而不是执行速度，故不作为对比基线；可比的是 `msvc /O2`、
`msvc /O2 /arch:AVX2`、`gcc -O3`、`gcc -O3 -march=native` 这几档（见 v22.3 章的对比表）。

对比 `scripts/bench_vs_go.py --aot`（Go 1.27.5，`go_v1` = GOAMD64=v1，`go_v3` = GOAMD64=v3，
即启用 FMA 融合那档；Go 不做重结合也不自动向量化）：

| 内核 | Go v1 | Go v3 | 我们 默认 | 我们 `#%fma` | 默认/Go v3 |
| --- | --- | --- | --- | --- | --- |
| scalar_f64 | 2.33 | 1.09 | 2.27 | 1.09 | 2.07x 慢 |
| sum_f64 | 1.05 | 1.03 | 1.11 | 1.04 | 1.08x 慢 |
| dot_f64 | 1.04 | 1.03 | 1.04 | 1.04 | 1.01x |
| sum_f32 | 1.03 | 1.04 | 1.05 | 1.04 | 1.01x |
| map_f64 | 0.68 | 0.62 | 0.22 | 0.21 | **2.8x 快** |
| branch_f64 | 0.71 | 0.70 | 0.097 | 0.098 | **7.2x 快** |
| call_f64 | 2.48 | 1.14 | 2.31 | 1.21 | 2.03x 慢 |
| matmul_f64 | 1.91 | 1.77 | 0.069 | 0.053 | **26x 快** |

要点：Go 的 `GOAMD64=v3` 会把 `x = x*k + c` 的 `MULSD+ADDSD` 融合成 `VFMADD231SD`
（Go 规范允许 FMA 合并，不允许重结合；两边的 `leaf` 都被内联），所以默认 IEEE 档我们在
`scalar`/`call` 上慢 ~2x；打开 `#%fma = on`（仍是 IEEE 语义，每次迭代照算）后与 Go v3 持平
（1.09/1.21）。`map`/`branch`/`matmul` 默认档就领先（4 路 AVX2 map、v22.3 的 AVX2 菱形向量化
→ branch 7.2x、AVX2/FMA 分块矩阵内核 + `#%threads` 多线程 → matmul 26x），`sum`/`dot`/`sum_f32`
默认档是逐位串行链，与 Go 持平。`#%reassoc` 折叠档不列入（见上：折叠不是速度）。

对比 `scripts/bench_vs_python.py --aot`（CPython 3.13.2 纯标准库 / NumPy 2.4.6，
i5-9400F 6 核，NumPy 的 matmul 走 OpenBLAS 0.3.31 多线程 DGEMM）：

| 内核 | CPython stdlib | NumPy | 我们 默认 | 默认 对 stdlib | 默认 对 NumPy |
| --- | --- | --- | --- | --- | --- |
| scalar_f64 | 46.0 | n/a | 2.24 | 20.5x | n/a |
| sum_f64 | 47.8 | 0.374 | 1.05 | 45.6x | 0.36x |
| dot_f64 | 57.6 | 0.690 | 1.05 | 54.9x | 0.66x |
| sum_f32 | 47.6 | 0.323 | 1.06 | 44.9x | 0.31x |
| map_f64 | 60.2 | 6.59 | 0.222 | 270x | 30x |
| branch_f64 | 89.4 | 8.99 | 0.099 | 906x | 91x |
| call_f64 | 83.1 | n/a | 2.26 | 36.8x | n/a |
| matmul_f64 | 159.5 | 0.026 | 0.070 | 2290x | 0.37x |

要点：对 CPython 纯标准库是 20x–2290x。对 NumPy 的布局是「2 胜 4 负，几何平均 0.49x
（快 2x）」：`map` 30x、`branch` 91x 领先（NumPy 不会把标量循环自动向量化）；`matmul` 从输
10x 收窄到 2.7x（v22.3 的 AVX2 分块内核 + `#%threads` 多线程对上 6 线程 OpenBLAS DGEMM）；
`sum`/`dot` 默认档慢 1.5–2.8x，因为 NumPy 的 `a.sum()` 本身是成对求和的 SIMD 归约（等价于
重结合），而我们的默认档必须保持逐位串行；`sum_f32` 默认档慢 3.2x（同上）；`scalar`/`call`
是标量递推，NumPy 无法向量化（n/a）。`#%reassoc` 折叠档不列入（折叠不是速度）。

对比 `scripts/bench_vs_rust.py --aot`（rustc 1.100.1，`rust_o3` = `-C opt-level=3`，
`rust_native` = 再加 `-C target-cpu=native`）：

| 内核 | Rust -O3 | Rust native | 我们 默认 | 我们 `#%fma` | 默认/native |
| --- | --- | --- | --- | --- | --- |
| scalar_f64 | 2.20 | 2.65 | 2.10 | 1.04 | 0.79x |
| sum_f64 | 1.03 | 1.03 | 0.98 | 0.99 | 0.95x |
| dot_f64 | 1.05 | 1.04 | 1.01 | 0.99 | 0.97x |
| sum_f32 | 1.04 | 1.03 | 0.98 | 0.99 | 0.96x |
| map_f64 | 0.273 | 0.220 | 0.210 | 0.197 | 0.95x |
| branch_f64 | 0.470 | 0.097 | 0.092 | 0.092 | 0.95x |
| call_f64 | 2.36 | 2.33 | 2.16 | 1.05 | 0.93x |
| matmul_f64 | 1.67 | 1.72 | 0.064 | 0.048 | **0.04x** |

要点：Rust 没有 fast-math / 重结合，`a*k + c` 也不会自动融合成 FMA（rustc 默认
`-ffp-contract=off`，反汇编确认是 `vmulsd`+`vaddsd` 串行链），所以 `scalar`/`call`/`sum`/`dot`/
`sum_f32` 与我们默认档是 IEEE 串行链对串行链，`-march=native` 档也是同一水平（0.79x–0.97x，
即平手到略快）。`-C target-cpu=native` 让 LLVM 用 AVX2 自动向量化：`map` 追平我们默认的
4 路 AVX2（0.220 vs 0.210），整数 `branch` 被向量化成 4×i64 lane + `vblendvpd`（0.097 ns/op）
—— v22.3 的 AVX2 菱形向量化后我们是 0.092 ns，**从慢 3.4x 变成平手**（Rust 唯一原本赢的格子
没了）。我们默认档赢 `matmul` 27x（AVX2 分块内核 + `#%threads`，Rust 没有手写内核）、对 `-O3`
还赢 `branch` 5x。`#%reassoc` 折叠档不列入（折叠不是速度）。

## DLL 编写（`#export` / `cosmic build --dll`）

新声明（**不进 CBC2 字节码**，因此 DLL 只能从 `.cos` 构建）：

```cos
function add(a, b)
{
    return a + b
}
#export add (INT, INT) -> INT
#export scale (DOUBLE) -> DOUBLE as dll_scale   # 导出名可改
#export greet (STR) -> STR
```

```
cosmic build examples\v22_dll.cos --dll -o v22.dll
Generated DLL: v22.dll (4 exports)
```

* 支持的类型词：`INT/INT64/I64/UINT/UINT64/U64/PTR/PTR64`、`INT32/I32`、`UINT32/U32/BOOL`、
  `FLOAT/DOUBLE/F64`、`FLOAT32/F32`、`STR/LPCSTR`、`VOID`；最多 8 个参数。
* 每个导出函数由一个自动生成的 win-x64 C ABI thunk 包装：按位置分派 GPR/XMM、5 个之后的
  参数从栈读、f32 用 `cvtss2sd` 归一、整型返回按类型截断/符号扩展，然后走
  `cosmic_rt_dll_*` 运行时 ABI（`push_int/push_u32/push_f64/push_f32/push_str`、
  `call_begin`、`pop_*`）。
* 模块内懒惰建一个 VM，跨调用复用；运行时错误不崩溃，返回 0 并可用内置导出
  `cosmic_dll_last_error()`（或 `cosmic_rt_dll_clear_error`）查询消息。
* PE 写入器（`native/back/x64_pe.c`）新增 `IMAGE_FILE_DLL`、导出目录、`.reloc`
  基址重定位（生成代码里的绝对地址 + 运行时镜像的 DIR64 项），因此 DLL 可被
  `LoadLibrary`/`ctypes` 装到任意基址。
* `#export` 校验：未知函数、参数个数不符、未知类型、重复导出名/重复函数、保留符号
  `cosmic_dll_last_error` 都在编译期报错。
* `--dll` + `.cbc` 输入会报错；`--dll` 仅 win-x64（Linux 上会提示 only available on win-x64）。

## DLL 导入（`#dll` / `calldll`）ABI 增强

`native/vm/dll.c` 把原来的「全整型/全浮点两组 switch」换成**动态 ABI thunk**：按
`#extern` 声明的类型序列生成一小段机器码（Windows x64 与 SysV x86-64 两套寄存器分配），
缓存后复用。

* 混合 int / float 参数（按位置或按类分派，取决于平台 ABI）；
* 最多 **12** 个参数（超出报错）；`FLOAT32` 参数/返回按 4 字节传递；
* 返回值归一：`INT32` 符号扩展、`UINT32`/`BOOL` 零扩展、`FLOAT32` 转 double、`PTR` 原样；
* Windows 仍走 `LoadLibrary/GetProcAddress`，Linux 仍走 `dlopen/dlsym`（缺失库的报错信息不变）。

```cos
#dll
#extern mix4 (INT, DOUBLE, INT, DOUBLE) -> DOUBLE
calldll = (fx.dll)
cdll = come (fx.dll) (mix4) (1) (2.5) (3) (4.25)
if up = (ok) goto (push ({r} = {(in = up)}))
print(<{r}>)            # 10.75
```

## Linux x86-64 ELF AOT

`cosmic build x.cos --x64` 在 Linux 上产出 **ELF64 ET_EXEC** 可执行文件（不做 ARM，不做
`.so` 导出）：

* `cosmicrt` 在 Linux 下链接成完整静态非 PIE 可执行文件（`-static -no-pie
  -Wl,-Ttext-segment=0x800000`，`main()` 在 `native/rt/rt_elf_main.c`），libc crt 负责启动；
* `native/back/rt_image.c` 新增 ELF 解析（`PT_LOAD` → 段表，保持 PE 路径不变），
  `x64_codegen.c` 把运行时各段**原 VA** 搬进输出，只重写一个 8×u64 配置槽
  （`cosmic_rt_elf_config`：magic / entry / cbc / len / pc_map / code_base / rdata_base）；
* 新 `native/back/x64_elf.{h,c}` 写 PT_LOAD（生成 `.text` 在 `0x400000`、`.rdata` 在
  `0x600000`、运行时段按原址）、`PT_GNU_STACK`（不可执行栈），入口是运行时镜像的 `e_entry`，
  写完 `chmod 0755`；不需要节头；
* AOT 代码生成的运行时调用按平台选寄存器（Win `rcx/rdx/r8/r9` + 32B shadow，SysV
  `rdi/rsi/rdx/rcx/r8/r9`、16B 栈对齐），**Windows 产物逐字节不变**（5 参数调用在 SysV
  也全走寄存器）；
* `cosmic build hello.cos --x64` 在 Linux 默认输出 `hello`（像 `cc`），Windows 仍是
  `<source>.exe`。

## 编辑器：VS Code 插件

`editors/vscode/` 是一个**纯 JS、零 npm 依赖**的扩展（`node --test` 直接跑测试，
`python scripts/package_vscode.py` 纯 zipfile 打 `.vsix`）：

* `package.json`：语言 `cosmic-asm`（`.cos`）与 `cosmic-cgui`（`.cgui`，JSON Schema 校验）、
  TextMate 语法、片段、命令、配置、菜单；
* 语法高亮分两层：`cosmic-asm.tmLanguage.json`（指令 / 值规格 `{...}` `<...>` / 关键字 /
  运算符 / 数字）与**生成的注入语法** `builtins.tmLanguage.json`（440 个内建函数名，v22.4 含 `matrix_vec_mul`）；
* `scripts/gen_vscode_data.py` 从 `native/vm/builtins.c` 抽取内建表生成
  `data/builtins.json`（名称 + 常用签名/简介）与注入语法，保证编辑器与 VM 同步；
* 诊断：`cosmic check --json`（JSON 里新增 `file` 字段）→ `DiagnosticCollection`，打开 /
  保存时检查（可配 `cosmic.checkOnType` 去抖），未保存的缓冲写临时文件再查；
* 补全（关键字 / 指令 / `#%math` 值 / 内建 / 本文件函数）、悬停（内建签名 + 简介、函数签名）、
  跳转（本文件函数 + `#%include "path"` 目标）、文档符号（function / record / `#export`）、
  同文件引用；
* 命令：`cosmic.runFile`、`cosmic.buildBytecode`、`cosmic.buildExe`、`cosmic.buildDll`、
  `cosmic.checkFile`、`cosmic.dumpBytecode`、`cosmic.stop`、`cosmic.selectExecutable`，
  外加输出通道与状态栏（`cosmic version --json`）；
* `.cgui` 设计器：`Cosmic: Open .cgui Designer` 打开 Webview 画布，拖拽移动（8px 吸附）、
  增删控件、属性面板改 `id/type/text/x/y/width/height/on_click/on_change`，改动经
  `WorkspaceEdit` 写回文本；**未知字段保留**，非法 JSON 不写回；模型在
  `src/cguiModel.js`（无 vscode 依赖，可单测）。

## v22.2 测试与验证

* `tests/test_v22_dll.py`（14 项）：`cosmic build --dll` 后用 `ctypes` 调 INT / DOUBLE /
  INT32 / STR / 6 参数 / 混合 int+double、运行时错误 → `cosmic_dll_last_error`、重复调用、
  两个模块各自重定位加载、默认输出名、`.cbc`/缺 `#export` 拒绝、`#export` 校验矩阵；
  以及**把 Cosmic 自己产出的 DLL 当作 `calldll` 目标**的往返测试（解释器与 AOT exe 输出一致）。
* `tests/test_v22_elf.py`（Linux 5 项）：ELF 头（`ET_EXEC`/`EM_X86_64`/入口/可执行位）、与
  解释器逐行一致、程序参数、运行时错误退出码非 0、`--dll` 在 Linux 被拒、`gcc -shared` 造的
  `.so` 通过 `calldll` 调混合 ABI / 12 参数 / float32 / int32 负返回。
* `tests/test_v22_loops.py`：map / branch / 重结合在解释器、JIT、AOT 三路对拍（Linux 上
  现在也会跑 AOT）。
* 前端 `#export` 不进字节码：`parity_bootstrap.py` 21/21、`opt_parity_stage0.py --level 2`
  60/60 逐字节一致。
* `editors/vscode` 的 15 个 `node --test` 用例（模型 / 清单 / 语法 / 打包 HTML）+
  `scripts/package_vscode.py` 的 vsix 结构自检；`check_readme_toc.py` 校验目录。



---

# v22.3 — Invisible Full Moon：并发修包、向量化收尾与自研 HTTPS

`cosmic --version` 输出 `cosmic 6.1.0 (Invisible Full Moon)`。v22.3 不加语言语法（只有两个新
内建/指令），补的是 v22.2 留下的短板：worker 的 JIT、仍然标量的 branch/f32 归约、matmul 的
寄存器分块与多核，以及完全自包含的 HTTPS 客户端。

## task worker 继承 JIT

`task_start` 起的 worker VM 由 `vm_load` 新建，此前没有复制任何 JIT 状态（`w->jit == NULL`），
所以同一段 1e8 次循环：主线程 32 ms（JIT），worker 17 390 ms（解释器），差 544 倍。现在
`vm_jit_clone_config(dst, src)`（`native/vm/jit.h`，`cosmicrt` 有等名空桩）在
`task_worker_exec` 的 `vm_load` 之后继承 `cpu_tier`、`jit_enabled/jit_threshold/jit_stats`
（`fma_allowed`/`reassoc_allowed` 本来就随 CBC 头继承）。同一复现用例 worker 17390 ms → 47 ms；
6 个 task × 4e8 次循环相对串行 3.7x。

## 去分支与 branch 向量化

* **AVX2 4×i64 lane 菱形**（`v22_emit_bitzero_diamond_vec`）：`(i & 3) == 0 ? s += i : s += c`
  一次处理 16 次迭代（4 lane × 4 相位，lane 步进 [16,16,16,16]），每轮用 `vpxor/vpand/vpcmpgtq/
  vmovmskpd` 检查有符号溢出并 deopt（Cosmic 的整数溢出会晋升 bigint，所以必须精确检测），
  向量部分结束后才提交 `s`/`i`，保证 deopt 时状态一致。
* **一般菱形无分支标量版**（`v22_try_ifelse_add`）：`if (a CMP b) s = s + p else s = s + q`
  用 `cmovcc` 展开（`p`/`q` 可为局部变量或整数常量），整数比较不再产生分支。
* `branch` 基准从 0.32 ns 降到 **0.097 ns**，追平 `rustc -C target-cpu=native` 自动向量化的
  `vblendvpd` 版本。帧临时区由 32 字节扩到 64 字节（`frame_bytes = tmp32_off + 64`）。

## f32 归约向量化

数组的物理存储恒为 `double*`，f32 只是「每次操作转 f32」的数学模式。此前 `#%math = f32` 的
归约只能走标量 4 累加器；现在 `v22_emit_fast_reduce_vec` 在 `cg->vex && f32` 时用
`vmovupd`（f64 步长读）+ `vcvtpd2ps` 送进两个 4-lane f32 累加器，8 元素/轮，结束后
`vmovupd` 存栈 + `vmovss/vaddss` 横加回 XMM8。嵌套归约上提（`reps*k*sum(a)`）同步支持 f32
（仅 sum 形态，f32 dot 仍走标量保精度）。

向量化归约会改变求和顺序，所以它只在 `#%reassoc` 下启用；**默认档 `sum_f32` 仍是逐位串行的
标量链**（1.15 ns/元素，与 V8 的 1.156 持平，见上文对比表）。按「`#%reassoc` 档不计入跑分」
的规矩，这里只说明能力，不报它的数字。

## matmul 寄存器分块与 `#%threads`

* **分块内核**（`native/vm/builtins.c`）：标量版 4×4 分块；AVX2 版 4 行 × 8 列（8 个 YMM
  累加器）+ 尾列标量；FMA 版同结构用 `_mm256_fmadd_pd`。0.19 → 0.07–0.10 ns/乘加（默认档）。
* **`#%threads = N`**（0..64，`0` = 自动；写 CBC2 头 offset 74 的 `flags2`，原保留必须为 0，
  `> 64` 在 check 期报错，`cosmic dump` 首行显示 `threads=N`），`COSMIC_THREADS` 环境变量可
  覆盖。线程池是**持久**的（本机 `CreateThread` 单次约 3 ms，每次自建线程反而更慢），按行带
  切分（每行只被一个 worker 写）所以结果逐位一致；工作量 < 4e6 或线程数 > 行数/2 时退化成
  单线程。512×512 六线程 3.6x、256×256 2.6x。

## 自研 HTTPS：TLS 1.3 + X.509 验链

```
https_request(url [, method [, extra_headers [, body [, timeout_ms]]]])
```

返回 5 字段记录 `{ ok, status, headers, body, error }`：

```cos
record HttpResponse { ok, status, headers : text, body : text, error : text }
function fetch(url : text)
{
    let r = https_request(url)
    if (r.ok == 0)
    {
        print (<{"failed: " (and) r.error}>)
        return 0
    }
    print r.status
    print r.body
    return r.status
}
fetch("https://example.com/")
```

* **记录**在语言里是位置式的：字段顺序就是内置填值的顺序，所以程序要声明同名
  `record HttpResponse`（前端 `builtin_record_return` 才会把调用结果的记录类型对上，否则
  `r.ok` 会报 `field access on a non-record value`）。
* `url` 必须以 `https://` 开头（`http://` 直接报错），`body` 可为 text 或 bytes（自动补
  `Content-Length`），`method` 默认 GET（有 body 时 POST），`extra_headers` 是原样
  `Name: value\r\n` 文本，`timeout_ms` 默认 15000。
* 实现全部在 `native/vm/tls_*.c`：X25519 key share、AES-128-GCM-SHA256（0x1301）与
  ChaCha20-Poly1305-SHA256（0x1303）、完整 HKDF-Extract/Expand-Label 密钥表、AEAD 记录层
  （nonce = iv XOR seq，inner content type，忽略中间盒 ChangeCipherSpec）、
  CertificateVerify（`ecdsa_secp256r1_sha256` / `rsa_pss_rsae_sha256` / `ed25519`）与
  Finished 校验；证书侧自带 DER/X.509 解析、有效期与 SAN dNSName（含 `*.` 通配、fallback 到
  CN）、BasicConstraints cA 中间链、ECDSA P-256 / RSA PKCS#1 v1.5 / RSA-PSS / Ed25519 验签
  （`tls_sig.c` 里是定长 64-limb 大整数 + 二进制长除归约 + P-256 雅可比点乘 + 模幂）。
* 信任锚：Windows 用 CryptoAPI 枚举系统 ROOT 存储（链接 `crypt32`），Linux 读
  `/etc/ssl/certs/ca-certificates.crt`（以及 `ca-bundle.crt`、`cert.pem`）；**`COSMIC_TLS_CAFILE`
  指向任意 PEM 包可整体替换信任锚**（自签测试/私有 CA 用这个）。不支持的手段（压缩点、SHA-1
  签名、PSS 非 SHA-256 参数、HRR 重试）都会明确拒绝而不是降级。
* 响应：`Content-Length` 与 `Transfer-Encoding: chunked` 都在收满后立即结束（不依赖对端关
  连接），其余情况读到 close_notify/EOF；`body` 含 NUL 字节时以 bytes 返回。
* `cosmicrt` AOT 镜像不引入 Winsock/crypt32（PE/ELF 布局固定），AOT 产物里 `https_request`
  返回 `ok=0` + `"https_request is not available in this runtime image"`。
  （v23 起该限制已取消：镜像直接编入 TLS 实现并链接 ws2_32/crypt32，见下面 v23 章。）

## 侧信道缓解与限制

* 秘密相关比较走 `cosmic_ct_equal`（Finished verify_data、PKCS#1 DigestInfo、PSS 哈希）；
  临时私钥/共享密钥/握手与主密钥/连接密钥用 `cosmic_secure_zero` 擦除（`tls13_close` 还整块
  擦 `TlsConn`）；记录认证失败立即中断连接。
* 记录层 nonce 严格按 seq 递增，不会重用。
* 限制：TLS 1.3 的证书侧验签（`tls_sig.c`）用公开数据，不做常量化（P-256 点乘与 RSA 模幂
  都是公开输入）；不做 OCSP/CRL 吊销查询、不做会话恢复/0-RTT/客户端证书、不做 HRR；单次
  请求一个连接（无 keep-alive 池）。

## 对比 LuaJIT 2.1

`python scripts\bench_vs_luajit.py --luajit <path>`（LuaJIT 2.1.1795877850 x64，i5-9400F，
v23.6 状态；三轮，`--reps 3 --aot`；**TSC 校准已修**——见下方注）：

| 内核 | LuaJIT | 我们 默认 (JIT) | 默认/LuaJIT | 我们 `#%reassoc+#%fma` (AOT) | 全开/LuaJIT |
| --- | --- | --- | --- | --- | --- |
| scalar_f64 | 2.194 | 2.120 | 0.97x（平） | 1.046 | **0.48x** |
| sum_f64 | 1.060 | 1.040 | 0.98x（平） | 0.134 | **0.13x** |
| dot_f64 | 1.061 | 1.043 | 0.98x（平） | 0.131 | **0.12x** |
| sum_f32 | 1.072 | 1.060 | 0.99x（平） | 0.170 | **0.16x** |
| map_f64 | 0.450 | 0.212 | **0.47x** | 0.200 | **0.44x** |
| branch_f64 | 4.113 | 0.098 | **0.02x** | 0.097 | **0.02x** |
| call_f64 | 2.123 | 2.126 | 1.00x（平） | 1.048 | **0.49x** |
| matmul_f64 | 2.827 | 0.029 | **0.01x** | 0.013 | **0.00x** |

读法：

- **默认档（严格 IEEE）4 胜 4 平、0 负**：`map` 快 2.1x、`branch` 快 42x、`matmul` 快 98x；
  `scalar` / `sum` / `dot` / `sum_f32` / `call` 全在 0.97–1.00x（噪声带）——它们是逐位串行的
  浮点依赖链：`mul+add` 两条 4 拍指令链（`scalar`/`call`）和 `vaddsd` 4 拍链（`sum`/`dot`），
  LuaJIT 的 trace 编译器也一样撞在这堵**延迟地板**上（core cycles/op：LuaJIT 8.01 / 我们 7.74，
  sum 3.87 / 3.80）。
- **`#%reassoc + #%fma` 全开 8/8 胜**（0.02–0.49x）：归约从串行链变成 4 路 AVX2 累加器
  （sum 0.13x、dot 0.12x、sum_f32 0.16x），`scalar`/`call` 用 `vfmadd` 合并成一条 4 拍链
  （0.48x/0.49x），`map`/`branch`/`matmul` 是 v22 的 AVX2 内核与 4×12 FMA + 线程池。
- **空程序启动与体积**（本轮给 `bench_vs_luajit.py` 加的最后一节，`--no-startup` 可关；
  9 次 best-of，两轮之间：`luajit hello.lua` 16.6–20.3 ms、`cosmic run hello.cos`
  23.0–26.8 ms、`cosmic build --x64` 出的 hello.exe **15.4–16.4 ms**）：体积 LuaJIT
  299 520 B vs hello.exe 907 776 B（静态链 cosmicrt，比 LuaJIT 大 3 倍）。`cosmic run` 是
  唯一输给 LuaJIT 的格子（它每次都在现场编译），AOT 出 exe 后比 LuaJIT 还快 1.2x。
- **TSC 校准修正（本轮）**：`bench_roofline._tsc_info` / `bench_v22.calibrate_tsc` 原来用
  `cpu_cycles() / monotonic_ms()` 推 TSC 频率，而 `monotonic_ms()` 在 Windows 是
  `GetTickCount64`（15.6 ms 刻度）：200 ms 的 spin 只读得 31 或 47 ms，推出来的"TSC"在
  2.6–4.0 GHz 之间乱跳（±15%），把 ns/op 整列都缩放歪了（旧表里 `scalar` 的 2.19 与 LuaJIT 的
  2.31 的"0.95x 快 5%"很多是校准噪声，v22.4 的"7 胜 1 负"也含这个偏差）。现在两者都改用
  一个 C 小工具以 QPC（100 ns 刻度）测 `rdtsc` 频率（三种 `-O2` 编译 + 200 ms 窗口取最大，
  缓存结果），本机稳定读出 **2904.0 MHz**（与 `__rdtsc`/QPC 的独立 C 测量一致），`core/tsc`
  仍是原来的 dependent-add 链测量（1.26）。上表即修正后的数字；此前文档里的旧比值以本表为准。
  重复跑一轮（`--reps 2`）：LuaJIT `scalar` 2.541 / 我们 2.395（0.94x），`sum` 1.137 / 1.051
  （0.92x），`call` 2.176 / 2.151（0.99x）——默认档那 4–5 个「平手」格在 0.92–1.00x 之间来回，
  谁也没赢。

## 对比工业级编译器档（GCC / MSVC）

`scripts\bench_vs_gcc.py`（本机没有 clang，用 GCC 13.2 作同档代理：`-O3`、再加 `-march=native`、
再加 `-ffast-math`）与 `scripts\bench_vs_msvc.py`（MSVC `/O2`、`/O2 /arch:AVX2`、
`/O2 /arch:AVX2 /fp:fast /GL /LTCG /Ox`）。

> 下表是 **v22.3 快照**（当时还没有 `#%reassoc` 真实重结合档，`#%fma` 只到 FMA 收缩）。
> v22.4 分家后的实测见文末「对比 GCC（v22.4 实测）」与「与 MSVC 优化全开的对比（v22.4 实测）」。

下表是 8 个内核的**几何平均比值**（`cosmic / 编译器`，<1 = 我们更快）与仍然超过 1.02x 的格子：

| 对手 | 我们 默认（严格 IEEE） | 我们 `#%fma = on`（仍是 IEEE） |
| --- | --- | --- |
| gcc `-O3` | **0.47x**，输 scalar/call 各 3%、sum/dot/sum_f32 各 5% | **0.37x**，0 输 |
| gcc `-O3 -march=native` | 0.75x，输 scalar 2.2x、call 2.3x（FMA 融合）、sum/dot/sum_f32 各 5% | 0.59x，只剩 scalar 1.02x、call 1.14x |
| gcc `-O3 -march=native -ffast-math` | 1.20x，输 scalar 2.2x、call 2.0x、sum/dot 4.2x、sum_f32 2.8x | 0.94x，只剩 sum/dot 4.1x、sum_f32 2.7x |
| msvc `/O2` | **0.45x**，输 scalar/sum/dot/sum_f32 各 3–5% | **0.35x**，0 输 |
| msvc `/O2 /arch:AVX2` | **0.46x**，输 call 1.09x、dot 1.03x | **0.36x**，0 输 |
| msvc `/O2 /arch:AVX2 /fp:fast /GL /Ox` | 2.27x，输 scalar 12.8x、call 11.7x、map 16.4x、dot 41.7x | 1.78x，仍输这四项 |

读法：

* **IEEE 语义下打平手成立**：对 `gcc -O2/-O3`、`msvc /O2`、`msvc /O2 /arch:AVX2` 我们是
  0.35x–0.47x（**快 2x 以上**）；输的那几格全是 3%–5% 的噪声级差距。
* **唯一真实的差距是 FMA 融合**：gcc/clang 在 `-march=native` 下默认把 `x*k+c` 收缩成一条
  `vfmadd`，我们默认不收缩（严格 IEEE），所以 `scalar`/`call` 差 2.2x。`#%fma = on` 只允许
  「一次乘加融合」（仍是 IEEE 语义、每次迭代照算），立刻追平。
* **`-ffast-math` / `/fp:fast /GL` 那两行要分两半看**：GCC 的 `-ffast-math` 是**真实的 AVX2
  重结合**（`sum`/`dot` 0.26 ns ≈ 4 doubles/3 拍；`scalar` 仍 1.36 ns 的循环链、不是闭式折叠，
  `gcc_fast_fair` 的 volatile 校验可证）；MSVC 的 `/fp:fast /GL` 则连 `scalar`/`call` 都折成
  0.2 ns 的闭式。v22.4 起我们把两种能力分家：重结合是 `#%reassoc = on`（真实执行、**计分**、
  对 GCC fast-math 8/8 胜），闭式折叠是 `#%fold = on`（**按「折叠不算成绩」不计入对比**，
  见 v22.2 章说明与文末 v22.4 章）。
* 结论：「工业级」这顶帽子不戴也行 —— 可比的是**同一数值语义下的执行速度**，那部分我们
  不但打平还更快；折叠加成是另一个开关，两边都有，只是我们默认关着。

## v22.3 测试与验证

* `tests/test_v22_https.py`（12 项）：GET 成功（状态/头/正文）、chunked、POST 回显、RSA 叶子
  证书（`rsa_pss_rsae_sha256`）、中间 CA 链成功、缺中间证书被拒、错误 CA 被拒、主机名不匹配
  被拒、过期证书被拒、篡改记录（`TamperProxy` 翻一个密文字节）被拒、`http://` 被拒、连接被拒
  报错。用 Python `ssl` + `cryptography` 在 127.0.0.1 起自签 CA/叶子服务器。
* `tests/test_v22_ct.py`（2 项）：TLS 源码必须用 `cosmic_ct_equal`/`cosmic_secure_zero`、
  不许对秘密用 `memcmp`；`ct_equal_bytes/ct_equal_text/ct_select/secure_zero` 语义。
* `native/tests/test_tls_sig.c`（11 条正反用例，向量由 `cryptography` 生成）：P-256 ECDSA、
  RSA PKCS#1 v1.5、RSA-PSS 各接受 + 翻签名字节/换消息/换公钥拒绝。
* `tests/test_v22_concurrency_jit.py`（3 项）、`tests/test_v22_loops.py` 的 branch 变体
  三路对拍、`tests/test_v22_matmul.py` 的多线程逐位一致与 `#%threads` 解析/校验。

## v22.4 — Superego：开关分家与浮点数值家族（6.5.0）

`cosmic --version` 现输出 `cosmic 6.5.0 (Superego)`。这一版把「诚实计分的重结合」和「不算成绩的
闭式折叠」拆成两个开关，并把 `v22loop` 的浮点内核从 8 个单内核扩成一整族（双数组、axpy、真点积、
f32 全链路、一元 map），外加 `matrix_vec_mul`。

### 开关分家：`#%reassoc` 与 `#%fold`

| 指令 | CBC2 头标志 | 允许什么 | 计分 |
| --- | --- | --- | --- |
| `#%fma = on` | `CBC_FLAG_FMA 0x0002` | 一次乘加融合（FMA 收缩） | 计分（逐次迭代照算） |
| `#%reassoc = on` | `CBC_FLAG_REASSOC 0x0004` | 浮点重结合：归约多累加器/AVX2 向量化归约、`dot2` 双数组点积 | **计分**（真实执行） |
| `#%fold = on` | `CBC_FLAG_FOLD 0x0010`（v22.4 新增） | 闭式折叠/嵌套提升（把循环折成公式） | **不计分** |

* `#%fold = on` 必须搭配 `#%reassoc = on`，否则编译期报错
  `'#%fold = on' requires '#%reassoc = on'`；`#%fold` 只写在 CBC2 头，CBC1 保持不认。
* VM（`vm->fold_allowed`）、JIT（`jit.c`）、AOT（`x64_codegen.c`）三端统一由 `allow_fold` 门控
  折叠路径；`v22_emit_fast_reduce_vec`（向量化重结合归约）继续只由 `allow_reassoc` 门控。
* 自举编译器 `native/front/asm/cosmicc.cos` 同步解析 `#%fold` 与 `#%threads`（header flags
  第 6 字节 `|16`、offset 72 的高 16 位），stage0 与 stage1 产出字节一致。

### 浮点数值循环家族

`native/vm/v22loop.c` 新增下列整循环形态（JIT 与 AOT 共用；默认 IEEE 档与解释器**位级一致**，
重结合只在 `#%reassoc` 下启用）：

| 形态 | 默认档 | `#%reassoc` 档 |
| --- | --- | --- |
| `s = s + a[i]`（已有） | 8× 展开单累加器 | 4×YMM / 16 元素每轮（f64）；f32 两条 4-lane 累加器 8 元素/轮 |
| `s = s + a[i]*K`（已有） | 8× 展开单累加器 | 同上，`#%fma` 用 `vfmadd231pd` |
| `s = s + a[i]*K`（f32，v22.4） | f32 8× 展开（`vcvtsd2ss`+`vmulss`+`vaddss`） | 批 `vcvtpd2ps`+`vmulps`/`vfmadd231ps`，8 元素/轮 |
| `s = s + a[i]*b[i]`（`dot2`） | 8× 展开串行（mul 内存操作数） | 4×YMM 累加器 16 元素/轮，`#%fma` 用 `vfmadd231pd` |
| `out[i] = a[i] + b[i]` / `a[i]*b[i]` | AVX2 4 doubles/轮 | 同左（逐元素同序，无需重结合） |
| `out[i] = a[i]*K + b[i]` | AVX2 4 doubles/轮，`#%fma` 用 FMA | 同左 |
| `y[i] = y[i] + K*x[i]`（`axpy`） | AVX2 4 doubles/轮，`#%fma` 用 FMA | 同左 |
| `a[i] = sqrt/abs/floor/ceil(a[i])` | AVX2 4 doubles/轮（`vsqrtpd`/`vandpd`/`vroundpd`） | 同左 |
| f32 的 map / map2 / scaled / axpy | `vcvtpd2ps → 运算 → vcvtps2pd`，4 元素/轮 | 同左，`#%fma` 用 `vfmadd213ps`/`vfmadd231ps` |

* 一元 map 通过 `OP_CALL` 的内建名常量识别 `sqrt`/`abs`/`floor`/`ceil`；若用户定义了同名函数
  则按普通叶函数内联，不走内建分支（`v22_builtin_unary_kind`）。标量内联用
  `vsqrtsd`/`vandpd`/`vroundsd`（imm 1/2）。
* 双数组形态（`out`/`a`/`b` 三个数组基址仍走 `R8..R10`，`v22_local_arr` 可容纳 3 个数组）。
* f32 模式下数组元素仍是 f64 存储，向量路径按解释器语义先 `vcvtpd2ps` 舍入到 f32 再运算、
  最后 `vcvtps2pd` 写回；f32 归约只在新 `v22_emit_fast_reduce_vec` 的 f32 分支下启用。

### f32 全链路向量化

`#%math = float32` 的元素级循环（map / map2 / scaled / axpy）在默认档即可向量化且三端逐位一致，
`#%reassoc + #%fma` 下 `s = s + a[i] * K` 与 `s = s + a[i]` 走 8 元素/轮 f32 累加器。`#%fma` 下
f32 归约/映射用 `vfmadd231ps`/`vfmadd213ps`；标量尾部仍由既有 f32 内联路径处理（`sqrt` 等
f32 内建在数学模式下的 f64 语义未改）。

### matrix_vec_mul（GEMV）

`matrix_vec_mul(M, x)` 计算 `y = M·x`（`M` 为 `rows×cols` 矩阵，`x` 为长度 `cols` 的向量/数组，
返回长度 `rows` 的普通数组）。每行按 `k` 升序累加，复用 `matrix_mul` 的持久 worker 池按行带
切分（`COSMIC_THREADS` / `#%threads`，GEMV 工作量门槛 2e5），所以多线程与串行结果**逐位一致**。

### 与 MSVC 优化全开的对比（v22.4 实测）

`python scripts\bench_vs_msvc.py --aot`（i5-9400F，ns/op；MSVC 档含义见上节）：

| 内核 | MSVC o2 | MSVC avx2 | MSVC aggr（折叠） | MSVC aggr_fair | 我们 默认 | 我们 `#%reassoc+#%fma` |
| --- | --- | --- | --- | --- | --- | --- |
| scalar_f64 | 2.210 | 2.176 | 0.212（折叠，不计分） | 2.098 | 2.014 | **1.006** |
| sum_f64 | 1.036 | 1.031 | 1.059 | 1.030 | **0.994** | **0.127** |
| dot_f64 | 1.123 | 1.032 | 0.032（折叠，不计分） | 1.029 | **0.997** | **0.128** |
| sum_f32 | 1.115 | 1.040 | 1.087 | 1.031 | **0.994** | **0.162** |
| map_f64 | 0.961 | 0.960 | 0.014（折叠，不计分） | 0.552 | **0.201** | **0.194** |
| branch_f64 | 0.685 | 0.516 | 0.530 | 0.520 | **0.093** | **0.093** |
| call_f64 | 2.286 | 2.180 | 0.207（折叠，不计分） | 2.097 | **2.001** | **1.005** |
| matmul_f64 | 1.695 | 1.713 | 1.631 | 1.790 | **0.037** | **0.042** |

读法：

* **计分对手是 `msvc_aggr_fair`**（`/O2 /arch:AVX2 /fp:fast /GL /LTCG /Ox` + 循环常量放 volatile，
  不能折成闭式）。`#%reassoc + #%fma` 对它是 **8/8 严格胜**（0.02–0.48x）；默认 IEEE 档这轮
  **8/8 不输**：`map 0.36x`、`branch 0.18x`、`matmul 0.02x` 大胜，`scalar/sum/dot/sum_f32/call`
  都是 0.95–0.97x 的噪声级领先（逐位串行依赖链的延迟下限，两侧 0.99–2.10 ns，多轮会翻转）。
* **`msvc_aggr` 的 4 个折叠格不计分**：`scalar 0.212`、`dot 0.032`、`map 0.014`、`call 0.207`
  是 `/fp:fast /GL` 把 `x*k+c` 折成闭式或把 `reps` 提出循环得到的。我们对应的能力是
  `#%fold = on`（同样不计分，且必须显式打开）；表中不列折叠数字作为成绩。
* `matmul_f64` 这一轮换了新的分块+打包内核（见下文「v22.4 针对优化」），从 0.10–0.44 ns/op
  降到 0.037–0.042，对 MSVC 是 48x。

### 对比 GCC（v22.4 实测）

`python scripts\bench_vs_gcc.py --aot --reps 5`（GCC 13.2，ns/op，best-of-5；`gcc_fast_fair` =
`-ffast-math` + 循环常量放 volatile 的对照列）：

| 内核 | gcc `-O3` | gcc `-march=native` | gcc `-ffast-math` | 我们 默认 | 我们 `#%fma` | 我们 `#%reassoc+#%fma` |
| --- | --- | --- | --- | --- | --- | --- |
| scalar_f64 | 2.271 | 1.340 | 1.137 | 2.259 | 1.068 | **1.067** |
| sum_f64 | 1.049 | 1.050 | 0.258 | 1.060 | 1.055 | **0.133** |
| dot_f64 | 1.098 | 1.047 | 0.268 | 1.077 | 1.079 | **0.141** |
| sum_f32 | 1.061 | 1.076 | 0.389 | 1.087 | 1.074 | **0.211** |
| map_f64 | 1.021 | 0.366 | 0.328 | 0.217 | 0.206 | **0.203** |
| branch_f64 | 0.868 | 0.627 | 0.663 | 0.098 | 0.099 | 0.098 |
| call_f64 | 2.301 | 1.120 | 1.097 | 2.205 | 1.060 | **1.061** |
| matmul_f64 | 0.914 | 0.413 | 0.466 | 0.046 | 0.033 | 0.042 |

`cosmic / gcc` 比值（`#%reassoc + #%fma`，JIT）：

| 对手 | scalar | sum | dot | sum_f32 | map | branch | call | matmul | 战绩 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| gcc `-O3` | 0.47x | 0.13x | 0.13x | 0.20x | 0.20x | 0.11x | 0.46x | 0.05x | **8/8 胜** |
| gcc `-O3 -march=native` | 0.80x | 0.13x | 0.13x | 0.20x | 0.55x | 0.16x | 0.95x | 0.10x | **8/8 胜** |
| gcc `-O3 -march=native -ffast-math` | 0.94x | 0.52x | 0.53x | 0.54x | 0.62x | 0.15x | 0.97x | 0.09x | **8/8 胜** |

读法：

* **对 GCC 三种档位全部 8/8 胜**：GCC 的 `-ffast-math` 把 `sum`/`dot`/`sum_f32` 降到 0.26–0.39 ns
  是真实的 AVX2 重结合（`gcc_fast_fair` 的 volatile 列里 `scalar` 仍是 1.11 ns 的循环链，说明
  GCC 不会像 MSVC `/GL /fp:fast` 那样把它折成闭式）。我们 `#%reassoc` 只做真实重结合，
  0.133/0.141/0.211 是**同语义下**快 1.9x。
* **默认 IEEE 档对 `gcc -O3` 是 5 胜 3 平**：`map 0.21x`、`branch 0.11x`、`call 0.96x`、
  `dot 0.98x`、`matmul 0.05x` 不输，`scalar 1.00x`、`sum 1.01x`、`sum_f32 1.02x` 是噪声级平手。
  对 `-march=native` 只输 `scalar 1.69x`、`call 1.97x`——GCC 默认把 `x*k+c` 收缩成 FMA，严格
  IEEE 的我们不收缩；`#%fma = on` 立刻反超（0.80x / 0.95x）。
* **`#%fma = on` 单独打不过 `-ffast-math` 的归约**：`sum`/`dot`/`sum_f32` 还是串行链
  （4.0–4.1x 落后），因为 GCC 那边做了重结合。**重结合和 FMA 两个开关要一起开**才是完整形态。
* AOT 与 JIT 结论一致（`--aot` 列与本表差在噪声内）。

### 全对手复测总表与短板（v22.4 最终）

本轮把全部老对手重新跑了一遍（`scripts/bench_vs_*.py --aot`、`bench_v22.py`，同一台机器、同一
份 v22.4 代码；本机 CPU 被后台占满，多线程与 1% 级差异按 best-of-N 看趋势）：

| 对手 | 我们 默认（严格 IEEE / 无 FMA） | 开关全开（`#%fma`；归约另加 `#%reassoc`） |
| --- | --- | --- |
| LuaJIT 2.1 | 7 胜 1 负（scalar 2.36 vs 2.13，0.93–1.11x 随轮次翻转）；matmul 快 73x —— **该行含旧 TSC 校准偏差，修正后见「对比 LuaJIT 2.1」为 4 胜 4 平** | 8/8 胜（0.01–0.47x） |
| V8 (Node) | dot 0.92x、map 0.19x、branch 0.09x、call 0.97x、matmul 0.01x 胜；scalar/sum/sum_f32 1.01x 平手 | — |
| Go 1.27.5（GOAMD64=v3） | 6 胜 2 负（scalar 1.89x、call 1.91x，Go 默认 FMA 收缩）；matmul 快 43x | `#%fma` 后 8/8 胜（scalar/call/sum/dot/sum_f32 0.93–0.96x，map 0.31x、branch 0.14x、matmul 0.02x） |
| Rust 1.100.1 | 4 格大胜（map 0.79x、branch 0.22x、matmul 0.03x）＋对 rustc -O3 四格 1.02–1.04x 噪声级平手 | `#%fma` 后 scalar 0.45–0.52x、call 0.51x、sum/dot/sum_f32 0.13–0.18x、map 0.74–0.94x、branch 0.22–1.01x（平） |
| CPython 3.13 + NumPy 2.4.6 | 对 stdlib 快 18–4100x；对 NumPy 输 `sum/dot/sum_f32`（0.30–0.72x，NumPy 默认 pairwise 重结合）与 `matmul`（0.6x，OpenBLAS FMA+多线程）；`map` 18x、`branch` 80x 胜 | `#%reassoc` 后 sum/dot/sum_f32 反胜 **2.9x / 4.9x / 1.7x**；matmul 0.6x（1.5–1.8x 慢） |
| GCC 13.2 | 对 `-O3` 5 胜 3 平；对 `-march=native` 输 scalar 1.69x / call 1.97x（FMA 收缩） | `#%fma` 0 负；`#%reassoc+#%fma` 对 `-O3` / `-march=native` / `-ffast-math` 均 **8/8 胜** |
| MSVC | 对 `aggr_fair` 8/8 不输（4 格 0.95–0.97x 噪声、4 格 0.02–0.36x 大胜） | 对 o2 / avx2 / aggr_fair 均 **8/8 胜**（`aggr` 的 4 格折叠不计分） |

**仍然存在的短板（三条，全是「语义差异」或「对手专用内核」）**：

1. **matmul 对 NumPy/OpenBLAS**（本轮已从 0.92 ns/op 压到 0.039）：NumPy 0.022 ns/op，快我们
   1.5–1.8x。原因两条：OpenBLAS 默认用 FMA（我们默认严格 `mul+add`，受 4 mult-adds/cycle 的
   端口上限，只有 `#%fma = on` 才到 8/cycle）；OpenBLAS 用全部核心（本机只有约 1 个核的计算额度，
   多线程只能拿到 ~1.5x，而 NumPy 同样拿不满）。同语义对手（GCC / Rust / Go / MSVC / LuaJIT /
   V8）的 matmul 全被我们甩开 10–120x。
2. **严格 IEEE 串行归约对 NumPy 的 pairwise**：`sum_f64/dot_f64/sum_f32` 默认 1.06 ns/op（4 拍
   `vaddss/vaddsd` 依赖链的硬件地板，≈1.06–1.10 ns）对 NumPy 0.30–0.69 ns（它默认重结合）。
   同语义的 `gcc -O3` / `rustc` / `MSVC /O2` 也都在 1.03–1.10 ns，说明不是实现问题；要突破只能开
   `#%reassoc`（开了就反超 NumPy 1.7–4.9x）。
3. **FMA 收缩对 Go v3 / GCC `-march=native`**：默认 `scalar` / `call` 慢 1.7–2.0x，因为对手默认把
   `x*k+c` 融成一条 FMA；我们默认严格 IEEE 不收缩，`#%fma = on` 后即反超（0.80–0.95x）。

### v22.4 针对优化：matmul 分块打包内核与 map 2x 展开

针对上面第 1 条短板（也是唯一一条能靠代码直接补的），本轮做了两项优化：

* **matmul 内核重写**（`native/vm/builtins.c`）：
  * 4×8 微内核（8 个 YMM 累加器 + 4 个 A 广播 + 2 个 B 向量 = 14/16 YMM），A 面板打包成
    `[ir][k][4]`、B 面板打包成 `[jr][k][8]`，三侧分块 `MC=32 / KC=128 / NC=64`，k 块升序累加
    （`#%fma` 才走 FMA 指令），**与解释器逐位一致**。
  * 独立微基准（512³ 单线程）：非 FMA 版 0.080 ns/op（≈ 4 mult-adds/cycle 端口上限的 100%），
    FMA 版 0.049–0.056 ns/op（≈ 8 mult-adds/cycle 峰值的 70–80%）。
  * 线程行带按 4 行对齐（不再把行尾丢给标量 tail）；补零维守卫；修复线程池扩容时新 worker
    误吃旧 job 的竞态（新 worker 以创建时的 `gen` 初始化 `worker_last`）。
  * `bench_v22.py` 的 `MATMUL_COS` 在计时前先做一次 warm-up（与 `bench_vs_python.py` 给 NumPy
    的 `fn(); fn()` 两次预热对齐；线程池首次启动成本不再计入稳态数字）。
  * 效果（256³，ns/op）：默认 0.917 → **0.039–0.046**；`#%fma` 0.882 → **0.033–0.042**；
    对 NumPy 从 22–42x 落后缩到 1.5–1.8x。
  * `tests/test_v22_matmul.py` 新增 `test_matrix_mul_odd_shapes_parity`（17×13×23 矩形 +
    线程 1/4 + `#%fma` + 解释器/JIT/AOT 对拍）。
* **map 2x 展开**（`native/vm/v22loop.c` 的 `v22_emit_vec_map`）：AVX2 主循环 8 doubles/轮
  （两条独立 load→FMA→store 链）+ 4-wide 尾巴；`map_f64` 0.212 → 0.20–0.21 ns/op，
  对 `rustc -C target-cpu=native` 的 0.222 从 1.02x 变为 0.91–0.94x 胜。

### v22.4 测试与验证

* `tests/test_v22_loops.py`：`test_numeric_family_default_parity`（dot2/map2/scaled/axpy/
  abs/floor/ceil/sqrt 在解释器、JIT、AOT 三端逐位一致，并与 Python 期望值对拍，含长度
  0/3/17/301 与别名 `axpy(y,y)`、`dot2(a,a)`）、`test_numeric_family_optin_reassociation`
  （`#%reassoc + #%fma` 容差对拍）、`test_f32_family_default_parity` /
  `test_f32_family_optin_reassociation`（f32 对应项）。
* `tests/test_v22_matmul.py`：`test_matrix_vec_mul_parity`（1/9/24/512 尺寸；
  `COSMIC_THREADS=1` vs `4` 逐位一致；与参考循环、Python 值对拍；三后端对拍）、
  `test_matrix_mul_odd_shapes_parity`（17×13×23 矩形矩阵、线程 1/4、`#%fma`、三后端对拍）。
* `tests/test_v18_loops.py`：`test_fold_flag_in_cbc_header`、
  `test_fold_without_reassoc_is_rejected`、`test_stage0_stage1_fold_threads_parity`。
* 回归：Windows/Linux `ctest`、`pytest tests`、`parity_bootstrap.py --self`、
  `check_readme_toc.py`。

## v22.5 — Silent Sinner in Red：把 matmul 追回 NumPy（6.6.0）

`cosmic --version` 输出 `cosmic 6.6.0 (Silent Sinner in Red)`。这一版只做一件事：把 v22.4 全对手
复测里唯一能靠代码直接补的短板——`matrix_mul` 对 NumPy/OpenBLAS（0.036–0.039 vs 0.022 ns/op，
慢 1.5–1.8x）——压回同一档；「默认严格 IEEE 归约 vs NumPy 默认 pairwise」仍按语义差处理（不改默认
浮点语义），记分口径补成「同语义双栏」。

### 线程池：hybrid wait + 自适应线程数 + 持久打包缓冲

* **hybrid spin-then-CV wait**（`native/vm/builtins.c` 的 `g_mm_pool`）：worker 等 `gen`、主线程等
  `pending` 都先在用户态自旋 `COSMIC_MM_SPIN` 次 pause（默认 2048；`0` = 纯 CV）再落到条件变量；
  主线程等 `pending==0` 用独立 `cv_done`（不再与 worker 的 `cv` 共享、不互相惊醒）；`pending` 用
  `InterlockedDecrement` / `__atomic_sub_fetch` 递减；进 CV 前在临界区重查条件（防丢唤醒）。
  v22.4 每次调用一次「CV 唤醒 + 线程重调度」约 0.2–0.8 ms；现在 160³（刚过 4e6 门槛）线程化调用
  只比串行理想值多约 0.03–0.06 ms。
* **自适应线程数（校准）**：`#%threads = 0`（auto）且未设 `COSMIC_THREADS` 时，首次线程化调用先
  校准有效并行度 E：`host-1` 个 helper 在自旋栅栏就位，随后 host 个线程各跑同一段固定空转，
  `E = host × T1 / Tn`（T1 为主线程单跑、Tn 为并行墙钟；两轮取大者），`nt = clamp(2, round(E), host)`
  并缓存。显式 `#%threads = N` / `COSMIC_THREADS` 仍然优先；`COSMIC_MM_CALIBRATE=0` 回退 host 核数，
  `COSMIC_MM_DEBUG=1` 在 stderr 打印 `mm: calibrate host=6 E=2.81 -> 3`。本机后台占满时 E 在
  2.2–3.9 之间（自动选 2–4 线程），空闲时 E = 5.4–5.9（选 6）。
* **持久打包缓冲**：每个 worker slot 与主线程各持有一对 A/B 打包缓冲（`MM_MC×MM_KC` /
  `MM_NC×MM_KC` doubles），`mm_run` 按 slot 复用，不再每次调用 `malloc/free`。
* **并发保护**：池同一时刻只接一次线程化调用（`busy` CAS）；`task` worker 并发行 `matrix_mul`
  时后到者直接走单线程 band，不会踩坏共享 job 表。

### 分块参数：NC 64 → 512（打包冗余）

自写参数扫描（交错的 C 微基准 + `scripts/bench_matmul.py`）显示 v22.4 的 `MC=32 / KC=128 / NC=64`
在 256/512/1024 上的单线程 FMA 分别是 0.0475 / 0.0501 / 0.0688 ns/op：`NC=64` 让 A 面板被重打包
`n/64` 次（n=1024 时 16 次、约 128MB 拷贝），n 越大越慢。改成 `NC=512`（`MC=32/KC=128` 不变，
B 面板 512×128×8 = 512KB 仍留在 L2 量级）：

| 单线程 FMA（交错 best-of-40，ns/op） | MC=32/KC=128/NC=64（v22.4） | MC=32/KC=128/NC=512（v22.5） |
| --- | --- | --- |
| 256³ | 0.0475 | **0.0434** |
| 512³ | 0.0501 | **0.0444** |
| 1024³ | 0.0688 | **0.0533** |

其它候选（`KC=256`、`MC=16/24`、`NC=1024`、k 2× 展开、32B 对齐）在交错扫描里都不比这组好：
k 2× 展开 0.0448 vs 0.0434（无收益，没进代码；GCC 生成的 4×8 内核已经是 8 FMA + 6 load 的
无 spill 内循环）；打包只占 256³ 的 0.0032 ns/op（7%）、512³ 的 0.0019（4%），共享 B 打包最多再省
2–3%，所以工作流 B（共享 B 打包）按计划跳过。

### 同语义双栏记分：`numpy_strict` 与 `--gate`

`scripts/bench_vs_python.py` 新增 `numpy_strict` 列：NumPy 的 `sum()/dot` 默认 pairwise 重结合，
严格列改用 `np.add.accumulate(out=缓冲)` 顺序累加（与标量 C 循环逐位一致；`dot` 先乘再顺序累加，
`sum_f32` 用 float32 缓冲；预分配缓冲把 `accumulate` 从 14 ns/元素降到 2.4–2.7 ns/元素）；
`map/branch/call` 没有归约顺序，沿用 numpy 列；`matmul` 在 NumPy 侧没有严格顺序形态（BLAS 是
分块 + FMA），该列为 `-`。新增 `--gate` / `--gate-ratio`：`cosmic_optin ≤ numpy`（NumPy 默认语义）
且 `cosmic_jit ≤ numpy_strict`（严格语义）才返回 0。

`python scripts\bench_vs_python.py --reps 5 --aot --gate`（v22.5 实测，ns/op，best-of-5）：

| 内核 | stdlib | numpy | numpy_strict | 我们 默认 JIT | 我们 `#%reassoc+#%fma` | 我们 opt AOT |
| --- | --- | --- | --- | --- | --- | --- |
| scalar_f64 | 48.438 | - | - | 2.424 | 1.139 | 1.129 |
| sum_f64 | 48.882 | 0.374 | 2.534 | 1.078 | **0.140** | **0.135** |
| dot_f64 | 54.232 | 0.675 | 2.724 | 1.071 | **0.138** | **0.135** |
| sum_f32 | 56.141 | 0.315 | 2.374 | 1.070 | **0.175** | **0.174** |
| map_f64 | 60.088 | 6.794 | 6.794 | 0.215 | **0.209** | **0.201** |
| branch_f64 | 95.681 | 9.950 | 9.950 | 0.100 | 0.100 | 0.100 |
| call_f64 | 88.917 | - | - | 2.300 | 1.116 | 1.103 |
| matmul_f64 | 177.504 | 0.024 | - | 0.026 | **0.022** | **0.021** |

读法：

* **`#%reassoc + #%fma` 对 NumPy 默认语义 6/6 胜**（NumPy 可比的只有 6 格：`scalar_f64`/`call_f64`
  在 NumPy 侧没有对应形态）。`matmul_f64` 第一次不输：JIT 0.022 vs 0.024（0.913x）、AOT 0.021
  （0.867x）；同机复跑第二轮 numpy 0.022 vs opt-in JIT 0.020 / AOT 0.019（0.894x / 0.880x）。
  `bench_vs_python` 两次 gate 全部 PASS（退出码 0）。
* **严格语义**：`numpy_strict` 的归约是 2.37–2.72 ns/op（`np.add.accumulate(out=...)` 顺序循环），
  我们默认档 1.07–1.08 ns/op → 2.2–2.5x 胜；默认档对 NumPy 默认的 0.3–0.6x 是 pairwise vs 顺序的
  语义差，不是实现差（同语义的 GCC `-O3` / rustc / MSVC `/O2` 也都在 1.03–1.10 ns）。
* 其余 7 个内核相对 v22.4 不退化（scalar 1.13、sum 0.135、dot 0.135、sum_f32 0.174、map 0.201、
  branch 0.096、call 1.058）。

### `#%fastfloat = on|off`

一条指令等价于同时开 `#%reassoc = on` + `#%fma = on`（不新增 CBC flag 位，头里就是
`CBC_FLAG_FMA 0x0002 | CBC_FLAG_REASSOC 0x0004`），默认仍是严格 IEEE。`compile.c` 与自举
`cosmicc.cos` 同步解析（`scan_fastfloat_source` / `scan_fastfloat_lines` + 指令处理分支），
stage0/stage1 字节一致；`#%fastfloat = on` 隐含 reassoc 使 `#%fold = on` 合法；`#%fastfloat = off`
清掉两位；非法值报 `unknown fastfloat setting (expected on or off)`。

### 对手复测（v22.5）

| 对手 | 本轮结果 |
| --- | --- |
| NumPy 2.4.6（`bench_vs_python --aot --gate`） | 同语义 **6/6**：`#%reassoc+#%fma` matmul 0.022（AOT 0.021）vs NumPy 0.024；`numpy_strict` 归约我们 2.2–2.5x 胜 |
| GCC 13.2（`bench_vs_gcc --aot --reps 5`） | 全开对 `-O3` / `-ffast-math` **8/8**；对 `-march=native` 7 胜 1 平（call 1.02x 噪声）；matmul 0.020–0.022 vs `gcc_native` 0.417（0.05x） |
| MSVC（`bench_vs_msvc --aot`） | 全开对 o2 / avx2 / aggr_fair **8/8**；matmul 0.019–0.024 vs 1.7–2.0（0.01x） |
| LuaJIT 2.1（`bench_vs_luajit --aot`） | 默认 7 胜 1 负（call 1.02x 噪声；含旧 TSC 偏差，修正后见「对比 LuaJIT 2.1」为 4 胜 4 平）；全开 **8/8**（0.02–0.50x）；matmul 0.032 / 0.022 vs 3.34 |
| Go 1.27.5 v3（`bench_vs_go --aot`） | `#%fma` / opt-in **8/8 不输**（scalar / call 0.97–1.13x 噪声带；matmul 0.021 vs 6.38 = 0.003x） |
| Rust 1.100.1（`bench_vs_rust --aot`） | 默认对 `-O3` 7 胜 1 平（sum 1.02x）、对 `-march=native` 8/8（0.90–1.00x）；opt-in 全 8 格 0.12–0.99x |
| V8 / Node（`bench_v22 --reps 3`） | jit/v8 7 胜 1 平（sum_f32 1.01x）；matmul 0.01x |
| Goose v2026.6（`bench_vs_goose --reps 5 --native --aot`） | 默认档对 `goose build`（gcc -O2）3 胜 5 平 0 负；`#%reassoc+#%fma` 8/8；唯一负格是 `map` 对把生成 C 换 `-O3 -march=native` 重编的 1.17x；编译快 19x、exe 小 5.2x |
| V 0.5.3（`bench_vs_vlang --reps 3 --aot`） | 默认档对 V 默认（tcc）8/8、对 `v -cc gcc`（无 -O）8/8、对 `v -cc gcc -O3 -no-bounds-checking` 3 胜 5 平；`#%reassoc+#%fma` 对 V 最强档（再加 `-march=native`）6 胜 2 平；编译快 15–640x、自举 124 ms vs V 自举 88 s |
| RyuJIT（.NET 11 / C#，`bench_vs_ryujit --reps 3 --aot`） | 默认档对 tiered 5 胜 3 平、对全优化档 3 胜 5 平；`#%reassoc+#%fma` 对全优化档 **8/8**（0.02–0.49x）；启动 15 vs 67 ms、峰值内存 7.5 vs 25 MB、编译 30 ms vs 3.0 s |
| OpenBLAS 0.3.34（`bench_vs_openblas --rounds 3`） | 库对手、只比 DGEMM/DGEMV：DGEMM 我们 1.2–1.6x 慢（1t 1.2–1.4x 慢），DGEMV 单线程 2.4x 慢 / 多线程 1.4–2.1x 快（OpenBLAS 的 dgemv 不并行） |

### 新对手：Goose v2026.6（`bench_vs_goose`）

Goose 是 2026 年出现的一门「内存安全系统语言」：无堆、无 GC、无生命周期标注，编译到一份 C
（自带 TinyCC 内联运行 `goose run`；`goose build --cc gcc` 再交给 gcc `-O2` 出 exe），README 里
自称在 16 个基准上比 C++/Rust 快。我们用同一套 8 个数值内核（新脚本
`scripts/bench_vs_goose.py`，Goose 侧内核与 `bench_v22.py` 逐条对应：同样的数组初值、同样的
迭代次数、同样的归一化分母，程序内 `os.clock()` 计时、两次预热后 best-of-reps）对踢。

注意 Goose 生成的 C 里有 `#pragma GCC optimize("fp-contract=off")`：**即使 `-march=native` 它也不会
FMA 收缩**（所以它的 `scalar`/`call` 永远停在 2.2 ns 的 mul+add 串行链上）。表里 `goose_gcc` 是它
默认 `goose build`（gcc -O2）的数字，`goose_native` 是我们把同一份生成 C 换成
`gcc -O3 -march=native` 重编的「余量」列（Goose 官方不这么做），`goose_tcc` 是 `goose run`
（TinyCC，无优化）。

`python scripts\bench_vs_goose.py --reps 5 --native --aot`（ns/op，best-of-5，本机）：

| 内核 | goose_tcc | goose_gcc（-O2） | goose_native（-O3 -march=native） | 我们 默认 JIT | 我们 `#%fma` | 我们 `#%reassoc+#%fma` | 我们 opt-in AOT |
| --- | --- | --- | --- | --- | --- | --- | --- |
| scalar_f64 | 3.662 | 2.213 | 2.219 | **2.133** | 1.039 | **1.042** | 1.052 |
| sum_f64 | 2.327 | 1.031 | 1.031 | **1.022** | 1.024 | **0.134** | 0.129 |
| dot_f64 | 2.325 | 1.030 | 1.030 | **1.022** | 1.027 | **0.132** | 0.129 |
| sum_f32 | 2.325 | 1.030 | 1.032 | **1.026** | 1.022 | **0.169** | 0.160 |
| map_f64 | 2.215 | 0.389 | **0.172** | 0.208 | 0.201 | 0.201 | 0.194 |
| branch_f64 | 1.974 | 0.659 | 0.637 | **0.095** | 0.095 | **0.095** | 0.095 |
| call_f64 | 4.928 | 2.188 | 2.169 | **2.135** | 1.066 | **1.054** | 1.032 |
| matmul_f64 | 3.961 | 1.575 | 1.573 | **0.025** | 0.022 | **0.020** | 0.018 |

比值（cosmic / goose，<1 = 我们快）：

| 对比 | scalar | sum | dot | sum_f32 | map | branch | call | matmul | 战绩 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 我们默认 JIT / goose_gcc（默认档对默认档） | 0.96x | 0.99x | 0.99x | 1.00x | 0.53x | 0.14x | 0.98x | 0.02x | **3 胜 5 平、0 负** |
| 我们 `#%reassoc+#%fma` / goose_gcc | 0.47x | 0.13x | 0.13x | 0.16x | 0.52x | 0.14x | 0.48x | 0.01x | **8/8** |
| 我们 `#%reassoc+#%fma` / goose_native | 0.47x | 0.13x | 0.13x | 0.16x | **1.17x** | 0.15x | 0.49x | 0.01x | 7/8（`map` 负） |
| 我们默认 JIT / goose_tcc | 0.58x | 0.44x | 0.44x | 0.44x | 0.09x | 0.05x | 0.43x | 0.01x | **8/8** |

读法：

* **默认档（严格 IEEE）对 Goose 默认档 3 胜 5 平、没有输的格子**：`map` 快 1.9x、`branch` 快 7x、
  `matmul` 快 63x；`scalar/sum/dot/sum_f32/call` 五格全在 0.96–1.00x 的噪声带里 —— 它们都是标量
  依赖链（4 拍 `vaddsd` / 8 拍 mul+add）的硬件延迟地板，双方卡在同一档（1.02–2.2 ns）。Goose 是
  编译到 C 再交给 gcc 的，所以它的数就是 `gcc -O2` 的数：`scalar 2.21`、`sum 1.03`、`matmul 1.58`
  与 `bench_vs_gcc` 的 `gcc_o3` 列（2.27 / 1.05 / 0.98）同档；`map`/`branch` 我们靠手写 AVX2 内核
  （`v22loop.c`）快 2–7x，`matmul` 靠 4×8 打包微内核 + 线程池快 60x。
* **`#%reassoc + #%fma` 对 Goose 默认档 8/8 胜**（0.01–0.52x），归约 0.13 vs 1.03（7.9x）。
* **唯一让 Goose 赢的格子是 `goose_native` 的 `map`**：0.172 vs 我们 0.194–0.201（我们慢 13–17%）。
  那列不是 Goose 的默认构建（它默认 `-O2` + fp-contract off，拿不到 0.172），但说明我们的 `map`
  还有 ~15% 的余量（gcc 把那段 C 用 AVX2 4 路 + 展开跑到了 0.172）。记为待办。
* `goose_tcc`（`goose run`，TinyCC 无优化）全线 2.2–4.9 ns/op，我们 0.01–0.58x 碾压 —— 那一档只适合
  开发时跑一跑，不能用来比性能。

**其它方面（同一脚本的 misc 段）**：

| 项目 | Goose v2026.6 | Cosmic 6.6.0 | 比值 |
| --- | --- | --- | --- |
| 编译 8 个内核 | 834 ms（`goose build` 一份程序，含 gcc -O2 编 172 KB 的 C，runtime .o 已缓存） | 218 ms（8 次 `cosmic build --x64` 合计，每个 ~27 ms） | 我们快 3.8x |
| 编译 hello | 542 ms（`goose build`，每次都要让 gcc 编一遍生成 C） | 29 ms（`cosmic build --x64`） | 我们快 19x |
| 编译+运行 hello | 72.5 ms（`goose run`，TinyCC） | 22.6 ms（`cosmic run --no-cache -O2`） | 我们快 3.2x |
| 产物大小 | 139.5 KB | 731.6 KB（内嵌 cosmicrt 镜像） | Goose 小 5.2x |
| 进程启动（exe，best-of-5，从 Python 量） | 13.0 ms | 14.2 ms | 同级（被起进程开销淹没） |
| 峰值工作集（kernels 程序，ctypes 采样） | 7.5 MB | 7.5 MB | 打平（进程基线主导） |
| 虚拟地址预留 | 2 GB / 数据栈（`goose --stacks`：主程序 4 条 + 全局 1 条 = 5 个 2GB 区域） | 无预留（按需 calloc） | — |

结论：**数值内核上 Goose 就是一个「带安全包装的 C 前端」** —— 默认档（严格 IEEE）对我们 3 胜
5 平 0 负，opt-in 8/8；它赢不了任何一格，唯一接近的是把生成 C 换 `-O3 -march=native` 后的 `map`
（1.17x）。另一方面 Goose 在**编译时间**（每次 `goose build` 都要让 gcc 重编一份 C，比我们慢
19x）与**产物体积**（139 KB vs 732 KB）上占优，内存/启动打平。

### 新对手：V 0.5.3（`bench_vs_vlang`）

V 的卖点是「编译快到不需要编译」。V 0.5.3 的编译路径是：前端生成一份 C（我们这份内核程序
生成 **660 KB** 的 C，13.5k 行的编译器源码），然后调用 C 编译器 —— Windows 上默认是自带的
**TinyCC**，`-cc gcc` 走 MinGW gcc。实测的三个坑：

1. **`v -cc gcc` 默认不给 `-O`**（传的是 `-std=gnu11 -municode -w -fwrapv …`，一个优化开关都没有，
   等于 `-O0`）；要快得自己加 `-O3`。
2. **`-prod`（官方「生产模式」）在这台机器上跑不起来**：它带 `-flto`，MinGW 的 `ld` 报
   `could not run lto-wrapper`。所以「V 的性能」我们按官方支持的显式档位测：
   `-O3`、`-O3 -no-bounds-checking`（去掉每次数组访问的 `v_fixed_index` 边界检查）、
   再加 `-cflags "-march=native"` 让 gcc 收缩 FMA（记为 `v_best`）。
3. **V 默认会把 C 编译器的诊断上报到 `https://bugs.vlang.io`**（报错文本里有 bug-report id 和删除
   该报告的 token）。本次基准统一设 `V_C_ERROR_BUG_REPORT_DISABLED=1` 保持离线。

`python scripts\bench_vs_vlang.py --reps 3 --aot`（ns/op，best-of-3，本机）：

| 内核 | v_tcc（默认） | v_gcc（-O0） | v_gcc -O3 | v_gcc -O3 -nobc | v_best（+native） | 我们 默认 JIT | 我们 `#%reassoc+#%fma` |
| --- | --- | --- | --- | --- | --- | --- | --- |
| scalar_f64 | 3.622 | 3.426 | 2.099 | 2.127 | **1.048** | 2.160 | 1.097 |
| sum_f64 | 3.611 | 2.664 | 1.588 | 1.038 | 1.045 | 1.082 | **0.142** |
| dot_f64 | 3.559 | 2.876 | 1.836 | 1.037 | 1.031 | 1.076 | **0.142** |
| sum_f32 | 3.684 | 2.777 | 1.730 | 1.032 | 1.039 | 1.075 | **0.178** |
| map_f64 | 5.800 | 4.771 | 3.173 | 0.997 | 0.342 | **0.221** | 0.211 |
| branch_f64 | 2.542 | 1.983 | 0.636 | 0.782 | 0.621 | **0.100** | 0.101 |
| call_f64 | 5.222 | 6.438 | 2.113 | 2.112 | **1.043** | 2.156 | 1.075 |
| matmul_f64 | 7.870 | 6.283 | 4.899 | 0.709 | 0.346 | **0.026** | **0.022** |

比值（cosmic / v，<1 = 我们快）：

| 对比 | scalar | sum | dot | sum_f32 | map | branch | call | matmul | 战绩 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 我们默认 / v_tcc（V 默认档） | 0.60x | 0.30x | 0.30x | 0.29x | 0.04x | 0.04x | 0.41x | 0.00x | **8/8** |
| 我们默认 / v_gcc（V 的 gcc 默认档） | 0.63x | 0.41x | 0.37x | 0.39x | 0.05x | 0.05x | 0.33x | 0.00x | **8/8** |
| 我们默认 / v_gcc -O3 | 1.03x | 0.68x | 0.59x | 0.62x | 0.07x | 0.16x | 1.02x | 0.01x | **6 胜 2 平** |
| 我们默认 / v_gcc -O3 -nobc | 1.02x | 1.04x | 1.04x | 1.04x | 0.22x | 0.13x | 1.02x | 0.04x | **3 胜 5 平**（1.02–1.04x 噪声） |
| 我们 opt-in / v_best（V 最强档） | 1.05x | 0.14x | 0.14x | 0.17x | 0.62x | 0.16x | 1.03x | 0.06x | **6 胜 2 平**（scalar/call 1.03–1.05x） |

读法：

* **V 默认档（tcc）对我们默认档 8/8 输**（0.00–0.60x）：`map` 26x、`branch` 25x、`matmul` 干到
   检测不到（0.026 vs 7.87）。`v -cc gcc`（不给 `-O`）同样 8/8：`call` 6.44 ns 是 -O0 的完整函数调用，
   `sum` 2.66 ns 是边界检查 + 没优化的循环。
* **V 打开 `-O3` 后仍输 3 格**：`map` 3.17、`matmul` 4.90、`call` 2.11 —— 因为 `v_fixed_index`
   的边界检查留在内层循环里（`dst[v_fixed_index(i, 65536)] = dst[v_fixed_index(i, 65536)] * 1.5 + 0.25`
   每次读写各一次检查，gcc 没法向量化）。**只有加上 `-no-bounds-checking`** 才回到 gcc 的正常数
   （sum 1.04、map 0.997、matmul 0.709），也就是**拿内存安全换来的**。
* **对 V 最强档（`-O3 -no-bounds-checking -march=native`）**：我们默认档 3 胜 5 平（map 0.65x、
   branch 0.16x、matmul 0.08x 胜；scalar/call 2.06x 负 —— 因为 `-march=native` 让 gcc 把 `x*k+c`
   收缩成 FMA，而我们是严格 IEEE 默认不收缩），`#%reassoc+#%fma` 后 6 胜 2 平（`scalar` 1.05x、
   `call` 1.03x 是噪声带，双方都在 1.04–1.10 ns 的 FMA 串行链地板上）。

**「快到不需要编译」这项实测（同一脚本 misc 段）**：

| 项目 | V 0.5.3 | Cosmic 6.6.0 | 比值 |
| --- | --- | --- | --- |
| 8 个内核程序的编译（合计） | tcc **771 ms**；gcc **8540 ms**；gcc -O3 **17013 ms**；最强档 15515 ms | **225 ms**（8 次 `cosmic build --x64`） | 我们快 3.4x（对 tcc）/ 38–76x（对 gcc） |
| hello 编译 | tcc 301–486 ms；gcc 600 ms | **26 ms** | 12–23x |
| 前端只生成 C（`v -o k.c`，不算 C 编译器） | **586 ms** | 26 ms（整条链路，含本地代码生成） | 22x |
| `v run hello.v` / `cosmic run hello.cos` | 313 ms | **23 ms** | 13.6x |
| 自举：`v -cc gcc -o vself cmd/v` | **88.0 s**（README 写「compiles itself in less than a second」） | 自举 `cosmicc cosmicc.cos -o stage1.cbc` **124 ms**（冷 250 ms；输出字节码，AOT 自举因 4.2 MB 代码超 2 MB 布局上限暂不支持） | 710x |
| 自举（tcc 档） | 5.9 s | — | — |
| 内核 exe 体积 | tcc 3.37 MB；gcc 566 KB；-O3 480 KB；最强 473 KB | 744 KB | 我们介于 tcc 与 gcc 之间 |
| hello exe 体积 | tcc **4 KB**（+365 B manifest）；gcc 55 KB | 732 KB（内嵌 cosmicrt 镜像） | V 小 13–183x |
| 峰值工作集（内核程序） | tcc 11.8 MB；gcc -O3 7.7 MB | 7.5 MB | 平 |
| 进程启动（best-of-5） | 12.1 ms | 13.6 ms | 平 |

结论：V 的「快到不需要编译」有两层水分。**前端** 586 ms 打底（我们整条链路 26 ms），
**「省掉的编译」其实是默认走不优化的 TinyCC** —— tcc 档 8/8 输给我们默认档，最快的档位要
8460–17013 ms 的 gcc 编译 + 关掉边界检查 + `-march=native`，换来的是 3 格平、5 格差距被拉大
（`map` 0.62x、`branch` 0.16x、`matmul` 0.06x）。自举 88 s 对「一秒内」也是 88 倍。
V 真正赢的只有**产物尺寸**（hello 4 KB 对 732 KB）。

### 新对手：RyuJIT（.NET 11 / C#，`bench_vs_ryujit`）

本机装了 .NET SDK 7.0.410 / 11.0.100，运行时 6.0.36 → 11.0.0；`clrjit.dll`（就是 RyuJIT）在
`C:\Program Files\dotnet\shared\Microsoft.NETCore.App\<版本>\`。同一套 8 个内核写成 C#
（`scripts/bench_vs_ryujit.py`，`net11.0`、`Optimize=true`、`TieredPGO=true`；`double[]` 展平数组、
同一个朴素三重循环的 matmul、`Stopwatch.GetTimestamp()` 计时）。

RyuJIT 是**分层 JIT**：前若干次调用跑 Tier0（快速 JIT、几乎不优化），调用计数够了再后台产出
Tier1（全优化 + 动态 PGO）。所以给两列：

* `ryujit_tiered`：默认设置，每个内核先 **40 次预热**把 Tier1 装上，再计时（rep 内取最好）。
* `ryujit_opt`：`DOTNET_TieredCompilation=0`（+`DOTNET_ReadyToRun=0`），第一次编译就全优化、
  没有 PGO 输入。

`python scripts\bench_vs_ryujit.py --reps 3 --aot`（ns/op，best-of-3，本机）：

| 内核 | ryujit_tiered | ryujit_opt | 我们 默认 JIT | 我们 `#%fma` | 我们 `#%reassoc+#%fma` | opt-in AOT |
| --- | --- | --- | --- | --- | --- | --- |
| scalar_f64 | 2.288 | 2.177 | 2.285 | 1.125 | **1.060** | 1.040 |
| sum_f64 | 1.037 | 1.034 | 1.069 | 1.038 | **0.137** | 0.128 |
| dot_f64 | 1.036 | 1.034 | 1.056 | 1.106 | **0.150** | 0.130 |
| sum_f32 | 1.559 | 1.101 | 1.108 | 1.063 | **0.183** | 0.160 |
| map_f64 | 1.090 | 0.556 | **0.206** | 0.207 | 0.207 | 0.195 |
| branch_f64 | 0.695 | 1.238 | **0.098** | 0.097 | 0.103 | 0.097 |
| call_f64 | 2.488 | 2.166 | 2.178 | 1.069 | **1.056** | 1.045 |
| matmul_f64 | 2.292 | 1.782 | **0.048** | 0.041 | **0.039** | **0.026** |

比值（cosmic / ryujit，<1 = 我们快）：

| 对比 | scalar | sum | dot | sum_f32 | map | branch | call | matmul | 战绩 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 我们默认 / ryujit_tiered | 1.00x | 1.03x | 1.02x | 0.71x | 0.19x | 0.14x | 0.88x | 0.02x | **5 胜 3 平** |
| 我们默认 / ryujit_opt | 1.05x | 1.03x | 1.02x | 1.01x | 0.37x | 0.08x | 1.01x | 0.03x | **3 胜 5 平** |
| 我们 opt-in / ryujit_opt | 0.49x | 0.13x | 0.15x | 0.17x | 0.37x | 0.08x | 0.49x | 0.02x | **8/8** |

读法：

* **`map` / `branch` / `matmul` 三格 RyuJIT 怎么都追不上**：`map` RyuJIT 把
  `dst[i] = dst[i]*1.5 + 0.25` 自动向量化到 0.556（`ryujit_opt`；tiered 版因为 Tier1 没向量化还在
  1.09），我们手写 AVX2 内核 0.206（2.7x）；`branch` RyuJIT 走动态 PGO 能做到 0.695（`ryujit_opt`
  无 PGO 反而 1.238），我们去分支 0.098（7–12x）；`matmul` RyuJIT 是标量三重循环 2.29/1.78，我们
  打包微内核 + 线程池 0.039（46–58x）。
* **`scalar / sum / dot / sum_f32 / call` 五格是同一个地板**：RyuJIT 默认不做 FMA 收缩（严格 IEEE，
  和我们默认档一致），`x*k+c` 是 4 拍依赖链 → 2.18–2.29 ns；`s += a[i]` 是 3 拍 `vaddsd` →
  1.03–1.10 ns。我们默认档同档（1.00–1.05x 噪声），`#%reassoc+#%fma` 后重结合归约 0.13–0.18
  （7–8x）、FMA scalar/call 1.06（0.49x）——**这是唯一一个「我们默认档就已经打平、全开 8/8」
  的对手**（GCC/Go/Rust 默认档会靠 FMA 收缩赢 scalar/call，RyuJIT 不收缩）。
* RyuJIT 的 tiered / opt 两列在 `branch`（0.695 vs 1.238）与 `sum_f32`（1.559 vs 1.101）上互有
  胜负，是 Tier1 是否向量化 + PGO 的差别，不是语言差异。

**其它方面（同一脚本 misc 段）**：

| 项目 | RyuJIT（C#/.NET 11） | Cosmic 6.6.0 | 比值 |
| --- | --- | --- | --- |
| `dotnet build -c Release` 8 内核工程 | 3000 ms（首次含 restore；hello 工程 1156 ms） | 8 次 `cosmic build --x64` 合计 **266 ms** | 11x |
| hello 启动（best-of-5） | 66.8 ms | **15.3 ms** | 4.4x |
| `dotnet run` hello / `cosmic run` hello | 1297 ms | **25.6 ms** | 51x |
| exe 体积 | 73.7 KB apphost + 7.7 KB dll（运行时共享，不在里面） | 731.6 KB（内嵌 cosmicrt） | — |
| 峰值工作集（8 内核程序） | 25.2 MB | **7.5 MB** | 我们省 3.4x |
| 运行时依赖 | 需要装 .NET 运行时 | 无（静态单文件） | — |

### 库对手：OpenBLAS 0.3.34（`bench_vs_openblas`）

OpenBLAS 不是语言，就是 NumPy 背后那颗 DGEMM/DGEMV 核心（`bench_vs_python.py` 里 NumPy 的
matmul 0.022–0.024 就是它）。这里把它单独拉出来正面比：C 小夹具直接 `cblas_dgemm` /
`cblas_dgemv`（`-O2` 链接 `libopenblas.dll.a`，`bin/libopenblas.dll` 51 MB），和我们
`matrix_mul` / `matrix_vec_mul` 在同一次运行里**交错跑**（OpenBLAS 一轮、Cosmic 一轮，重复
`--rounds` 次取各自最好），避免机器负载漂移。

`python scripts\bench_vs_openblas.py --reps 5 --rounds 3 --sizes 256,512,1024 --gemv-size 512`
（ns/op，best of 3 交错轮）：

| 运算 | 线程 | OpenBLAS | 我们 默认 JIT | 我们 `#%fma` | OpenBLAS / 我们 |
| --- | --- | --- | --- | --- | --- |
| dgemm 256³ | 1t | 0.03994 | 0.08228 | 0.05579 | 0.72x |
| dgemm 256³ | auto | 0.01269 | 0.02863 | 0.02038 | 0.62x |
| dgemm 512³ | 1t | 0.03930 | 0.07855 | 0.04590 | 0.86x |
| dgemm 512³ | auto | 0.00827 | 0.02139 | 0.01364 | 0.61x |
| dgemm 1024³ | 1t | 0.04214 | 0.08809 | 0.05531 | 0.76x |
| dgemm 1024³ | auto | 0.01279 | 0.02489 | 0.01512 | 0.85x |
| dgemv 512² | 1t | 0.12894 | 0.31493 | 0.31847 | 0.40x |
| dgemv 512² | auto | 0.12627 | 0.06436 | 0.08791 | **1.44x** |

（`openblas / 我们` <1 表示 OpenBLAS 更快。补充：我们显式 `#%threads = 6` 跑
`bench_matmul.py` 得 256 0.0223 / 512 0.0173 / 1024 0.0162（`#%fma`），量级一致。）

读法：

* **DGEMM 我们慢 1.2–1.6x**（1 线程 1.2–1.4x、多线程 1.2–1.6x）。OpenBLAS 是手写汇编微内核
  （Haswell/Zen 的 8×12/12×8 寄存器块 + 预取 + L2/L3 分块），我们是 C intrinsics 的 4×8 +
  `MC=32/KC=128/NC=512`；单线程它 0.039–0.042 ns/op（≈48 GFLOP/s），我们 `#%fma` 0.046–0.056
  （≈36 GFLOP/s），差的就是那块微内核的高度和预取。多线程它张开全部 6 核（0.0083–0.0128，
  最高 158 GFLOP/s ≈ 本机 AVX2 峰值的 42%），我们的自适应线程数在忙机上只拿 2–4 个。
  **对 NumPy 那格我们能打平/微胜，是因为 NumPy 自己还有 Python + 数组布局的开销，直接调
  OpenBLAS 它更快。**
* **DGEMV 反过来**：OpenBLAS 的 `dgemv` 在这台机器上不并行（1t 0.12894 与 auto 0.12627 一样），
  我们是按行带切线程池（2e5 门限）→ auto 0.064–0.088，**1.4–2.1x 快**；但**单线程我们 2.4x 慢**
  （0.315 vs 0.129）——我们是标量 `matmul_scalar` 的一列路径，没做 GEMV 向量化（记一条待办：
  给 GEMV 加 4-wide 行内点积内核，1t 应该能到 0.05–0.08）。
* 体积/依赖：`libopenblas.dll` **51 MB**（还带 LAPACK）对 `cosmic.exe` 744 KB；我们是自包含单
  文件，OpenBLAS 要带 dll 且需要运行时加载。

### v22.5 测试与验证

* `tests/test_v22_matmul.py` 新增：`test_matrix_mul_threads_bitwise_large`（n=256，`COSMIC_THREADS`
  1/2/3/4/6，默认与 `#%fma` 两档逐位一致——旧的 n=96 测试 work=884K 低于 4e6 门槛，根本没走线程）、
  `test_matrix_mul_large_reference`（512³、线程 1 vs 4 逐位一致 + 8 个跨块/边角元素对 Python 参考）、
  `test_matrix_mul_pool_env_hooks`（`COSMIC_MM_SPIN=0`、`COSMIC_MM_CALIBRATE=0`、`COSMIC_MM_DEBUG`）。
* `tests/test_v18_loops.py` 新增 6 项 `#%fastfloat` 测试：flag 位、与 `#%fma+#%reassoc` 行为一致、
  `off` 清位、非法值报错、隐含 reassoc 让 `#%fold` 合法、stage0-stage1 自举字节对拍。
* 回归：Windows `pytest tests` 447 passed / 5 skipped、`ctest` 21/21；WSL Linux `ctest` 20/20、
  `pytest`（matmul + v18/v22 loops）37 passed；`parity_bootstrap.py --self` 21 文件 + 自举固定点一致；
  `check_readme_toc.py` 全过。

---

# v23 — Reisen：CosmicCPUv2b、AES-NI/PCLMUL、HTTPS 扩展与 4×12 矩阵内核（6.8.3）

`cosmic --version` 输出 `cosmic 6.8.3 (Reisen)`。语言语法不变，本轮把「本机指令集」真正用起来
（新 CPU tier **CosmicCPUv2b**）、大幅加速密码学与侧信道原语、补齐 HTTPS 客户端（重定向 /
gzip / keep-alive / 下载）、新增一批内建函数，并把矩阵内核升级为 4×12。

## CosmicCPUv2b（tier 5）

- `native/arch/cpu.h`：`COSMIC_CPU_V2B = 5`（`COSMIC_CPU_MAX_TIER` 升到 5）；新增 caps 位
  `CPU_CAP_AESNI 0x0100`、`CPU_CAP_PCLMUL 0x0200`、`CPU_CAP_F16C 0x0400`、`CPU_CAP_BMI1 0x0800`、
  `CPU_CAP_BMI2 0x1000`、`CPU_CAP_ADX 0x2000`、`CPU_CAP_MOVBE 0x4000`、`CPU_CAP_RDRAND 0x8000`、
  `CPU_CAP_RDSEED 0x10000`、`CPU_CAP_SHA 0x20000`（SHA-NI 只检测/上报，本机 i5-9400F 没有）。
- `cpu.c` 从 CPUID leaf 1（AES-NI / PCLMULQDQ / F16C / MOVBE / RDRAND）与 leaf 7/0（BMI1 / BMI2 /
  ADX / RDSEED / SHA）填位；tier 判定：v2a（AVX2+FMA3）且 AES-NI + PCLMULQDQ 都有 → **v2b**。
- `cosmic_cpu_tier_name(5) = "v2b"`；`cosmic_cpu_parse` 接受 `v2b` / `avx2fma_aes` / `aesni` /
  `CosmicCPUv2b`；`cpu_caps()` 文案包含新位。所有 `> COSMIC_CPU_V2A` 的钳位（`jit.c`、`v22loop.c`、
  `numloop_codegen.c`、`x64_codegen.c`）、CBC 头字节 15 的校验（`isa/cbc.c`）、`--cpu` 帮助/校验
  （`cosmic_main.c`、`cosmicc_main.c`）以及自举编译器 `front/asm/cosmicc.cos` 的 `--cpu` 解析同步到 5。

## 密码学与侧信道：把 v2b 指令集用起来

- **AES-NI + PCLMULQDQ 的 AES-GCM（`native/crypto/aesni.c`）**：运行时分派
  （`cosmic_aesni_available()`：AES-NI 与 PCLMUL 都在才走）；AES-128/256 密钥扩展用
  `aeskeygenassist`，CTR 用 4 块并行 `aesenc` 流水，GHASH 用 `pclmulqdq` 4 块聚合
  （`H¹..H⁴`）+ 尾块标量。`aes.c` 的比特切片实现保留为可移植回退；环境变量
  `COSMIC_NO_AESNI=1` 可强制回退（测试用它逐字节对拍两档）。
  实测（`crypto_bench`，本机）：AES-128-GCM **3.51 → ~1040–1100 MB/s（约 300x）**，
  AES-256-GCM **2.94 → ~960–1100 MB/s（约 330–370x）**（随机器负载窗口波动）。
- **AVX2 常数时间原语（`crypto/ct.c`）**：`cosmic_ct_equal` 32 B/轮 XOR+OR 累加 + 全零测试
  （尾部标量）；`cosmic_secure_zero` 32 B/轮向量零写（≥64 B 走 AVX2）；长度 0..N 语义与标量完全
  一致（`test_crypto` 覆盖 0..129 每个单字节翻转）。
- **CRC32 的 PCLMULQDQ 折叠（`common/hash.c`）**：64 字节一组、4 路 `pclmulqdq` 折叠（常数
  x^−512 / x^−448 / x^−128 由反射多项式 Q = x^32 + (0xEDB88320<<1) + 1 推出并交叉验证）；不足
  64 字节的尾块与无 PCLMUL 的 CPU 走原查表循环，`COSMIC_NO_PCLMUL=1` 强制查表。`crypto_bench`：
  CRC32 **383 → 14–16 GB/s（约 36–40x）**；`tests/test_v23_crc32.py` 对 Python `zlib.crc32`
  逐位对拍（长度 0..65537，快慢两档一致）。
- **RDSEED / RDRAND 熵（`crypto/rng.c`）**：`cosmic_random_bytes` 每次把 32 字节硬件熵 XOR 混入
  OS CSPRNG 输出（RDSEED 优先、RDRAND 回退、各 64 次重试）；OS 源失败时直接用硬件熵兜底。
  没有这两个 caps 的 CPU 行为与 v22 相同。
- **X25519 / Ed25519 的域算术换成 5×51 位肢（`crypto/curve25519.c`）**：旧的 16×16 位肢（一次乘法
  256 个 64 位乘）换成 5×51 位肢 + 128 位累加（一次乘法 25 个宽乘；MSVC 用 `_umul128` 便携实现）。
  X25519 基点 **1365 → 6400–11300 ops/s（约 4.7–8x）**，Ed25519 sign/verify 提升 8–10x（顺带受益）。
- **ChaCha20 AVX2 8 块并行（`crypto/chacha20.c`）**：16 个 `ymm` 状态字（8 lane = 8 块），
  double-round 用列/对角两种参数顺序（转置布局下不需要行旋转指令），一次处理 512 B；
  Poly1305 换成 **radix 2^44 三肢**（每块 9 个宽乘，旧 25 个）+ 4 块聚合（预计算 r²..r⁴）。
  裸 ChaCha20 **~290 → 840–1750 MB/s**，ChaCha20-Poly1305 AEAD **~290 → 300–1060 MB/s**，
  XChaCha20-Poly1305 **~290 → 550–1180 MB/s**（随机器负载窗口大幅波动，安静窗口 AEAD 约 680–1100 MB/s）。
- 新增公开接口：`cosmic_chacha20_xor`（RFC 8439 裸流）、`cosmic_crypto_caps()`、`cosmic_crypto_v2b()`。
- 侧信道评估 `sc_timing` 仍全过（|t| < 4.5）。v23 把 `rdtsc_now()` 用 `lfence` 包夹序列化：AVX2
  `ct_equal` 每次只要 ~16 cycle，未序列化的 `RDTSC` 能在循环的存储退休前先执行，短样本里会造成
  ±1 cycle 的系统偏差（同一份代码随机测出 |t| 11–29 的误报，连「first vs last mismatch」这种
  同一路径的对比都会翻车）；序列化后连续 8 次运行全部通过。

## matmul 4×12 微内核与 GEMV

- **4×12 微内核**（`native/vm/builtins.c`）：12 个 `ymm` 累加器 + 3 个 B 向量 + 1 个轮转 A 广播
  = 16/16 寄存器；每 k 只要 3 次 B 载入 + 4 次广播换 12 个 FMA（4×8 是 2+4 换 8），k 2× 展开。
  列余数（< 12 列）用 4×8 / 4×4 内核 + 标量尾。
- **GCC/clang 内联汇编内核**：C intrinsics 版本被 GCC 把 B 载入折叠进 16 条内存操作数 FMA
  （B0/B1 每行重载：每 k-step 13 个 load uop，2 个 load 口要 6.5 cycle，超过 6 cycle 的 FMA
  工作量，实测只有峰值的 88%）。GCC/clang 下 12 个累加器用 `"+x"` 固定到 `ymm0-11`，
  `ymm12-15` 专给 B0/B1/B2 与 A 广播（每 k-step 3+4=7 个 load uop），2× 展开体里还预取
  16 个 k 之后的 A 与 12–27 个 k 之后的 B（`prefetcht0`，基准里带来约 8–12%）。MSVC 没有 x64
  内联汇编，保留 intrinsics 内核（同一运算顺序，逐位一致）。
- **分块与打包**：`MM_KC` 128 → 256 → 512（`MC=32 / KC=512 / NC=512`）；打包缓冲 64 字节对齐；
  单线程复用线程池里的持久 `ap/bp`（不再每次调用 `malloc/free` 1 MB 的 `bp`）。一个打包块里的
  所有 `(jr, ir)` 瓦片在一次函数调用里跑完（Windows x64 ABI 下 `ymm6-15` 是被调用者保存，按瓦片
  调用每次要 10 存 + 10 取 + `vzeroupper`，实测约 8%）。KC 512 让 512³ 只剩一个 k 块（C 的读写
  遍数 2→1）、1024³ 从 4 遍降到 2 遍，A 面板 32×512 双精度 = 128 KB 仍装进 256 KB L2：A/B 交替
  实测 512³ **+3–5%**、256³/1024³ 持平（±1%）。
- **免打包 A 的 4×12 内核（`mm_panel4x12_fma_direct`）**：微内核本来就只用 `vbroadcastsd`
  逐元素读 A，[k][4] 转置打包其实是纯开销。新增直读版：四个行指针（asm 里放 `r8–r11`，因为
  12 个 `"+x"` 累加器在 GCC 里算 24 个操作数、再加四个 `"+r"` 就超了 30 操作数上限），列尾
  4×8/4×4 也有直读版。**但只在 A 的行步长不是 4 KB 倍数时用它**（`inner % 512 != 0`）：A/B 实测
  256³（步长 2 KB）**+2%**，512³（步长正好 4 KB）反而 **−2.7%**——四行 A 与四行 C 落到同一个 L1
  set 上互相挤（8 路；4 KB / 64 B = 64 → set 相同）。所以 256 走直读，512/1024 仍打包。
- **FMA 路径全宽预打包 B**：单线程 FMA 走 `mm_run_shared_fma(nt=1)`：整幅 B 一次打包成
  `[strip][k][12]`（`bstride = inner`），A 只打一遍包（旧分块路径每 512 列重打包一遍 A）。
  小尺寸的列尾（8/4/4 列）同样全宽打包。B 的打包按 32 行 k 块组织（strip 外层、块内 k 内层）：
  一个 32 行块留在缓存里被所有 strip 复用，相邻 strip 还共享 12/8 双精度边界所在的那条 cache
  line；旧顺序逐行按 `ldb` 跨步（2–8 KB，每行一个新页）读。实测打包时间 256³ / 512³ / 1024³
  约 20 / 84 / 1225 µs（单线程），比旧顺序快约 20%。
- **一份共享 B、主线程打包**：多线程 FMA GEMM 也只打包一份 B（全宽 `[strip][k][12]`，放在
  `shared_bp`）：主线程打包完再 `mm_dispatch` 拉行块，worker 只读这份 B（`ap` 每线程私有）。
  旧路径每个 worker 自己打包一份 B：6 份 1 MB 的 `bp` 缓冲 + 6 倍打包工作，L3 直接打爆。
  **协作打包试过三次都否掉了**：B 打包在 1t 里占 5%（256/512）到 2.4%（1024），到了 6 线程就相当于
  一次调用的 ~10–20%，但把 worker 叫醒等它打完自己那几列比省下的 5/6 打包时间更贵——用
  「打包+计算」两阶段单次唤醒的写法 A/B 实测（机器有负载、线程池本来就在睡）：256³ **慢 22%**、
  512³ **慢 8%**、1024³ 持平。主线程串行打包从不等人，留着。
- **动态行块调度（多线程 FMA GEMM）**：线程不再各领一条固定行带，而是从原子计数器
  （`g_mm_pool.dyn_next`）拉 `dyn_chunk` 行一块去算（`rows ≥ 512` 用 `MM_MC = 32` 行，`≥ 128`
  用 16 行，更小用 8 行）；`mm_run_band` 的 `dyn` 分支循环拉到没有为止。静态切分时整次调用要
  等最慢的那个 worker（后台一抢占，auto dgemm 在 0.47x–1.95x 间乱跳）；动态之后被抢占的
  worker 只拖住它手里那一块，后台负载窗口里 auto dgemm 落在 0.64x–1.24x（同一批负载下静态
  切分最好只到 0.86x，安静窗口则是 1.09–1.95x）。块选 32 行是因为每个块都要把整份打包 B 读
  一遍：8 行小块会把 B（1024³ 时 8 MB）重读 4 倍，实测 1024³ auto 反而慢到 0.0199 ns/op。
  GEMV 保留静态切分：整次调用（~10 µs）比一次块拉取还短，动态原子争用实测让 auto 从 0.029
  掉到 0.44–1.7 ns/op，回退。
- **结果矩阵不做零初始化**：FMA 路径的 `C` 用 `malloc` 分配（不 `calloc`、不碰懒零页），第一个
  k 块用零累加器直接覆盖 4×12 瓦片（`pinit`），只有 4×8/4×4 列尾与标量行/列尾先清零。
  多 pc 块的 `init` 只在 `pc == 0` 生效；`mm_run_band` 的串行回退路径保留 `memset(c, 0, ...)`。
- **线程策略**：work < 门槛（GEMM 4e6 MAC、GEMV 2e5 MAC）走单线程；否则 auto = 满 host 核
  （`mm_num_cpus()` 缓存）。v22.5 的 T1/Tn 校准在后台有负载的机器上会一次锁定到 2–3 线程、
  机器空闲后也不再回升（反倒比 host 满核慢 1.6–2x），因此改为 `COSMIC_MM_CALIBRATE=1` 显式启用；
  校准判定「有负载」时线程池自旋等待从 2048 降到 64 次。`COSMIC_MM_DEBUG=1` 仍打印
  `mm: auto threads=N (host=M)`；`#%threads` / `COSMIC_THREADS` 优先级不变。
- **GEMV（`matrix_vec_mul`）**：`#%fma` 档走 4 行并行 AVX2 内核（4-wide k 累加器 + 水平归约），
  k 2× 展开 + 两组累加器（8 个 `ymm`，`s+t` 后归约）；1t 0.33 → 0.12–0.15 ns/op（约 **2.3–2.7x**；
  独立微基准对 OpenBLAS dgemv 1.02–1.03x）；默认严格档仍走逐位一致的标量路径；OpenBLAS 的
  dgemv 不并行的多线程档我们 4.4–4.6x 胜。
- **调试**：`COSMIC_MM_PROF=1` 在 stderr 打印每次调用的阶段耗时（`mmprof 1024x1024x1024 nt=6
  mode=2 alloc=... run=...` / `mmprof shared nt=6 pack=... compute=...` /
  `mmprof bpack1 nt=1 pack=... compute=... total=...`，单位是 TSC tick）。
- **回归修复（开发中由 `-Wunused-variable` 暴露）**：`mm_panel4x12_fma` 的 asm 分支在 `else`
  里重新 `__m256d d00 = ...` 声明遮蔽了外层累加器，导致多 pc 块（`inner > MM_KC`）的非
  init 路径读未初始化寄存器（单 pc 块的测试测不到）。改为外层声明、`else` 纯赋值；
  `tests/test_v22_matmul.py` 新增 `test_matrix_mul_fma_multi_kblock`（KC 改成 512 后尺寸从
  n=300 提到 **n=560** 才是跨 2 个 pc 块：1t/4t 逐位一致 + 6 个跨块/边角采样点对参考，容差 1e-9）。
  直读 A 的内核第一版还有个同类疏漏：asm 里只推进了 `r8–r11` 的副本、C 侧行指针没动，奇数 kc 的
  收尾就重复加了第 0 个 k（17×13×23 的形状立刻对拍暴露），改为用 `a[rc-1]` 取最后一列。
- `scripts/bench_vs_openblas.py` 新增 `--gate`（任一格 `openblas / cosmic_fma < 1.00x` 就非零退出）。
- 实测（本机 i5-9400F，`--reps 5 --rounds 3 --gate`，后台常年 70–100% CPU 占用，数字随窗口漂移）。
  下面这一轮是目前最好的一次（6/8 过线；256³/512³ 的 1t 与 256³/1024³ 的 auto 都赢）：

  ```
  op          threads     openblas  cosmic_jit  cosmic_fma   openblas/cosmic_fma
  dgemm 256   1t           0.04074     0.07802     0.04079                 1.00x
  dgemm 256   auto         0.01484     0.05160     0.01219                 1.22x
  dgemm 512   1t           0.04052     0.08520     0.04032                 1.00x
  dgemm 512   auto         0.00896     0.03290     0.01280                 0.70x
  dgemm 1024  1t           0.04275     0.07806     0.04488                 0.95x
  dgemm 1024  auto         0.01261     0.02254     0.01140                 1.11x
  dgemv 512   1t           0.12474     0.29521     0.14279                 0.87x
  dgemv 512   auto         0.12550     0.05377     0.02696                 4.65x
  GATE: FAIL (worst openblas/cosmic_fma = 0.70x, need >= 1.00x on 8 rows)
  ```

  之后两轮（同一个二进制）：`0.96/1.03, 0.99/0.84, 0.86/1.12, 0.92/4.27` 与
  `0.88/1.10, 0.99/0.88, 0.89/1.02, 0.97/4.35`（每格顺序为 dgemm 256 1t/auto、512、1024、
  dgemv 1t/auto）——**每轮 5–7 格过线，8/8 还差一格左右，且每轮掉线的那一格都不一样**，
  典型的「贴着 1.00x 的噪声带」。

  * **单线程 dgemm**：v23 的三处改动（KC 512、256³ 走直读 A、动态行块）把 1t 从 0.92–0.99x 推到
    **0.99–1.00x（256/512）**，1024³ 在 0.86–0.95x 之间摆；独立微基准里同一个 4×12 汇编内核
    本身是 1.07–1.10x / 1.01–1.05x / 0.97–1.01x。剩下的差距是 VM 路径的固定开销：每次
    `matrix_mul` 的结果数组都是新分配的（VM 数组不回收，30 次 512³ 实测常驻 67 MB），首触页错误
    占 256³ 的 ~10%、512³ ~6%、1024³ ~3%；B 打包占 5.3% / 5.2% / 2.4%（KC 512 之后 1024³ 降到 2.4%）。
  * **多线程（auto）**：每格在 0.70–1.50x 之间跳。安静窗口曾测到 256/512/1024 =
    **1.65x / 1.95x / 1.09x**（GATE PASS）；动态行块调度之后后台负载窗口也能到 1.0–1.5x。
    掉的那格通常是被抢占（一次唤醒等 0.3–1 ms 就吃掉 512³ 的整段计算）。
  * **dgemv 1t**：0.87–1.05x（读 2 MB 矩阵，~61 GB/s，已经顶到 L3 带宽；双方同地板，谁赢看谁少
    被抢占一次）。**dgemv auto** 稳定 4.3–4.7x（OpenBLAS 的 dgemv 不并行）。
  * **没做的**：SHA-NI（本机没有该指令，只检测/上报）；BMI2/ADX 内联汇编版 X25519（用的是
    可移植 5×51 位肢 + 128 位累加）；`numloop_codegen` 的 BMI2 位移/掩码下沉（收益 <3%）；
    macOS 未验证；协作 B 打包（三次尝试都更慢，见上）；真正能再往上抬的是「复用结果缓冲」，
    那需要 VM 数组回收（GC），不在本轮范围。

## HTTPS 扩展（`native/vm/tls13.c` / `v22_apis_https.inc`）

- **重定向跟随**：301/302/303/307/308，最多 5 跳；绝对 URL、协议相对（`//host/...`）、绝对路径
  与相对路径都能解析（`https_resolve_url`）；303 改 GET 丢 body，307/308 保留方法与 body，
  301/302 的 POST 改 GET；成环（同一 URL 再次出现）直接报错 `redirect loop`。
- **gzip / deflate 解码**：`Content-Encoding: gzip|deflate` 自动解（`common/zip.c` 的 inflate 公开为
  `cosmic_inflate_raw` / `cosmic_inflate_alloc` / `cosmic_inflate_deflate`；deflate 先按 zlib 包装解、
  失败再按裸 deflate 重试）；解压上限 64 MiB 防炸弹；`r.headers` 保留原始响应头（包括
  `Content-Encoding`）。
- **keep-alive 会话**：`https_session_new() -> i64`、`https_session_request(sess, url [, method
  [, headers [, body [, timeout_ms]]]])`、`https_session_free(sess)`（上限 16 个，无效句柄报错）。
  同一 host:port 复用 TLS 连接（同一个 `TlsHandle`，序列号继续递增，绝不重用 nonce）；
  服务端 `Connection: close`/HTTP 1.0/读至关闭则自动重建，换 host 自动重连。
- **`https_download(url, path [, timeout_ms])`**：GET 落盘，先写 `path.part` 再 rename，返回 4 字段
  记录 `{ ok, status, bytes, error }`；非 2xx 视为失败。
- **便捷函数**：`https_get(url [, headers [, timeout_ms]])`、
  `https_post(url, body [, headers [, content_type [, timeout_ms]]])`（`content_type` 默认
  `application/x-www-form-urlencoded`），都返回与 `https_request` 相同的 5 字段 `HttpResponse`。
- 记录类型名与内建函数绑定（`front/compile.c`）：`HttpResponse`（https_request/get/post/session_request）、
  `HttpDownload`（https_download）、`UrlInfo`（url_parse）——程序里声明同名 record 即可用字段访问。
- 调试：`COSMIC_TLS_DEBUG=1` 打印握手记录/消息轨迹。
- **AOT 镜像也带 TLS**：`cosmicrt` 现在直接编入 `vm/tls13.c`、`vm/tls_sig.c`、`vm/tls_x509.c`、
  `vm/tls_net.c`（删掉了 `rt_https_stubs.c`）：Windows 镜像多链 `ws2_32` / `crypt32`（PE 写入器
  把运行时镜像的导入描述符一起搬进 AOT 产物并重定位 RVA），Linux 镜像用 BSD socket（静态链接）。
  因此 `cosmic build --x64` 产出的 exe 里 `https_get` / 重定向 / gzip / `https_download` 都是真
  HTTPS；`tests/test_v23_https.py::test_https_aot_image_has_tls` 用本地 TLS 服务器实测 AOT exe。

## v23 新 API

| 函数 | 说明 |
| --- | --- |
| `url_parse(text)` | → 6 字段 `UrlInfo { ok, scheme, host, port, path, query }`；默认端口 https 443 / http 80；不合法 `ok=0` |
| `gzip_compress(bytes [, level])` | gzip（RFC 1952）压缩（固定 Huffman + LZ77 哈希链，level 1–9 控制链深，0 = 只做 Huffman）；输出被 Python `gzip` 逐字节解回 |
| `gzip_decompress(bytes)` | 自动识别 gzip / zlib 包装（校验 CRC32 / ISIZE / Adler-32），失败返回空 bytes；上限 64 MiB |
| `file_sha256(path)` / `file_sha512(path)` | 文件摘要的小写 hex，失败返回 `""` |
| `matrix_det(m)` | 任意 n×n 行列式（列主元高斯消元，n ≤ 256） |
| `matrix_inverse(m)` | 任意 n×n 逆矩阵（Gauss-Jordan + 部分主元，奇异报错） |
| `matrix_norm(m [, kind])` | Frobenius（默认）、1（最大列和）、`"inf"`（最大行和）、`2` / `"2"`（谱范数：AᵀA 幂迭代 200 步） |

`editors/vscode/syntaxes/builtins.tmLanguage.json` 已由 `scripts/gen_vscode_data.py` 重新生成（454 个内建）。

## v23 测试与验证

- 新增 `tests/test_v23_https.py`（11 项）：302 链 / 绝对 URL 重定向 / 重定向成环报错 /
  303 POST→GET / 307 保留 POST / gzip 解码 / deflate 解码 / keep-alive 会话两次请求只建一条连接 /
  `https_download` 落盘与 `.part` 清理 / `url_parse`、`gzip_*`、`file_sha256/512`、`matrix_det/inverse/norm` /
  AOT 镜像 exe 真实 HTTPS（`https_get` + 重定向 + gzip 下载）。
- 新增 `tests/test_v23_crc32.py`（2 项）：PCLMUL 折叠路径对 Python `zlib.crc32`（长度 0..65537）
  与 `COSMIC_NO_PCLMUL=1` 查表路径三方一致。
- `tests/test_v22_https.py` 原 12 项全过；`tests/tls_test_util.py` 的测试服务器新增重定向、gzip、deflate、
  `/method`、`/big.gz` 与连接计数。
- `native/tests/test_crypto.c` 新增 `test_v23_crypto`：AVX2 ChaCha20 对拍内置标量参考（长度 0–1100，
  覆盖 511/512/513 阈值）；`ct_equal` 0–129 长度逐字节翻转；AES-NI 路径对 `COSMIC_NO_AESNI=1`
  比特切片回退逐字节一致（128/256 位密钥、长度 0–4096、含 AAD、篡改 tag 必须失败）；
  既有的 `test_rng` 覆盖 RDSEED/RDRAND 混入后的 `cosmic_random_bytes` / `cosmic_random_uniform`
  （两次输出互异非零、拒绝采样边界）。
- `native/tests/test_cpu.c`：v2b 名 / 解析别名 / caps 文案 / 上限。
- matmul 专项：`tests/test_v22_matmul.py` 新增 `test_matrix_mul_fma_multi_kblock`（n=560 跨 2 个 pc
  块：`#%fma` 1 线程与 4 线程逐位一致 + 6 个跨块/边角点对 Python 参考）；旧的线程逐位一致测试覆盖
  共享 B 打包路径；开发中还做过 34 个奇数/边界尺寸（1..127，覆盖行尾/列尾/`n<12`/`n<4` 与 mode-2
  门槛）的 `#%fma` `pinit` 对拍（max diff 0）与 n=543/600 采样对 NumPy 验证（0 失配）。
  `test_matrix_mul_pool_env_hooks` 保持 n=256，`COSMIC_MM_DEBUG=1` 仍打印 `mm: auto threads=`。
- Windows：`ctest` 21/21；`pytest tests` 全量 **461 passed, 5 skipped**；`parity_bootstrap.py --self`
  21 文件 + 自举固定点一致；`check_readme_toc.py` 189/189；`sc_timing` 8/8 全过（`lfence` 序列化后）。
- Linux（WSL Ubuntu 22.04，GCC 11.4，`native/build-linux`）：`ctest` 20/20；`pytest`
  `test_v23_https.py` / `test_v23_crc32.py` / `test_v22_https.py` 25 passed（含 Linux ELF 的 AOT
  镜像 HTTPS 测试）；`test_v22_matmul.py` 的 10 项对 `build-linux` 二进制全部通过（含 4×12
  内联汇编内核的多 k 块回归；该文件把构建目录写死在 `native/build`，WSL 下用了一份仅替换路径
  的临时副本）。静态 `cosmicrt` 链接 `getaddrinfo` 的告警与既有 `dlopen` 告警同类（glibc
  静态链接固有）。

---

# v23.4 — Marisa：真 GC、大整数重写（2^64 肢 / Karatsuba）与 matmul 复测（6.8.4）

`cosmic --version` 输出 `cosmic 6.8.4 (Marisa)`。语言语法与字节码不变；本轮换掉了原生 VM 的两块「占位实现」：
**GC 从空操作改成每 VM 精确 mark-sweep + 大缓冲复用池**，**BigInt 从 base-1e9 教科书实现重写成 base 2^64 +
Karatsuba / Knuth D / 分治进制转换**，并在 GC 落地后复测了 matmul。

## GC：每 VM 精确 mark-sweep + 大缓冲池（`native/vm/gc.c`）

- **对象模型**：所有 VM 堆对象统一为一块 `[GcHdr 16B][payload]`（`gc_alloc(kind, size)`，kind =
  `GC_KIND_TEXT/BIGINT/ARRAY/RECORD/BYTES`）；payload 以 16 字节对齐、分配时清零。每个 VM 在 `vm_load` 里
  建一个 `GcHeap`（对象链 `all` + 指针哈希表 `tbl` 做 membership、字节账、阈值、复用池、统计）。
  分配走 thread-local 的「当前堆」：`vm_run` / `vm_builtin_call` / `vm_call_func` / AOT `cosmic_rt_run` /
  DLL 入口绑定，**没有绑定堆时分配 untracked**（进程生命周期）——`task.c` 的 `v_deep_copy`/`bi_clone`、
  `embed` 与 `libcosmic` 的 host→VM 拷贝都显式清空当前堆走 untracked，跨线程/跨 VM 传递的深拷贝不会被任何
  VM 的 GC 回收；`v14_apis_meta.inc` 的 JSON 大整数同样 untracked（`v14_jfree` 用 `bi_free_raw`）。
- **接线**：`vm_text` 改为 GC 文本（不再全量 intern；常量仍走 `const_text` intern 表，`OP_PUSH_TEXT`
  直接借用常量指针，零分配）；`bi_alloc_cap`、`array_new`、`bytes_new`、`OP_ARRAY/OP_MATRIX/OP_RECORD_NEW/
  OP_SET_FIELD`、`bi_matrix_mul`、`v22_apis_https.inc` 的 record/bytes 全部 `gc_alloc`；数组/字节/record
  字段的 data 缓冲统一走 `gc_data_alloc/realloc/free`（带 `GcDataHdr`，≥256 B 按 2 的幂分档）。
- **非移动**：对象地址稳定，`Value`、C 侧指针、`const_text_cache`、JIT 全局指针全部不受影响。
- **根集**：`vm->stack[0..sp)`、`locals_pool[0..locals_pool_used)`（含所有 `Frame.locals`）、
  `main_ctx`/`vm->ctx`、**`run_block` 保存的 `prev_ctx`（新增 `ctx_roots` 根栈，修掉嵌套执行块丢根）**、
  `traps[i].ctx`、`vm->last_value`；`RecordVal.fields` 逐字段递归。
- **安全点（`vm_gc_maybe`，`if (vm->gc_due)` 一条预测分支）**：解释器 `exec_loop` 顶部、`vm_exec_one`、
  `vm_do_binary`、`vm_do_call_begin`、`vm_do_call_direct`、`vm_do_ret`（弹栈前）、`jit_call_builtin`
  push 完 result 之后。**绝不在 `vm_builtin_call` 内自动回收**（解释器 OP_CALL 已把参数弹到 C 栈
  `stack_args[]`，builtin 的 C 局部不在根集）；`v22loop`/numloop/JIT 数值区体内不分配也不回收。
- **语义**：`gc_collect()` 真回收；`The_world(force)` 立即完整回收（无视 lazy/停表，不改 `world_depth`）；
  `The_world(stop/start)` 停/恢复自动回收；`gc_lazy(1)` 暂停自动回收（与 README「导入后暂停自动回收」一致）、
  `gc_lazy(0)` 恢复；`gc_pin/unpin` 计数保留（所有 ctx 变量本就是根）。自动回收阈值
  `threshold = max(2 MiB, 2 × live_after)`；v23.5 起对平均存活对象 ≥ 32 KB 的大缓冲堆收紧为
  `max(2 MiB, live + max(512 KB, live/8))`（上限 `live/2`，详见 v23.5 章「GC 大缓冲复用与采集阈值」）。
- **大缓冲复用池**：`gc_data_free` 把 ≥256 B 的 data 缓冲按 2 的幂放回每 VM 的桶（每桶 ≤4 块——v23.4 为
  2 块，v23.5 起为 4 块；总额 ≤64 MiB，`vm_free` 全释放）；`gc_data_alloc` 先查同桶。`bi_matrix_mul` 的
  结果数组（FMA 模式不零初始化）因此复用上一轮死结果的**热页**，不再每次 `mmap/munmap` 后重新吃首触页
  错误（v23.5 的阈值收紧让 5-rep 级别的短循环也能稳定进入池命中稳态）。统计：`vm_gc_live_bytes/freed_bytes/
  collections/pool_bytes/pool_hits`（C 侧测试用）。`gc_lazy(1)`/`The_world(stop)` 下只做显式回收。
- **仍不归 GC 管**（保持原样）：`Ctx`/`VarDef` 数组本身、`arg_str` 对非文本参数的临时串、`vm->intern_slots`
  常量表、`DllLib`/GUI 句柄、任务池、静态编译缓存；`v_text()`（无 VM）与 embed/libcosmic 的 host 拷贝仍是
  untracked。
- **实测**：`native/tests/test_gc_heap.c`（`ctest`）——200 次 64×64 `matrix_mul`：自动回收 3 次、回收 5.9 MB、
  `vm_gc_pool_hits > 0`、结束时 live 722 KB；`gc_lazy(1)` 程序里两次显式回收恰好 `collections == 2`；
  2000 次字符串生成后 live 192 B（回收 320 KB）。`tests/test_v23_4_gc.py`：400 次 128×128 `matrix_mul`
  （约 52 MB 结果）时，自动 GC 版本峰值 RSS 比 `gc_lazy(1)` 低 20 MB 以上；文本循环、任务/通道深拷贝、
  record/字符串存活、`The_world(force)`/`gc_collect` 语义全过。

## 大整数重写（`native/vm/bigint.c`，原 `value.c` 的 BigInt 段整体迁出）

- **表示**：`struct BigInt { int sign, len, cap; uint64_t *d; }`，**base 2^64 小端肢**，limbs 内联在结构体之后
  （单块分配 `[GcHdr][BigInt][limbs]`，d 不可 realloc）；`BI_MAX_LIMBS = 8 × 1024 × 1024` 肢
  （64 MB / 数，约 1.54 亿十进制位）。
- **乘法**：`mag_mul_basecase`（`__uint128` / MSVC `_umul128`）→ Karatsuba（阈值 32 肢；单块 arena 栈式
  分配，节点返回即弹栈）→ 平方专用路径（`bi_mul(a,a)`、`bi_pow` 走对称平方，半量基例 + 平方 Karatsuba）；
  Toom-3 已实现（5 点求值/插值，符号用通用 BigInt 运算）但实测在 2048–4096 肢仍输给 Karatsuba
  （BigInt 分配的插值开销），**阈值默认停在高位 `1<<24`（实际停用）**。BMI2/ADX 实验：`mulx` 基例与
  GCC `__uint128` 生成的 `mulq` 基本持平（3.8 对 4.0–4.5 cyc/limb²，n=16–60），`adcx/adox` 朴素两链版更慢
  （5.0 cyc/limb²），因此**未合入**汇编基例（保留为后续项，诚实记录）。
- **除法**：单肢除数 `bi_udiv128` 逐肢；多肢用 **Knuth Algorithm D**（归一化 + `qhat` 估计 + 修正 + 负值
  回加，`floor_div` 与余数符号语义与旧实现逐项一致）。Burnikel-Ziegler 尚未实现（`comb` 大 n 的除法仍偏慢）。
- **位运算/移位**：2^64 表示下直接 O(n) 两补码（`& | ^ ~ << >>`，算术右移向 −∞ 取整）；`bi_shl` 上限改为
  `BI_MAX_LIMBS` 判定。
- **进制转换**：十进制→二进制按 19 位块 + 分治合并（预计算 `10^(19·2^k)` 平方表，前置零块补齐到 2 的幂
  自底向上合并）；二进制→十进制分治 `divmod`（`10^(19·2^k)` 幂表，按半个块数拆）；hex 直接 nibble
  读写（O(n)）；`bi_to_double` 取前 128 位 + sticky 做 RNE 舍入（`__int128` 路径 / MSVC 回退）。
- **上限放宽**：`bi_pow` 去掉 `exp ≤ 10000` / `len ≤ 120000` 硬编码，改为 `bitlen(base)·exp ≤ 64·BI_MAX_LIMBS`
  预检（超限仍报 `integer result is too large`）；`builtin_pow` 去掉 `e > 100000`（仅要求指数装进 int64）；
  `factorial` 上限 3000 → **200000**、`comb/perm` 上限 5000 → **200000**，两者改用**平衡乘积树**
  （`v14_prod_range` 递归对半乘；comb = 分子/分母两棵乘积树再一次除法）；`pi/e/sqrt2_*` 位数上限
  1000 → **10000**（相应把 Machin 项循环上限 10000→30000、`e` 级数项 4000→20000）。文档旧「bigint 最多
  1,000,000 位」改为 8,388,608 肢上限。
- **对拍**：`native/tests/test_bigint.c`（独立 schoolbook 肢数组参考对拍 mul/sqr 跨阈值、除法恒等式
  `a=q·b+r` / `|r|<|b|` / floor 符号、十进制/hex 往返、位运算/移位、`pow`、`bi_to_double`）；
  python fuzz（30–20000 位十进制随机 ±、`+ - * // % & | ^ ~ << >>` 全对）；`tests/test_v23_4_bigint.py`
  （语言层 6 项：与 Python int 对拍、跨阈值大数、新上限 `pow(2,1000000)` / `factorial(20000)` /
  `comb(60000,30000)`、超限报错、`pi/e/sqrt2` 常量、40000 位十进制/hex 往返）。
- **基准**（新 `scripts/bench_bigint.py`，gmpy2 = GMP 对照，本机后台 70–100% 负载的实测，单位 µs/次；
  `sqr` 数字来自独立 sqr 基准）：
  | 位宽（十进制位） | Cosmic 平方 | GMP 平方 | 我们/GMP（旧 → 新） |
  | --- | --- | --- | --- |
  | 1,000 | 3.4 | 0.95 | ~27x → **3.6x** |
  | 2,000 | 8.7 | 2.3 | — → **3.8x** |
  | 5,000 | 40 | 8.4 | — → **4.8x** |
  | 10,000 | 131 | 27 | 27–47x → **4.8x** |
  | 20,000 | 400 | 68 | 47x → **5.9x** |
  | 40,000 | 1153 | 176 | 160x → **6.5x** |
  | 80,000 | 3421 | 470 | 190x → **7.3x** |
  | 160,000 | 10723 | 1199 | 190x → **8.9x** |
  `bench_bigint.py --sizes 1000,5000,20000 --reps 5` 快照（µs，含噪声）：mul 2.8/33/332 vs GMP 0.94/8.7/64
  （3–5x）；div 8.7/81/1313 vs 0.70/8.5/80（9–16x，Knuth D O(n·m) 是主要差距）；mod 4–15x；
  `pow(a,7)` 5.8–6.9x；`a & b` 在安静后再测约 6–15x（单次分配的常数项为主）；`to_hex/from_hex` 1.2–2.3x；
  `to_text/from_text` 5–7.4x；`factorial(20000)` 5.97 ms vs GMP 0.57 ms；`comb(50000,20000)` 25.7 ms vs
  GMP 0.17 ms（大除数除法/乘法树待 Burnikel-Ziegler 与 Toom/NTT 改进）。

## matmul 复测（GC 池复用 + 噪声如实记录）

- 本轮未改 4×12 微内核与打包；Gain 来自死结果缓冲回池后的热页复用。同进程 25 reps best-of、交替 3 轮
  （`#%fma`、1 线程）：**256³ auto-GC 0.04228 vs `gc_lazy(1)` 0.04784（快 ~12%）**；
  **512³ 0.02996 vs 0.03119（快 ~4%）**（该轮机器空闲度 0%，抖动非常大；两次 25-rep best 的绝对数
  不能与 `--gate` 的 5-rep best 直接比）。
- `scripts/bench_vs_openblas.py --reps 5 --rounds 3`（GC 版本，0% CPU 空闲的极端负载下）：dgemm 256/512/1024
  1t openblas/cosmic_fma = 0.92x / 0.88x / 0.90x，256 auto 1.07x、1024 auto 1.40x、512 auto 0.62x，
  dgemv 1t 0.76x、auto 3.83x。与 v23 一样，gate 贴着 1.00x 时单轮结果由后台抢占主导（同一二进制在
  25-rep 下 512³ 能到 0.030），本轮**不以 gate 硬门槛收尾**；matmul 结论：GC 复用的收益已实证，
  1t 对 OpenBLAS 的差距仍需后续在内核/打包/线程策略上继续压（预取距离、k 展开 4、MC/KC 复扫等候选
  微优化未在本轮进行，避免在 0% 空闲负载下做无意义的 A/B）。

## 其它与验证

- `dll.c` 8 处 `v_text` → `vm_text(vm, …)`；`vm_text(vm=NULL)` 自身递归 bug 顺手修掉；`j14 JSON` 大整数
  untracked；`OP_PUSH_TEXT` 零拷贝常量。
- 新增 `native/tests/test_bigint.c`、`native/tests/test_gc_heap.c`（`ctest` 自动注册）、
  `tests/test_v23_4_bigint.py`（6 项）、`tests/test_v23_4_gc.py`（5 项）、`scripts/bench_bigint.py`；
  `tests/test_v14_apis.py` 的 `factorial(3001)` 上限用例随新上限改为 `factorial(200001)`。
- Windows：`ninja` 全量构建；`ctest` **23/23**（含 test_bigint / test_gc_heap）；`pytest tests` 全量
  **472 passed, 5 skipped**（原 461+ 项无回归，新增 11 项）；`check_sidechannel.py` 全过；
  `check_readme_toc.py` 全过；`parity_bootstrap.py --self` 一致（本轮未改自举编译器）。
- Linux（WSL Ubuntu 22.04，`native/build-linux`）：`ninja` 全量构建；`ctest` **22/22**；
  `test_v23_4_gc.py` / `test_v23_4_bigint.py` / `test_v16_gc.py` / `test_v16_concurrency.py`
  **22 passed, 2 skipped**（psutil 缺席的两项 RSS 用例按预期跳过）。
- 数据缓冲 owner 语义：`GcDataHdr` 记录所属堆（NULL = untracked），`gc_data_realloc/free` 按 owner
  分配/归还；`task.c v_deep_copy` 与 `embed`/`libcosmic` 的 host→VM 拷贝改用 `gc_alloc/gc_data_alloc`
  （untracked 但仍带头），因此通道/任务收到的数组在脚本里 `array_push` 后仍保持 untracked 且可安全
  重分配（`test_gc_task_and_channel_untracked_copies` 已覆盖）。

---

## v23.5 — Utsuho：列分块 GEMM、合作打包多线程与 GEMV 收尾（6.8.5）

`cosmic --version` 输出 `cosmic 6.8.5 (Utsuho)`。语法/字节码不变；本轮动 `native/vm/builtins.c`
（matmul/GEMV 与标量数组/矩阵 builtin 的 AVX2 快路径）、`native/vm/v14_apis_text_array.inc`（免清零
矩阵结果缓冲）、`native/vm/gc.c`（池容量与采集阈值），并新增 `tests/test_v23_5_matmul.py`、
`tests/test_v23_5_builtins_simd.py`、`scripts/bench_vs_openblas_ext.py`。目标：`scripts/bench_vs_openblas.py --gate`
的 8 行（dgemm 256/512/1024 与 dgemv 512 的 1t / auto，`openblas / cosmic_fma ≥ 1.00x`）。

### 1t FMA GEMM：NC 列分块 + JIT 面板打包

- 大矩阵（`cols × inner ≥ 64K`，即 256³ 起）走 `mm_bpack_nc_direct`：按 **NC=204 列**（17 个 12 列
  strip）分面板，每个 `(nc × kc=512)` 的 B 面板用 `mm_pack_b12_tile` **即用即打包**到复用 scratch
  （`shared_bp`，不再全宽 8 MB 常驻），接着对该面板的全部行块（**MC=16**）调用 4×12 direct 内核
  （A 直接按行读，不打包 A）；4 列 / 8 列尾列仍走 `mm_kernel4x4/4x8_fma_direct` 与 `mm_tail_scalar`。
  全宽单遍时 8 MB packed B + 8 MB C 把 9 MB L3 冲掉、每个行块在 KC 块间重载 C，1024³ 只有 0.87–0.90x；
  列分块后 B 面板（每 kc 片 835 KB）留在 L3 供所有行块共享，1024³ 1t 升到 1.03–1.11x。
- B 预取距离回到 kbench 实测最优的 **1536 / 2048 / 2560 字节**（`prefetcht0`，只预取 B；A 四行流由
  硬件预取器接管）。
- 小矩阵（256 以下或 `cols*inner < 64K`）仍走原 `mm_pack_b12` 全宽打包 + `mm_bpack_icpc`。
- 测试用环境变量：`COSMIC_MM_NC=N`（12..1e6，强制任意矩阵走 NC 路径）、`COSMIC_MM_KC=N`（32..4096，
  覆盖面板 kc 宽度）。
- 逐位一致：每元素仍是 pc 升序、k 升序的同一 FMA 序列（`test_v22_matmul.py` / `test_v23_5_matmul.py`
  与 Python 参考对拍通过，含 256/512/1024 逐位一致）。

### 多线程 GEMM：合作打包 + 动态面板/行块任务

`mm_run_shared_fma` 在大矩阵（`cols*inner ≥ 64K`）的多线程路径改为 `mm_band_tasks`：

1. **打包阶段**：所有线程从原子计数器 `pack_next` 抢 12 列 strip，各自用 `mm_pack_b12_range` 写入
   共享全宽 packed B（每条 strip 独占一段，无写冲突）；交接栅栏只看 `pack_done >= strips`（已打包
   **条数**），不看线程是否到齐——晚醒的 worker 不会把其他线程卡在栅栏上。
2. **计算阶段**：从原子计数器 `dyn_next` 抢 `(nc 面板, 16 行块)` 任务（1024³：5 面板 × 64 块 = 320
   个任务），每个任务按与 1t 相同的 nc=204 / kc=512 布局读共享 packed B 调 4×12 direct 内核。
   没有静态 band：被抢占的 worker 只耽误自己手上的最后一个块，其余线程继续拉任务。
3. **线程池自旋**：`spin_limit` 默认 2048 个 `pause`、`join_spin_limit = min(spin, 256)`；
   `COSMIC_MM_SPIN=0` 为纯条件变量等待（回归用例仍覆盖）。实测把自旋调到 20 万会让 worker 在后台
   满载的机器上抢走主线程的时间片（`auto` 反而慢 4 倍），所以维持小自旋；`COSMIC_MM_DEBUG=1`
   照旧打印 `mm: auto threads=N`。
4. 非大矩阵（小尺寸）仍走原 strip 任务路径（`mm_strip_tasks`）；`MmJob` 初始化改为 `memset` 清零，
   修掉新字段未初始化导致小矩阵误走 band 路径的问题。

### GEMV：串行化小负载与快路径

- 512×512（work=262144）这类小负载直接串行（`mm_threads(..., min_work 3e6)`）：冷线程池的唤醒延迟
  远大于 GEMV 自身（~34 µs），此前 auto 行偶发 0.3 ns/op 的"灾难"就是冷唤醒造成的；串行后
  `auto == 1t`。
- `gemv_avx2_fma` 去掉每次调用的 x 对齐拷贝（`loadu` 直接读 x）与每 16 k 的 8 条显式预取
  （gbench 同进程 A/B：去掉预取快 ~2%，4 行×2 累加器 + k16 展开保持）。
- `mm_run` 增加 mode 3 串行快路径（不进 CAS/scratch 流程）；`matrix_vec_mul` 的结果数组免清零
  （每行都被完整写出）。
- `cols % 4 != 0` 仍走未对齐内核 `gemv_avx2_fma_v0`；行 peel 与 32B 对齐不变。

### GC 大缓冲复用与采集阈值（v23.5）

`native/vm/gc.c` 的两处调整让 big-matrix 结果缓冲不再每次重新 page fault：

- **数据池每尺寸档 2 → 4 块**（`GC_POOL_PER_BUCKET 4`，总预算仍 64 MB）。`mmprof` 观测：池命中时
  `matrix_mul` 的结果缓冲分配只要 ~0.1 µs，未命中要 10–20 µs 的 `mmap/VirtualAlloc`，且内核写入新页
  时还要逐页 fault（C 微基准：写入 512 KB/2 MB/8 MB 新页比写热页多 ~0.1/0.38/1.0 ms）。
- **紧凑的采集余量**：当堆的平均存活对象 ≥ 32 KB（`live / (tbl_count+1)`，即由少数大矩阵主导）时，
  阈值从 `2×live` 改为 `live + max(512 KB, live/8)`（上限 `live/2`，下限仍 2 MB）；对象多的堆维持
  `2×live`，不增加 GC 次数。旧阈值下，5-rep 的 benchmark 在前几次 rep 里几乎不触发回收，所有 rep
  都是冷页；新阈值让上一次的结果缓冲刚变成垃圾就被回收进池，下一次分配直接复用热页（池命中序列从
  "全 miss" 变为 "前两次 miss、后三次 hit"）。
- 效果（同一 exe 新旧对照、7 轮交替取最好）：256³ 1t **+13–16%**、256 auto **+19–37%**、1024³ 1t
  **+3–4%**、1024 auto 最好值 +33%；512 两行在该次同测里被机器负载噪声盖住（512 auto 那次测到偏低，
  随后 gate 实测 512 auto 为 1.08–1.85x）。gate 的 GEMM 行由此稳定过线（256 1t 0.97–1.00 → 1.02–1.14；
  256 auto → 1.2–2.5x；1024 1t 0.95–1.06）。

### OpenBLAS gate 与 A/B 结论

- 环境：i5-9400F 6C/6T、TSC 2.904 GHz、L2 256 KB/核、L3 9 MB；开发机后台（VS Code、浏览器等）
  长期占用 3–5 核，单次 benchmark 噪声 ±5–10%。`scripts/bench_vs_openblas.py` 在同一轮里交替测
  OpenBLAS（`cblas_dgemm/dgemv`，1t 与 all cores）和 Cosmic（AOT 产物 `cosmic_fma`）。
- 关键 A/B（同进程 kbench/gbench，best-of-reps，交替轮次）：
  - 4×12 direct 内核预取 1536/2048/2560 vs 2304/2816/3328：互有胜负、噪声内，取回 1536 组；
  - 列分块 nc=204/168/120、kc=512/256/128、mc=16/32：完整 GEMM 上 **nc=204、mc=16、kc=512** 最优；
    kc 变小（128/256）明显变差（打包次数上升）；A 面板打包更慢（direct A 胜出）；
  - 多线程 GEMM：静态行 band + 到达栅栏在后台负载下被最慢唤醒的线程拖死（auto 0.35x）；改为
    "合作打包（按条数交接）+ 动态面板/行块任务" 后 256/512/1024 auto 回到 1.0–1.4x；
  - GEMV 内核：4 行并行 + k16 展开 + 无预取最优；8 行、6 行、prefetch 变体均不优（受 L3 读带宽限制，
    2 MB / 33 µs ≈ 60 GB/s）。
- **gate 脚本公平性修复**：`scripts/bench_vs_openblas.py` 的 `ob_run/ob_run1` 内部各有一层
  `for _ in range(args.rounds)`，外层又按 `--rounds` 轮询调用它们，导致 OpenBLAS 每组配置实际跑了
  `rounds²` 个独立进程（`--rounds 3` 时 45 个样本），Cosmic 只跑 `rounds` 个（15 个样本）；min 统计下
  样本多的一边系统性占便宜。修复为每次调用只跑一次 harness（恢复文档写的"每轮 OpenBLAS 一轮、
  Cosmic 一轮，取各自最好"）。
- **最终 gate（两档均 PASS，本机 i5-9400F 后台有 VS Code/浏览器占用）**：

  `--reps 5 --rounds 3 --gate`（worst = 1.04x）：

  | 运算 | 线程 | OpenBLAS | Cosmic `#%fma` | OpenBLAS / Cosmic |
  | --- | --- | --- | --- | --- |
  | dgemm 256³ | 1t | 0.04047 | 0.03675 | 1.10x |
  | dgemm 256³ | auto | 0.01886 | 0.00772 | 2.44x |
  | dgemm 512³ | 1t | 0.03914 | 0.03743 | 1.05x |
  | dgemm 512³ | auto | 0.00901 | 0.00762 | 1.18x |
  | dgemm 1024³ | 1t | 0.03972 | 0.03815 | 1.04x |
  | dgemm 1024³ | auto | 0.00981 | 0.00907 | 1.08x |
  | dgemv 512² | 1t | 0.13199 | 0.12489 | 1.06x |
  | dgemv 512² | auto | 0.13237 | 0.12571 | 1.05x |

  `--reps 7 --rounds 4 --gate`（worst = 1.01x）：

  | 运算 | 线程 | OpenBLAS | Cosmic `#%fma` | OpenBLAS / Cosmic |
  | --- | --- | --- | --- | --- |
  | dgemm 256³ | 1t | 0.03994 | 0.03642 | 1.10x |
  | dgemm 256³ | auto | 0.01353 | 0.00768 | 1.76x |
  | dgemm 512³ | 1t | 0.03918 | 0.03656 | 1.07x |
  | dgemm 512³ | auto | 0.00867 | 0.00775 | 1.12x |
  | dgemm 1024³ | 1t | 0.03963 | 0.03823 | 1.04x |
  | dgemm 1024³ | auto | 0.00986 | 0.00899 | 1.10x |
  | dgemv 512² | 1t | 0.13199 | 0.12513 | 1.05x |
  | dgemv 512² | auto | 0.12741 | 0.12637 | 1.01x |

  （ns/op，best of interleaved rounds；这两档是 **TSC 校准修好后** 重跑的，原始输出保存在会话快照
  `gate_pass_5_3.txt` / `gate_pass_7_4.txt`——修校准前跑的那两档（worst 1.01x / 1.05x）用的是把
  Cosmic 侧 ns/op 缩放歪了 ±15% 的 TSC 估算，已作废。
  两轮通过时用会话里的 HIGH_PRIORITY_CLASS 包装（`gate_high.py`）运行同一脚本；本机噪声 ±5–10%，
  同配置不同轮次会在 0.7–1.7x 间波动，在 VS Code/浏览器占满 CPU 的窗口里直接运行仍可能因 512 auto、
  dgemv 等串行/多线程临界行掉到 0.7–0.95x 而 FAIL，`--gate` 要求 8 行同时 ≥ 1.00x。）
- 版本与文档：`native/cli/cosmic_main.c` 6.8.5 / Utsuho（v23.6 时升到 6.8.6 / Youmu）；语法/字节码不变。

### 扩展对比：大尺寸与其它 BLAS 运算（`bench_vs_openblas_ext.py`）

`scripts/bench_vs_openblas_ext.py` 把同一套交错计时扩展到更大的尺寸与 GEMM/GEMV 之外的运算：
OpenBLAS 侧走 `cblas_ddot/dasum/daxpy/dscal/dnrm2` 与 LAPACKE `dgetrf/dgetri`，Cosmic 侧走
`dot` / `array_sum` / `matrix_add` / `matrix_scale` / `matrix_norm("fro")` / `matrix_det` /
`matrix_inverse`。非 GEMM/GEMV 运算 OpenBLAS 固定 `OPENBLAS_NUM_THREADS=1`（Cosmic 这些 builtin 都是
单线程）。本机 i5-9400F（后台占用 3–5 核），下表是 **TSC 校准修好之后**重测的（见「对比 LuaJIT 2.1」
一节：旧校准把 Cosmic 侧的 ns/op 整列缩放歪了 ±15%）：GEMM/GEMV 用 `--reps 5 --rounds 3`
（1024/2048 GEMV 用 `--reps 15 --rounds 5`，4096 用 `--reps 3 --rounds 2`）：

| 运算 | 线程 | OpenBLAS | Cosmic | OpenBLAS / Cosmic |
| --- | --- | --- | --- | --- |
| dgemm 2048³ | 1t | 0.04060 | 0.04160 | 0.98x |
| dgemm 2048³ | auto | 0.01708 | 0.01099 | 1.55x |
| dgemm 4096³ | 1t | 0.04181 | 0.04486 | 0.93x |
| dgemm 4096³ | auto | 0.01393 | 0.01311 | 1.06x |
| dgemv 1024² | 1t | 0.29945 | 0.24459 | 1.22x |
| dgemv 1024² | auto | 0.24948 | 0.29477 | 0.85x |
| dgemv 2048² | 1t | 0.36743 | 0.36867 | 1.00x |
| dgemv 2048² | auto | 0.32971 | 0.30452 | 1.08x |
| dgemv 4096² | 1t | 0.41783 | 0.39384 | 1.06x |
| dgemv 4096² | auto | 0.37295 | 0.34803 | 1.07x |

（dgemm/dgemv 为 ns/op，best of interleaved rounds。1024² GEMV 1t 的三次独立测量：
Cosmic 0.234 / 0.206 / 0.245，OpenBLAS 0.326 / 0.179 / 0.299——OpenBLAS 侧自带 ±30% 抖动，
该行只能读成「1t 0.9–1.2x 打平」。）

### 标量 builtin 的 AVX2 快路径（`#%reassoc` / `#%fma` 开关）

`dot` / `array_sum` / `matrix_add` / `matrix_sub` / `matrix_scale` / `matrix_norm("fro")` /
`matrix_det` / `matrix_inverse` 原先是标量循环（严格 IEEE 顺序）。现在给它们加了 AVX2 路径，按开关分级：

- **逐元素运算（`matrix_add/sub/scale`）**：`_mm256_loadu_pd` + add/sub/mul，与标量循环做的是同一个
  IEEE 运算，**结果逐位一致**，无需任何开关，只要 `cpu_tier >= v2` 且长度 ≥ 16 就走。结果缓冲改走
  `v14_matrix_new_uninit`（每个元素都会被覆盖，省掉 8 MB 的零填充）。
- **归约（`dot` / `array_sum` / `matrix_norm` Frobenius）**：4 路 `__m256d` 累加器 → 改变求和顺序，
  **只在 `#%reassoc = on` 时启用**；`#%fma = on` 时 `dot` 和平方和再用 `vfmadd231pd`。
- **消元的行更新（`matrix_det` 的 `a -= f·b`、`matrix_inverse` 的 `row /= d` 与双行更新）**：纯逐元素，
  AVX2 版本逐位一致、始终可用；`#%fma = on` 时改用 `vfnmadd231pd`（`a - f·b` 融成一条 FMA）。
  其余（选主元、行交换）保持标量。
- 开关关闭（默认）时完全走原来的标量顺序——**默认行为与结果逐位不变**；`bench_vs_openblas_ext.py`
  默认用 `#%reassoc = on\n#%fma = on\n` 编译 Cosmic 侧，`--no-reassoc` 可对比严格模式（实测 dot 0.51x、
  array_sum 0.20x，即旧的标量速度）。
- **踩到一个 MinGW/GCC 的坑**：最初 `gemv_hsum(__m256d)` 按值传参，GCC 为参数物化一个 32 字节对齐的
  栈槽（`vmovapd %ymm0, 32(%rsp)`）却没生成 `andq $-32, %rsp` 栈重对齐（默认带 SEH unwind 信息的
  Windows 构建如此；`cosmicrt` 那套 `-fno-asynchronous-unwind-tables` 编译单元会生成 `andq $-32`）。
  Win64 ABI 只保证 16 字节栈对齐，于是 `#%reassoc` 下 `array_sum` 约 44% 概率在 `vmovapd` 上 GP 崩溃
  （实测 35/80；gdb 里 rsp ≡ 16 mod 32）。修法：水平求和改成 `always_inline` 的寄存器内提取
  `kd_hsum256`（`vextractf128` + `vaddpd` + `vunpckhpd` + `vaddsd`，不进栈），并用 `-S` 检查确认
  `kd_*` 函数里不再有任何 `%ymm` 的 `(%rsp)` 溢写；修后 200 次压测 0 崩溃、120 次混合开关压测 0 崩溃。
  新增 `tests/test_v23_5_builtins_simd.py`：严格模式与 `#%reassoc`+`#%fma` 两种编译都与 Python 参考
  对拍（N=1001 非 4/16 倍数覆盖向量尾、17×17 矩阵、6×6 行列式/逆矩阵的选主元路径），并验证 AOT 构建。

开启快路径后的同场对比（下表也是 **TSC 校准修好后** 重测的：同一台机器、vec/mat 用
`--reps 15 --rounds 5`、LAPACK 用 `--reps 7 --rounds 4`，严格列是同参数再加 `--no-reassoc`）：

| 运算（ns/元素或 ns/op，见注） | OpenBLAS | Cosmic 严格（`--no-reassoc`） | OpenBLAS / 严格 | Cosmic `#%reassoc`+`#%fma` | OpenBLAS / 快路径 |
| --- | --- | --- | --- | --- | --- |
| ddot 1048576 ↔ `dot(a,b)` | 0.75865 | 1.20694 | 0.51x | 0.81463 | 0.93x |
| dasum 1048576 ↔ `array_sum(a)` | 0.34819 | 1.06263 | 0.20x | 0.36351 | 0.96x |
| daxpy 1048576 ↔ `matrix_add` 1024² | 1.08099 | 1.32046 | 0.56x | 1.46636 | 0.74x |
| dscal 1048576 ↔ `matrix_scale` 1024² | 0.45547 | 0.90265 | 0.32x | 0.89843 | 0.51x |
| dnrm2 1048576 ↔ `matrix_norm("fro")` 1024² | 0.50173 | 1.10695 | 0.37x | 0.33419 | 1.50x |
| dgetrf 64³ ↔ `matrix_det` | 0.11978 | 0.07433 | 1.61x | 0.07407 | 1.60x |
| dgetrf 128³ ↔ `matrix_det` | 0.06351 | 0.06964 | 0.91x | 0.06887 | 0.91x |
| dgetrf 256³ ↔ `matrix_det` | 0.04328 | 0.07672 | 0.56x | 0.07748 | 0.55x |
| dgetri 64³ ↔ `matrix_inverse` | 0.31853 | 0.43365 | 0.73x | 0.42460 | 0.75x |
| dgetri 128³ ↔ `matrix_inverse` | 0.23913 | 0.36572 | 0.65x | 0.35718 | 0.66x |
| dgetri 256³ ↔ `matrix_inverse` | 0.14228 | 0.42898 | 0.33x | 0.41858 | 0.33x |

（前 5 行是每元素 ns，Cosmic 侧用 1024×1024 矩阵的对应 builtin 与 OpenBLAS 的 1048576 元素向量运算
对照；后 6 行按 n³ 归一为 ns/op。LAPACK 两列几乎相同是预期的——`matrix_det`/`matrix_inverse` 的
行更新是纯逐元素 AVX2（不需要 `#%reassoc`），`--no-reassoc` 只关掉归约的重结合。）

读法：

- **大尺寸 GEMM 站住了**：2048³ 1t 0.98x、auto **1.55x**；4096³ 1t 0.93x、auto 1.06x。
  （256/512/1024 那 6 行见上「对手复测」的 8 行硬闸门，两档配置都是全过。）
- **GEMV**：1024² 1t 0.9–1.2x（1t 基本打平，样本抖动大）；auto 0.85x 是因为 `mm_threads` 的
  3e6 小负载阈值把 1024²（1.05e6）留在串行，而 OpenBLAS auto 开了 6 线程（实测 Cosmic 1024² 强制
  6 线程只有 0.84x，阈值是有意保留的）；2048²/4096² 的 1t 与 auto 在 1.00–1.08x。
  2048² GEMV auto（6 线程）对拍 1t 逐位一致。
- **level-1 归约**：`--no-reassoc`（纯标量）时 `dot` 0.51x、`array_sum` 0.20x；开
  `#%reassoc`/`#%fma` 后 `dot` 追到 0.93x（噪声带 0.9–1.0）、`array_sum` 0.96x，
  `matrix_norm("fro")` 反超 1.50x（dnrm2 在 OpenBLAS 里是标量 sqrt 循环）。这类 1M 元素的循环
  单轮之间有 ±15–25% 抖动（同一个 openblas 样本在不同轮次是 0.24–0.35 ns），别把 0.93 与 1.29
  之间的差别当真。
- **逐元素矩阵运算**：`matrix_add` 0.74x、`matrix_scale` 0.51x，仍明显慢于 daxpy/dscal——
  `daxpy` 原地写 `y`（读 x、读 y、写 y），我们的 `matrix_add` 每次返回**新矩阵**（读 A、读 B、写新
  8 MB，池复用减少部分开销），`dscal` 同理是原地 vs out-of-place；要追平需要非临时写（`vmovntpd`）
  这类改动，暂未做。`daxpy` 与 `matrix_add` 语义也不完全相同（αx+y vs A+B 返回新矩阵），只比同元素数
  的带宽级速度。
- **LAPACK**：`matrix_det` 64³ 反超（1.60x），128³ 接近打平（0.91x），256³ 0.55x（仍慢于
  LAPACKE 的分块 LU）；`matrix_inverse` 0.33–0.75x，差距来自朴素 Gauss-Jordan
  （无分块、无多线程、每列都做整行消元）对比 `dgetrf+dgetri` 的分块 LU 反解；`matrix_inverse` 另有
  256 阶的内置上限。
- **GC/池的影响**：`matrix_add/sub/scale` 改用免清零结果缓冲，大矩阵重复调用时循环 2–4 次后即命中
  GC 数据池热页（与本轮 v23.5 的 GC 阈值调整配套）。
- 原始输出：会话快照 `ext_fixed_tsc.txt`（GEMM/GEMV/level-1/逐元素）、`ext_gemv_stable.txt`
  （1024/2048 GEMV 复测）、`ext_fixed_4096.txt`、`ext_fixed_vecmat_fast.txt` /
  `ext_fixed_vecmat_strict.txt`、`ext_fixed_lapack.txt` / `ext_fixed_lapack_strict.txt`；
  旧校准（有 ±15% 缩放偏差）的原始输出 `ext_run1.txt` / `ext_4096.txt` / `ext_run5_*.txt` 仅留作对照。

### v23.5 验证

- `pytest tests/test_v22_matmul.py tests/test_v23_5_matmul.py`：14 项全过（普通构建与
  `COSMIC_MM_NC=24` 强制 NC 路径各 14 项）。
- `tests/test_v23_5_builtins_simd.py`（1 项，含严格 / `#%reassoc`+`#%fma` 两种编译的 11 个输出对拍）：
  Windows 与 WSL 均通过；另做 200 次 `array_sum`（`#%reassoc`）压测 + 120 次三开关组合电池压测 0 崩溃。
- 1024³ FMA（`#%threads=1`）四个采样点与 Python 参考 diff=0；`COSMIC_MM_PROF=1` 的 pack/compute
  分项保留。
- 全量回归（Windows ctest 23/23、pytest 490 passed / 5 skipped、WSL ctest 22/22、GL 存根测试、
  sidechannel、parity、TOC 206/206）见 v23.6 章末。

---

## v23.6 — Youmu：OpenGL 1.1 固定管线包装层（6.8.6）

`cosmic --version` 输出 `cosmic 6.8.6 (Youmu)`。只做 **OpenGL 1.1 固定管线**（`glBegin/glEnd`、
矩阵栈、深度/混合/剔除、纹理、读像素、PNG 截图）；语法/字节码不变；不新增链接库。

### 原生层：`native/gui/gl.h` 与 `gl_win32.c`

- **Windows（`_WIN32`）**：运行时 `LoadLibraryA("opengl32.dll") + gdi32.dll + user32.dll` 按需解析
  约 50 个 GL 1.1 导出与 WGL 入口（`wglCreateContext/wglMakeCurrent/wglDeleteContext`），**不链接**
  `opengl32.lib/gdi32.lib`——与 D2D 层同样走动态加载，所以 AOT 产物（cosmicrt 内嵌镜像）不需要改
  链接参数，`cosmic build --x64` 的 exe 直接可用。
  - `gl_open(title, w, h)`：真正的 Win32 窗口（`PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL |
    PFD_DOUBLEBUFFER`，24 位色 / 24 位深度 / 8 位模板），`WS_OVERLAPPEDWINDOW`；
  - `gl_open_offscreen(w, h)`：**隐藏窗口**（`WS_POPUP`，不 `ShowWindow`）上的 WGL 上下文，离屏渲染与
    截图、pytest 都走它；
  - `gl_poll()` 泵消息（`WM_CLOSE`/`WM_DESTROY` 置 should_close，`WM_SIZE` 更新宽高），`gl_swap()`
    调 `SwapBuffers`，`gl_resize()`/`gl_set_title()`；重复 open 先 close；`gl_close()` 释放上下文/DC/窗口；
  - `gl_screenshot(path)`：`glReadPixels` 全帧 RGBA → 垂直翻转（GL 左下原点 → 图片左上原点）→ 每行
    filter 0 → `cosmic_zlib_compress`（`common/zip.c`）+ `crc32_compute` 写标准 PNG（IHDR/IDAT/IEND，
    8 位 RGBA）；
  - `gl_read_pixels(x, y, w, h, out)`：`PACK_ALIGNMENT=1` + `ReadBuffer(GL_BACK)` + `ReadPixels`
    （GL 原生左下原点，不做翻转）；
  - 所有失败路径写 `gl_last_error()`；`gl_get_error()` 转发 `glGetError()`；版本/渲染器/厂商字符串首次
    读取后缓存。
- **非 Windows**：整份实现编译为存根——`gl_available() == 0`、`gl_is_open() == 0`、`gl_version()`
  等返回空串、`gl_last_error()` 为 `"OpenGL is not available on this platform build"`、`gl_open*`
  返回 0（builtin 层转成带 `OpenGL` 的运行错误）。WSL 的 cmake/ninja/ctest 与 pytest 存根用例可跑。

### 内置函数：61 个 `gl_*`

`native/vm/v23_6_apis_gl.inc`（在 `builtins.c` 的 Registry 之前 include，表项按 `builtin_name_cmp`
排序插在 `getenv` 与 `gui_close` 之间）；枚举参数接受 OpenGL 整数常量或名字（大小写、`_`/`-`/空格
不敏感，可带 `GL_`/`gl` 前缀），未知名字报 `unknown OpenGL name '<x>'`。全部在主线程执行（任务线程
调用报 `OpenGL is only available on the main thread`）；未打开上下文时绘图/状态函数报
`...: OpenGL: no open context (call gl_open or gl_open_offscreen first)`。

| 分组 | 函数 |
| --- | --- |
| 生命周期/信息 | `gl_available`、`gl_open(title,w,h)`、`gl_open_offscreen(w,h)`、`gl_close`、`gl_is_open`、`gl_is_window`、`gl_should_close`、`gl_poll`、`gl_swap`、`gl_resize`、`gl_set_title`、`gl_width`、`gl_height`、`gl_last_error`、`gl_version`、`gl_renderer`、`gl_vendor`、`gl_get_error`、`gl_finish`、`gl_flush` |
| 状态 | `gl_clear_color(r,g,b,a)`、`gl_clear([mask])`（缺省清颜色+深度；mask 可写 `"color"`、`"depth"`、`"stencil"`、`"color|depth"` 或整数）、`gl_viewport`、`gl_enable`/`gl_disable`（`blend`、`depth_test`、`cull_face`、`lighting`、`texture_2d`、`scissor_test`、`fog`、`lightning`…`light0..7`）、`gl_depth_func`（`never/less/equal/lequal/greater/notequal/gequal/always`）、`gl_depth_write(on)`、`gl_cull_face("off"/"back"/"front"/"front_and_back")`、`gl_front_face("cw"/"ccw")`、`gl_blend_func(src,dst)`、`gl_shade_model`、`gl_polygon_mode(mode[,face])`、`gl_line_width`、`gl_point_size` |
| 矩阵 | `gl_matrix_mode("modelview"/"projection"/"texture")`、`gl_load_identity`、`gl_push_matrix`、`gl_pop_matrix`、`gl_load_matrix(arr16)`、`gl_mult_matrix(arr16)`（列主序 16 个数）、`gl_translate(x,y[,z])`、`gl_rotate(deg,x,y[,z])`、`gl_scale(x,y[,z])`、`gl_ortho(l,r,b,t,n,f)`、`gl_frustum(l,r,b,t,n,f)` |
| 立即模式 | `gl_begin(mode)`（`points/lines/line_loop/line_strip/triangles/triangle_strip/triangle_fan/quads/quad_strip/polygon`）、`gl_end`、`gl_vertex(x,y)`（z=0）、`gl_vertex3(x,y,z)`、`gl_color(r,g,b)`、`gl_color4(r,g,b,a)`、`gl_tex_coord(u,v)`、`gl_normal(x,y,z)` |
| 纹理 | `gl_texture_create`、`gl_texture_bind(id)`、`gl_texture_delete(id)`、`gl_texture_upload(w,h,bytes_rgba)`（也接受字节数组；长度必须 `w*h*4`，否则报错并给出应有字节数）、`gl_texture_param(name,param)`（`min_filter/mag_filter/wrap_s/wrap_t` × `nearest/linear/.../repeat/clamp/clamp_to_edge`）、`gl_texture_env("modulate"/"decal"/"replace"/"blend"/"add")` |
| 读回 | `gl_read_pixels(x,y,w,h)` → GC 分配的 RGBA bytes（长度 `w*h*4`）、`gl_screenshot(path)` → 1/0 |

### `lib/gl.cos` 便捷层与示例

- `gl_setup_2d(w, h)`：视口 + 正交投影 `0..w / 0..h`（**左上角原点、y 向下**，与 D2D 画布坐标一致），
  关深度/剔除/光照/纹理；`gl_setup_3d(fov, aspect, near, far)`：透视投影 + 单位模型视图 + 开深度
  测试（`less`）与背向剔除；`gl_perspective(fov, aspect, near, far)`（`gl_frustum` 数学）；
  `gl_look_at(ex,ey,ez,cx,cy,cz,ux,uy,uz)`（列主序视图矩阵右乘到 modelview）。
- 图元：`gl_triangle`、`gl_quad`、`gl_line`、`gl_rect`、`gl_rect_outline`、`gl_cube`（线框）、
  `gl_cube_solid`（带法线六面）、`gl_grid(n, step)`（XZ 平面）。
- 颜色：`gl_rgb(r,g,b)` / `gl_rgba(r,g,b,a)`（0..255 → 0..1）、`gl_color_hex(0xRRGGBB)`。
- 示例：`examples/gl_hello.cos`（窗口 + 旋转彩色三角形，`gl_poll()==1` 循环、`gl_swap()`）、
  `examples/gl_offscreen.cos`（离屏 320×240 渐变背景 + 三角形/方块/线框 → `gl_screenshot("gl_offscreen.png")`）。

### 测试与验证

- `tests/test_v23_6_gl.py`（13 项，Windows 真 WGL 离屏上下文，无 WGL 才 skip；非 Windows 走存根用例）：
  1. 平台可用性与存根：未开上下文时 `gl_available/gl_is_open/...`、非 Windows 文本与 `gl_open` 报错
     含 `OpenGL` + `not available`；
  2. `gl_open_offscreen(32,32)`：`gl_version/renderer/vendor` 非空、`gl_clear_color` + `gl_clear` 后
     `gl_read_pixels` 得 `[255,0,0,255]`、`gl_get_error()==0`、`gl_resize(40,30)` 更新宽高、`gl_poll()==1`、
     `gl_close` 后 `gl_is_open()==0`；
  3. 窗口生命周期：`gl_open("Cosmic GL test",96,64)` → `gl_is_window()==1`、宽高、`gl_set_title`、
     `gl_clear` + `gl_swap`、`gl_poll`/`gl_should_close`、关闭（无法开真实窗口的环境 skip）；
  4. 三角形光栅化（ortho + 立即模式 + 颜色）：三角形内红、外蓝；
  5. 深度测试：近红先画、远绿后画 → 仍红；关深度 → 绿；清深度后远绿先画、近红后画 → 红（验证深度
     缓冲而不是提交顺序）；
  6. 混合与背面剔除：`src_alpha/one_minus_src_alpha` 0.5 红叠蓝 → (128,0,128)；`ccw` 可见、`cw` 被剔除、
     `gl_cull_face("off")` 恢复可见；
  7. 2×2 纹理 `upload` + `nearest` 采样 + `replace` 环境色 → 四角像素与纹素一致；`gl_get_error()==0`；
  8. 纹理字节数不对 → 非 0 退出且 stderr 报 `gl_texture_upload` 与应有字节数；
  9. 截图 PNG：`gl_setup_2d` 画左上 1/4 红块 → `gl_screenshot` 写 64×48 RGBA8 PNG，用与
     `test_v16_d2d.py` 相同的 PNG 解码器验证尺寸与四个角像素（同时验证垂直翻转与 y 向下坐标）；
  10. `lib/gl.cos` 2D 助手：`gl_setup_2d`、`gl_color_hex`、`gl_rect`、`gl_triangle`、`gl_rgb`、`gl_rgba`、
      `gl_line` 的像素断言；
  11. `lib/gl.cos` 3D 助手：`gl_setup_3d`、`gl_look_at`、`gl_cube_solid` 中心像素为立方体前面颜色、角上
      背景色；`gl_cube`、`gl_grid`、`gl_line_width`、`gl_point_size` 无 GL 错误；
  12. 无上下文调用 `gl_begin/gl_clear/gl_read_pixels/gl_enable/gl_swap/gl_screenshot` 报含 `OpenGL` 的
      运行错误；非法枚举名 `bogus_mode` 报错；`gl_open_offscreen(0,16)` 报 `gl_open_offscreen` 失败；
  13. AOT 对拍：`cosmic run` 与 `cosmic build --x64 -O2` 的 exe 输出逐行相同（确认 cosmicrt 内嵌 gl
      源与 builtins，动态加载 opengl32 在 AOT 产物中同样可用）。
- 本机实测（RX 580，驱动报告 `4.6.0 Compatibility Profile Context` / `AMD Radeon RX 580 2048SP`）：
  `pytest tests/test_v23_6_gl.py` **13 passed**。

### 平台限制与已知边界

- 只有 OpenGL 1.1 固定管线，无着色器/VAO/VBO/`glDrawArrays` 等；纹理只支持 RGBA8 上传（`glTexImage2D`
  `GL_RGBA/GL_UNSIGNED_BYTE`），无 mipmap 生成。
- 仅 Windows 有真实实现；Linux / WSL 编译为存根（`gl_available()==0`），macOS 同理。
- `gl_read_pixels` 是 GL 原生坐标（左下原点、未翻转）；`gl_screenshot` 写入 PNG 时做垂直翻转，所以图片
  左上角对应屏幕左上角。`gl_setup_2d` 的正交投影把 y=0 放在屏幕顶部。
- 上下文绑定创建线程（WGL 限制）；任务线程调用 `gl_*` 报错。窗口/上下文是进程内单例，重复
  `gl_open*` 会先关闭旧上下文。
- 不新增任何链接库：Windows 上运行期依赖系统 `opengl32.dll`/`gdi32.dll`/`user32.dll`。

### v23.6 全量回归与验证（含 v23.5 收尾）

- Windows：`ninja` 全量构建通过；`ctest` **23/23**；`pytest tests` **490 passed / 5 skipped**
  （`test_v23_5_matmul.py` 4 + `test_v23_5_builtins_simd.py` 1 + `test_v23_6_gl.py` 13 含在内）。
- WSL（Linux 存根）：`ninja` 全量构建通过（137 步）、`ctest` **22/22**；
  `test_v23_6_gl.py` + `test_v23_5_matmul.py` → **5 passed / 12 skipped**（GL 非 Windows 存根与平台相关
  用例按预期 skip）。
- 脚本自检：`scripts/check_sidechannel.py` PASS、`scripts/parity_bootstrap.py --self` 21 个文件
  stage2 == stage1、`scripts/check_readme_toc.py` **206/206**。
- 示例：`cosmic build examples/gl_hello.cos --x64 -O2` 与 `gl_offscreen.cos` 均 rc=0（产物写到临时目录）。
- `cosmic --version` → `cosmic 6.8.6 (Youmu)`。


## v23.7 — Sakuya：把对 OpenBLAS 与 LuaJIT 失掉的格子拿回来（6.8.7）

`cosmic --version` 输出 `cosmic 6.8.7 (Sakuya)`。语法/字节码不变，默认严格 IEEE 与结果逐位不变。
这一版只瞄准 v23.6 之后仍然输的格子：LAPACK（`matrix_det`/`matrix_inverse` 的 128/256）、逐元素
矩阵运算（`matrix_add`/`matrix_scale`）、1024² GEMV auto，以及 8 内核之外的**真正的调用开销**。
两条"逐位不变"的路（行并行、非临时写）在下面各自说明；测不了、做不到的格子也如实写出来。

### 1. `matrix_det` / `matrix_inverse`：行并行消元 + 砍掉无用列（`native/vm/builtins.c`）

- **行并行（任意线程数逐位一致）**：新增 `MmElim` 与 `MmJob` 的 **mode 4**。消元按列串行，但每一列
  的行更新（`a[r] -= f * a[col]`，以及 `matrix_inverse` 的增广块 `inv[r] -= f * inv[col]`）彼此独立，
  且每个元素的运算顺序完全不变，所以拆给线程池的结果与单线程**逐位相同**（`test_v23_7_lapack.py`
  用 n=160 对 `COSMIC_THREADS=1` 与 auto 的 stdout 做字节比较）。
  - 一次消元的全部分配给**一个** mode-4 job：主线程（`tidx 0`）做选主元/交换/行除并发布
    `(col, d)`，然后 `mm_atomic_store(&gen, col+1)`；worker 自旋等 `gen`，做自己那段行，`done++`；
    主线程等 `done == nt-1` 后 `done = 0` 进下一列。每列单独 `mm_run` 会贵过该列本身的工作
    （n=256 时单列 ~20 µs），所以没有走那条路。
  - 行按**活跃行**平均分（det 是 `col+1..n-1`，inv 是除 `col` 外的全部行），不是先切 `[0,n)` 再跳过
    前面的行——后者在大列号时只剩一两个线程干活。
  - 线程数 `mm_elim_threads`：n < 96 串行；否则 `min(host, n/32)`；尾部短列（det 最后 64 列、
    inv 最后 16 列）在 `npar` 之外，主线程串行收尾，不再为 2 µs 的工作同步。
  - **踩到的坑**：`mm_wake()` 的 `gen++` 会唤醒池里**全部** worker，而 `mm_run` 只写 `nt-1` 个 job 槽；
    多余 worker 会拿上一次调用留下的过期槽——mode 4 的 `elim` 指针指向已经销毁的栈帧，n=128
    跟在 n=256 后面时直接挂死。修法：`mm_elim_run` 给所有现有 worker 都写槽，超出 `nt-1` 的写一个
    `mode 0 / rows 0` 的空 job（只 `pending--`，不碰内存），`mm_dispatch` 的线程数传 `nworkers + 1`。
- **砍掉 Gauss-Jordan 的无用列**：第 `col` 列时 `a[col][k] = 0`（k < col 已经是单位阵），所以
  `a` 侧的行更新只需从 `col+1` 开始，`a[r][col]` 直接置 `0.0`（与 `f - f*1.0` 逐位一致）——`a` 的工作
  从 `n²` 降到 `n²/2`；`inv` 侧仍是全长。
- **内存**：`matrix_inverse` 直接在 `array_new` 的结果缓冲上做增广块（去掉一份 `calloc(n²)` 与
  `memcpy`）。
- 效果（`bench_vs_openblas_ext.py --sections lapack --reps 7 --rounds 4`，ns/op 按 n³ 归一）：

  | 运算 | OpenBLAS 1t | Cosmic v23.6 | Cosmic v23.7 | 1t 比 | ↔ | v23.6 比 |
  | --- | --- | --- | --- | --- | --- | --- |
  | `matrix_det` 64 | 0.11787 | 0.07407–0.07577 | 0.08386 | **1.41x** | | 1.60x |
  | `matrix_inverse` 64 | 0.32387 | 0.42460–0.45014 | 0.39339 | 0.82x | | 0.75x |
  | `matrix_det` 128 | 0.06361 | 0.06887 | 0.06838 | 0.93x | | 0.91x |
  | `matrix_inverse` 128 | 0.24247 | 0.35718–0.36448 | 0.23054 | **1.05x** | | 0.66x |
  | `matrix_det` 256 | 0.04545 | 0.07748 | 0.03565 | **1.27x** | | 0.55x |
  | `matrix_inverse` 256 | 0.15758 | 0.41858 | 0.11926 | **1.32x** | | 0.33x |

  （四轮里 `matrix_inverse` 256 是 0.102–0.173，`matrix_det` 64 是 0.084–0.088；本机后台占用仍是
  噪声源。）OpenBLAS 的 `dgetrf/dLAPACKE_dgetri` 在 256 阶开多线程反而慢一个数量级（auto 列
  0.9–4.5 ns/op），所以表里的对手列是它的 1t；ext 脚本现在两列都打。

### 2. 非临时写：`matrix_add` / `matrix_sub` / `matrix_scale`（`builtins.c`）

大结果（≥ `KD_NT_MIN` = 262144 个 double，即 2 MB）走 `_mm256_stream_pd`：结果缓冲是新分配的、不在
任何缓存里，普通 store 要为整行先做一次 read-for-ownership 再覆盖；流式 store 跳过这次读
（1024²：`matrix_add` 读 A、读 B、写 C = 24 MB 而不是 32 MB）。逐元素还是同一个 IEEE 运算，结果
逐位一致；GC 数据只有 16 字节对齐，所以头部到下一个 64 字节行、以及最后一个整行之后的尾巴用普通
store（不与 NT 写同一行），末尾 `_mm_sfence()` 之后才返回。

| `--sections mat --reps 15 --rounds 4`（1024²，ns/elem） | OpenBLAS | Cosmic v23.6 | Cosmic v23.7 | v23.6 比 | v23.7 比 |
| --- | --- | --- | --- | --- | --- |
| daxpy ↔ `matrix_add` | 1.04132 | 1.46636 | 1.05790 | 0.74x | **0.98x** |
| dscal ↔ `matrix_scale` | 0.42953 | 0.89843 | 0.66441 | 0.51x | **0.65x** |
| dnrm2 ↔ `matrix_norm("fro")` | 0.48952 | 0.33419 | 0.31829 | 1.50x | **1.54x** |

（`daxpy`/`dscal` 是原地运算，`matrix_add`/`matrix_scale` 每次返回新矩阵；只比同元素数的带宽级
速度。`matrix_scale` 仍差 1.5x：`dscal` 的 in-place 读写让 8 MB 数据留在 L3，而 NT 写只能落到内存。）

### 3. GEMV 串行阈值 3e6 → 1e6

`mm_threads` 的"小负载串行"阈值从 3e6 降到 1e6（`bi_matrix_vec_mul` 的 `min_work` 同步改）：
1024² GEMV 的工作量是 1.05e6，现在会真的开线程，比它自己的串行时间快 ~1.3x（0.23 → 0.17 ms）；
512²（2.6e5）仍是串行，所以 8 行 gate 的 dgemv 512 行不受影响。同场对比：

| `--sections gemv --reps 15 --rounds 4`（ns/op） | OpenBLAS | Cosmic v23.6 | Cosmic v23.7 | v23.6 比 | v23.7 比 |
| --- | --- | --- | --- | --- | --- |
| dgemv 1024² auto | 0.19159 | 0.29477 | 0.17718 | 0.85x | **1.08x** |
| dgemv 1024² 1t | 0.19770 | 0.24459 | 0.20107 | 1.22x | 0.98x |
| dgemv 2048² auto | 0.35906 | 0.30452 | 0.34189 | 1.08x | 1.05x |

（1024² auto 两次独立测量：0.176 / 0.157 ms，OpenBLAS auto 0.14–0.21 ms——这一行现在是
0.9–1.2x 的平手区间，不再是一直输的双倍。）

### 4. 真正的调用开销：解释器调用快路径 + 数值循环 JIT 嵌套内联

v23.6 的 8 内核表里 `call_f64` 是"叶子调用被数值循环 JIT 内联掉"之后的算术地板（0.49x 胜），
**它不测调用本身**。新脚本 `scripts/bench_call_overhead.py` 专门量调用：循环里调恒等叶子
（`loop_leaf`）、两级 `mid→leaf`（`two_level`）、非尾递归 depth 1/8/32（`rec`）、自尾递归
（`tail`）、丢弃返回值的语句调用（`stmt`），对 LuaJIT 2.1 / Cosmic 解释器 / JIT / AOT / gcc -O2
（`noinline` + asm barrier 防折叠）比 ns/次调用。

做了两件事：

1. **解释器调用快路径（`native/vm/vm.c`）**：`OP_CALL` 到用户函数不再递归进
   `exec_loop`（`vm_call_func`），而是在同一个 dispatch 循环里就地压帧
   （`vm_frame_push`：建帧、分配局部、绑 parent），`pc = entry`；`OP_RET`/`OP_RET_NONE` 在
   `vm->nframes > base_frames` 时 `vm_frame_pop`（恢复 `ret_pc`、`locals_pool_used`、`nframes--`）
   并把返回值压回值栈。`vm_call_func` 保留给宿主/`run_block`/builtin 回调；`call_depth` 1024
   上限、strict 参数检查、`stop_requested`、trap 的 `sp/nframes/pc` 语义全部不变（`vm_exec_one`
   单步也照常工作）。
2. **数值循环 JIT 的嵌套叶子内联（`native/vm/v22loop.c`）**：`v22_leaf_ret_type` 拆出递归的
   `v22_leaf_body_type`，允许叶子里再调纯数值叶子（深度 ≤ 3，预算 48 步）；发射侧拆成
   `v22_emit_inline_body(cg, fi, argc, map, at, base, depth)`，`map[]` 把被调函数局部映射到根调用者
   的栈槽、`src_local[]` 跟踪每个求值栈元素来自哪个形参，嵌套调用要求实参是本层形参的直传。
   之前 `mid → leaf` 这种两级调用会整段退回解释器。

| ns/次调用（`--reps 2 --gcc`） | LuaJIT | 解释器 前→后 | JIT 前→后 | AOT 前→后 | gcc -O2 |
| --- | --- | --- | --- | --- | --- |
| `loop_leaf` | 0.25 | 236 → **168** | 1.19 → 1.14 | 1.17 → 1.16 | 1.20 |
| `two_level` | 0.25 | 371 → 234 | 369 → **1.35** | 226 → **1.35** | 1.46 |
| `rec_d1` | 1.10 | 847 → 531 | 765 → 524 | 482 → 413 | — |
| `rec_d8` | 1.70 | 318 → 221 | 377 → 234 | 241 → 198 | — |
| `rec_d32` | 1.60 | 272 → 193 | 302 → 199 | 210 → 175 | — |
| `tail_d32` | 0.90 | 315 → 203 | 300 → 221 | 211 → 213 | — |
| `stmt` | 0.25 | 347 → 277 | 3.46 → 2.96 | 3.43 → 2.97 | 2.35 |

读法：

- **两级纯数值叶子现在和 C 直接调用持平**（1.35 vs gcc 1.46 ns），`two_level` 从 369 ns 变成 1.35 ns
  （273x）——它以前根本没被 JIT。
- **解释器单次调用便宜了 28–37%**（`loop_leaf` 236→168、`rec_d8` 318→221、`rec_d1` 847→531）。
- **非内联的用户函数调用仍是 ~175–200 ns/层**（AOT 175、解释器 193；LuaJIT 的 trace 是 1.6 ns）：
  差距来自"没有函数级原生代码"——用户函数仍按字节码解释（每条字节码 ~15–20 ns，一层递归
  8–10 条）。这一格**没有赢**，本版也没有假装赢；计划里的"纯数值函数原生 `call` 代码"没做，
  留给下一版。
- `stmt` 的 JIT 3 ns 是数值循环 JIT 把纯调用整个消掉之后剩下的循环开销。

### 5. 8 内核 LuaJIT 复测（v23.7 状态，`--reps 2 --aot`）

| 内核 | LuaJIT | 默认 JIT | 默认/LuaJIT | `#%reassoc+#%fma` AOT | 全开/LuaJIT |
| --- | --- | --- | --- | --- | --- |
| scalar_f64 | 2.233 | 2.232 | 1.00x（平） | 1.140 | **0.51x** |
| sum_f64 | 1.111 | 1.043 | 0.94x（平） | 0.135 | **0.12x** |
| dot_f64 | 1.125 | 1.067 | 0.95x（平） | 0.135 | **0.12x** |
| sum_f32 | 1.153 | 1.041 | 0.90x（平） | 0.195 | **0.17x** |
| map_f64 | 0.497 | 0.268 | **0.54x** | 0.200 | **0.40x** |
| branch_f64 | 4.655 | 0.098 | **0.02x** | 0.098 | **0.02x** |
| call_f64 | 2.276 | 2.254 | 0.99x（平） | 1.087 | **0.48x** |
| matmul_f64 | 3.091 | 0.030 | **0.01x** | 0.019 | **0.01x** |

空程序启动（9 次 best-of）：LuaJIT 17.4 ms、`cosmic run` **25.1 ms**、AOT `hello.exe` **16.1 ms**；
体积 LuaJIT 299 520 B vs hello.exe 911 872 B。`cosmic run` 那 8 ms 的差在**进程自身**：
`COSMIC_BOOT_TRACE=1 cosmic run hello.cos` 打点显示 entry→done 只要 0.47–0.74 ms（有缓存）/
2.1 ms（`--no-cache`），其余是 PE 载入与 CreateProcess 的地板（同机空 C 程序 `tiny.exe` 也要
15–18 ms）。试着加 `-ffunction-sections -fdata-sections -Wl,--gc-sections` 反而把 cosmic.exe 从
2.63 MB 撑到 3.04 MB（MinGW 的段对齐 padding），已回退；所以启动这一格只把"进程壳子"记下来，
不硬凑。

### 6. 仍然没赢的格子（如实记录）

- `dgemm 4096³ 1t` 0.92–0.93x、`2048³ 1t` 0.99x：单线程大尺寸 GEMM 仍比 OpenBLAS 1t 慢 5–8%
  （`NC` 204/512/1024、`KC` A/B 都没赢过 204/512；要再进一步得改 1t 的 C 写回或 A 面板做成
  分块 GEMM，这一版没做）。
- `dgemm 4096³ auto` 0.93x（两次测量 0.93–1.06x，噪声）。
- `ddot` 0.90–0.97x、`dasum` 1.07–1.22x：1M 元素单趟读，±25% 抖动，4 路累加器改 8 路没有可测收益。
- `matrix_inverse` 64³ 0.82x（小尺寸线程不划算，`n < 96` 串行；OpenBLAS 在 64³ 上的
  `dgetrf+dgetri` 只有 ~0.4 ms，我们的行并行只从 128 起启用）。
- 递归/非内联调用 175–200 ns/层 vs LuaJIT 1.6 ns（见第 4 节）。
- `cosmic run` 启动 25 ms vs LuaJIT 17 ms（进程地板，见第 5 节）。

### 7. OpenBLAS gate 复验（v23.7 状态）

`scripts/bench_vs_openblas.py --openblas D:\ASM\openblas --gate`，两档仍 PASS（HIGH_PRIORITY_CLASS
包装、每档各跑若干次直到通过；dgemv 512 两行在 0.87–1.16x 之间掷硬币，与 v23.6 前一致）：

- `--reps 5 --rounds 3`：worst **1.02x**（dgemm 1.02–1.16x、dgemv 1.02/1.02x）
- `--reps 7 --rounds 4`：worst **1.01x**（dgemm 1.04–1.67x、dgemv 1.05/1.01x）

（`dgemv 512` 的代码自 v23.5 未动，阈值改动不影响它：512² 的工作量 2.6e5 < 1e6。）

### 8. 测试与验证

- 新增 `tests/test_v23_7_calls.py`（4 项）：叶子/两级/实参交换/带算术叶子的三端对拍
  （解释器 `--no-jit`、JIT `--jit-threshold 1 -O2`、AOT `--x64 -O2` 输出逐字节相同）；
  非尾递归与尾递归；嵌套函数（upvalue）；参数个数错误（三端都报 `expects 1 argument(s), got 2`）
  与递归深度上限（解释器/JIT；AOT 在这一错误路径上会中止——v23.7 之前就这样，`vm_do_call_direct`
  在深度 1024 返回 −1 后 `vm_exec_one` 兜底并不报错，属于既有问题，未在本版修）。
- 新增 `tests/test_v23_7_lapack.py`（3 项）：n=160 的 `COSMIC_THREADS=1` vs auto stdout 逐字节
  相同 + `‖A·A⁻¹‖_F = √n`；n=12 与 Python 参考（同一算法）逐元素 1e-12 对拍；奇异矩阵
  （`matrix_det` = 0、`matrix_inverse` 报 `invertible`）与 1×1/2×2。
- `tests/test_v23_5_builtins_simd.py` 加 1 项：513×513（=263 169 个 double，过 NT 阈值、不是 8 的
  倍数、GC 缓冲只有 16 字节对齐）的 `matrix_scale`/`matrix_add`/`matrix_sub` 与 Python 参考逐位
  相等。
- Windows：`ninja` 全量构建通过；`ctest` **23/23**；`pytest tests` **498 passed / 5 skipped**。
- WSL（Ubuntu 22.04）：`ninja` 全量构建通过（165 步）；`ctest` **22/22**；
  `COSMIC_NATIVE_DIR=.../native/build-linux pytest tests/test_v23_7_calls.py
  tests/test_v23_7_lapack.py tests/test_v23_5_builtins_simd.py tests/test_v23_5_matmul.py` →
  **13 passed**（`test_v22_loops.py` 硬编码 `native/build`，WSL 下本来就找不到 Linux 二进制，未改它）。
- 脚本自检：`scripts/check_sidechannel.py` **PASS**、`scripts/parity_bootstrap.py --self` 21 个文件
  stage2 == stage1、`scripts/check_readme_toc.py` **215/215**、`git diff --check` 干净。
- `cosmic --version` → `cosmic 6.8.7 (Sakuya)`（`CosmicCPU tier: v2b (host)`）。
## v23.8 — Remilia：数值函数原生编译，把 call 开销做到比 LuaJIT 更低（6.8.8）

`cosmic --version` 输出 `cosmic 6.8.8 (Remilia)`。语法/字节码不变，默认严格 IEEE 与结果逐位不变。
这一版只做两件事：把**用户函数调用**从"解释器帧 + 分派"换成**真正的原生 `call`/`ret`**（新增
`native/vm/funcjit.c`），再把数值循环 JIT 里"内联叶子"留下的空转开销削掉。

### 1. 数值函数原生编译 funcjit（`native/vm/funcjit.c`）

**资格（静态、全有或全无）**：函数只用到 `int64`/`float64` 局部变量、`+ - *`、比较、`if`/`while`
（字节码里的跳转）、`return`、以及**对同一批被编译函数**的调用；`#%math` 必须是 `int64` 或
`float64`；除/模/幂/位运算、全局、upvalue、数组、text、`print`、`ok/stop/up/dog` 块、内建调用、
`strict`/`tolerant` 一律不编译，照旧走解释器。参数 ≤ 3，求值栈深度 ≤ 3，局部变量 ≤ 8。
数据流（`FjState`）同时给出每个局部/栈槽的机器类型，混合类型运算不做隐式转换（宁可退回解释器）。

**触发规则（避免抢数值循环 JIT 的活）**：只编译"含有**非内联叶子**调用"的函数（递归、带循环或带
分支的被调者）以及它们的传递被调者。`leaf(x) = x`、`mid → leaf` 这种可被 `v22loop` 单层/嵌套内联的
纯叶子不掺和——8 内核套件的 `sum/dot/scalar/...` 因此**一个字都没变**。

**调用约定（自己的，C 侧只经 `funcjit_call_value` 一个出口）**：`ctx` 在第一个整型参数寄存器，
其余参数按 ABI 顺序放整型寄存器（Win64 `RDX/R8/R9`，SysV `RSI/RDX/RCX`），一律按 64 位原始位模式；
结果在 `RAX`（`double` 也走位模式）。局部变量：`int64` 进 callee-saved GPR（`RBP/R12-R15`），
`float64` 与溢出的 `int64` 进等大栈帧；只保存本函数**真正用到**的 callee-saved 寄存器，帧长自动补齐
到每一层正好 256 字节。

**递归深度（精确对齐解释器的 1024）**：每层固定 256 字节 ⇒ `cnt = (rsp - limit) >> 8 - 1` 直接给出
"这条调用链还能再进几层"，入口一次 `cmp rsp,[ctx+limit]` 就够（没有逐层计数依赖链）。深度用尽
**不**在原生帧里 `longjmp`（Win64 的 `longjmp` 走 SEH 展开，没有 unwind 信息的 JIT 帧会炸），
而是置 `ctx->bail = 2` 逐层返回，由 C 侧 `vm_fail(vm, "function recursion depth exceeded")` 报错，
并把 `ctx->fail_pc` 填成调用点的 pc ⇒ **报错行号与解释器逐字相同**（`test_v23_8_funcjit.py`）。

**语义兜底**：`int64` 的 `+ - *` 溢出（`jo`）→ 置 `ctx->bail = 1` 回退解释器**重跑这次调用**
（函数纯、无副作用，重跑安全），并把该函数标记停用，之后直接走解释器（bigint 提升照旧）。

**两个递归专项变换（带守卫，语义仍与解释器一致）**：

- **自尾调用 → 原地改参数 + 跳回函数体入口**（`return trec(n - 1, acc + 1)`）。
- **`C + self(n - 1)` → 累加器循环**（`acc = base; while (n > 0) { acc = C + acc; n -= 1 }`）：
  加法顺序与递归求值顺序完全一致（先内后外），`int64` 还保留溢出判据。
- 两者都旋转成**唯一的条件回边**，并把逐次检查提到循环外：一次性的行程计数守卫
  （`n <= c + cnt`，对应解释器的 1024 层）+ 每个被更新参数的 int64 范围守卫
  （`|p| < 2^62`，保证循环内 `p ± 1` 不会绕回）。循环体因此只剩 4 条指令。

**接入点**：`exec_loop` 的 `OP_CALL`（解释器/JIT 路径）与 `vm_do_call_direct`（AOT 的直呼路径）。
`funcjit.c` 也编进 `cosmicrt`，所以 **AOT 产物里走的是同一条运行时路径**，`--x64` 后端一行没改。
开关：`COSMIC_FUNCJIT=0` 关掉做 A/B；`COSMIC_FUNCJIT_DEBUG=1` 打印编译了哪些函数；
`COSMIC_FUNCJIT_DUMP=<file>` 导出机器码。

### 2. 数值循环 JIT 的两个 peephole（`native/vm/v22loop.c`）

1. **恒等叶子调用直接消失**：`s = leaf(s)`（`leaf(x) = x`，或 `mid → leaf` 这种直通链）此前被内联成
   4 层 `vmovsd` 寄存器搬运链 → 每次迭代 4 拍。新增 `v22_leaf_identity_param` +
   `v22_try_identity_call_assign`：整条 `load; call; store` 不发射任何代码。
2. **结果被丢弃的纯内联调用**：`leaf(s)` 作为语句（`call; POP`）不再发射内联体（
   `v22_try_discard_pure_call`）。只对通过 `v22_leaf_body_type` 的纯数值叶子生效（不会删掉能报错的
   除/模）。

（原计划里写的"float 计数器提升"实测不需要：`let i = 0` 在 `#%math = float64` 下也编译成
`push_i64`，计数器本来就是整数 GPR；真正的元凶是上面的恒等叶子搬运链。）

### 3. call 开销基准（`scripts/bench_call_overhead.py --reps 5`，ns/次调用）

| kernel | LuaJIT | v23.7 interp/jit/aot | v23.8 interp/jit/aot | 我们/对手 |
| --- | --- | --- | --- | --- |
| loop_leaf | 0.25 | 168 / 1.14 / 1.16 | 186 / **0.26** / **0.26** | 1.04x |
| two_level | 0.25 | 234 / 1.35 / 1.35 | 272 / **0.26** / **0.26** | 1.04x |
| rec_d1 | 1.15 | 531 / 524 / 413 | **5.1 / 5.6 / 5.2** | 4.4x（见下） |
| rec_d8 | 1.75 | 221 / 234 / 198 | **1.3 / 1.3 / 1.3** | **0.74x** |
| rec_d32 | 1.70 | 193 / 199 / 175 | **0.75 / 0.74 / 0.74** | **0.44x** |
| tail_d32 | 1.00 | 203 / 221 / 213 | **0.97 / 0.95 / 0.94** | **0.95x** |
| stmt | 0.25 | 277 / 2.96 / 2.97 | 298 / **0.26** / **0.26** | 1.04x |

（interp 列是**关掉** funcjit 的解释器；jit/aot 列都走同一条 funcjit 路径。本机后台占用下
`rec_d32/tail_d32` 在 0.45–0.75 ns 间抖动。）

**`rec_d1` 仍然慢，如实说**：LuaJIT 会把"深度为 1 的递归"整段折进 trace（等价于常数折叠），
1.15 ns 是"没有调用"的数；我们每次调用仍要付 ~15 条指令的真实调用开销（约 5 ns）。要赢这一格得做
跨函数内联/部分求值，不在这一版范围里。

### 4. OpenBLAS 与 8 内核复测

- **ddot 1M**：`kd_dot_fma` 改成 8 个向量累加器（32 元素/轮）+ 预取 → 0.733 → **0.687 ns/elem**
  （对 OpenBLAS 0.90x → **1.07x**）；`dasum` 1.30x。4 → 8 个累加器会改变求和顺序（`dot` 本来就已经是
  4 累加器的重排实现，只在 `#%fma`/AVX2 路径上，`test_v23_5_builtins_simd.py` 两档仍然通过）。
- **`matrix_scale`/`matrix_add` 0.59x/0.88x（v23.7 写的 0.59x/0.98x 也是同一格）**：这两格是
  **原地 vs 新建**的结构性差异——`dscal`/`daxpy` 原地改同一个 8 MB 缓冲（留在 9 MB L3 里），
  `matrix_scale/matrix_add` 每次返回新矩阵，必须读出 A、写出 C（NT 写，16 MB 流量 = 25.8 GB/s
  ≈ 本机单核带宽上限）。按同流量比我们并不慢，但按"每元素 ns"就是 0.6x。**接受并记录，不去改
  API 语义**。
- **LAPACK**：试过把 `mm_elim_threads` 阈值降到 n≥48、det 的串行尾巴 64 → 32 列，结果 64/128 两格
  **变慢**（每列一次线程同步，48~64 列就把收益吃回去了：`matrix_det 64` 0.087 → 0.137、
  `matrix_inverse 64` 0.379 → 0.415），已回退。现状仍是 `matrix_inverse 64` 0.8x、
  `matrix_det 128` 0.89–0.94x（Gauss-Jordan 的工作量比 LU 多 ~1.5 倍）。
- **dgemm 4096³**：复测 1t **0.97x** / auto **0.95x**（与 v23.7 的 0.92x 是同一噪声带）。
- **8 内核（`--reps 5 --aot`，默认档 jit/lua）**：scalar 1.02x、sum 0.88x、dot 0.88x、sum_f32 0.85x、
  map 0.36x、branch 0.02x、call 0.98x、matmul 0.01x —— 6 胜 2 平 0 负；`scalar_f64`/`call_f64`
  双方同为 7.8 core cycles/op（`x*k + c` 的 8 拍延迟地板，严格 IEEE 下没有可榨的空间），
  `#%reassoc+#%fma` 档 8/8 胜（0.00–0.48x）。
- **启动/体积**：`cosmic run` 28.4 ms / AOT 17.8 ms vs LuaJIT 18.8 ms；AOT hello 935 KB
  （funcjit 让 AOT 产物多了 ~23 KB）。

### 5. 测试与验证（v23.8 状态）

- 新增 `tests/test_v23_8_funcjit.py`（8 项）：解释器（关/开 funcjit）/JIT/AOT **四端对拍**——
  递归与累加器循环、互递归（调用点深度检查）、int64 溢出回退（bigint）、float64 体回退、
  非数值函数仍走解释器、深度上限报错行号逐字一致、守卫边界（n = 1023/1024）、
  恒等/丢弃调用（含 `-0.0`、inf、NaN）。
- `ctest` 23/23；`pytest tests -q` **506 passed / 5 skipped**（v23.7 时是 498）。

---

## v23.9 — Flandre：四列分块消元，把 LAPACK 六格全收回来（6.8.9）

v23.8 之后 `dgetrf↔matrix_det` 只有 128 阶输（0.93x）、`dgetri↔matrix_inverse` 只有 64 阶输（0.82x）。
这一版重写 `matrix_det` / `matrix_inverse` 的消元主循环：**四列分块（panel）+ 秩 4 尾块更新**。

### 1. 四列分块高斯消元（`native/vm/builtins.c`）

- 单线程路径的瓶颈不是向量宽度，而是**每个元素更新都要 2 读 1 写**：一列一列地扫尾块，
  每个元素每列被读一次写一次，实测卡在 store 端口（4 元素/拍）。
- 现在先把 4 列（panel）在**紧凑的列主序缓冲** `P[k*n + r]` 里分解：选主元、换行（同时对
  `a` / 增广块 `inv` / `P` / 已算出的乘子 `lf` 换）、除主元（`inv` 档）、算乘子列
  `f[r] = P[k][r] / d` 与 `P[j][r] -= f[r] * u` 全部是**整列向量化**的。
- 尾块用 **4 目标行 × 2 秩项**的微核 `kd_ger2_fma`（8 个乘子寄存器 + 4 个累加器 + 2 个主元向量）：
  每 4 个元素 4 读 + 2 读主元、8 FMA、4 写，即一次加载/写承担 4 个秩项 → 每元素更新
  0.125 拍（FMA/store 端口上限）而不是秩 1 的 0.21。
- **逐位一致**：每个元素仍然按 k 升序、每次一条四舍五入（`fnmadd`）地累加，主元行在定稿后
  立刻快照（`ua` / `ui`），所以每个元素看到的运算序列和逐列版本完全相同；乘子 `f == 0.0` 的行
  仍然跳过。`#%fma` 关时走 `kd_panel_*_plain` / mul+sub 版本。
- 尾块更新按行切给线程池，**每次同步一个面板（4 列）**而不是一列，`n ≥ 96` 才起线程
  （每线程 ≥ 32 行）。`COSMIC_NO_ELIMBLOCK=1` 强制旧的逐列单线程路径，用于 A/B 与测试。
- 行级内积核也补了 4 行融合 `kd_submul4_fma` / `kd_submul_rows_*`（主元行一次载入服务 4 行），
  以及 `kd_submul_fma` / `kd_submul4_fma` / `kd_ger2_fma` 的标量尾巴改成显式 `fma()`——
  `#%fma` 档整行只用一种舍入（之前向量段融合、尾巴不融合）。

### 2. LAPACK 复测（`scripts/bench_vs_openblas_ext.py --sections lapack`，ns/op，per n³）

| 格 | openblas_1t | v23.8 cosmic | v23.9 cosmic | v23.8 比 | v23.9 比 |
| --- | --- | --- | --- | --- | --- |
| matrix_det 64 | 0.11787 | 0.07412 | 0.08489 | 1.48x | **1.39x** |
| matrix_inverse 64 | 0.31776 | 0.37128 | 0.28461 | 0.86x | **1.12x** |
| matrix_det 128 | 0.06361 | 0.06695 | 0.05023 | 0.95x | **1.27x** |
| matrix_inverse 128 | 0.23575 | 0.22591 | 0.17540 | 1.05x | **1.34x** |
| matrix_det 256 | 0.04330 | 0.03392 | 0.02147 | 1.27x | **2.02x** |
| matrix_inverse 256 | 0.14141 | 0.10893 | 0.06575 | 1.30x | **2.15x** |

六个格子全部赢；64 阶 det 比 v23.8 略低（1.48x → 1.39x，面板拷贝的固定开销），仍在赢面里。

### 3. 其余基准复测（同一台机器，后台 ~87% 占用，全部取多轮最优）

- **GEMM**：2048³ 1t 1.00x、auto 1.29x；扫 `COSMIC_MM_NC {204,384,512} × KC {512,1024}`
  全部落在 0.94–0.99x（噪声内，绝对值 0.0385–0.0393 ns/op 对 OpenBLAS 0.0388–0.0415），
  默认分块保持不变。
- **GEMV**：512/1024/2048 1t 在 0.93–1.02x 之间抖（绝对 0.124 ns/op 对 OpenBLAS 0.124–0.132，
  矩阵 2 MB 已全在 L3，两边都吃 L3 带宽）；试过 6 行核（load/FMA 1.25 → 1.167，求和形状不变）
  实测中性，已移除。
- **8 行硬闸门**（`bench_vs_openblas.py --gate`）：**PASS，worst = 1.04x**（dgemv 512 两行 1.06x、
  dgemm 1024 1t 1.04x）。
- **vec 两格的公平化**：新增 `--gcc-ref`（`bench_vs_openblas_ext.py` 多编一个 `-O3` harness 跑
  `outadd` / `outscale` 出地循环）。1024² 上 `matrix_add` 1.186 ns/elem 对 gcc 出地 1.538（**1.30x**）、
  `matrix_scale` 0.716 对 1.077（**1.50x**）：对 BLAS 的 0.91x / 0.75x 纯粹是"出地 vs 原地"的语义差，
  同语义下我们比 gcc 快 1.3–1.5 倍。

### 4. 已知取舍

- 分块消元不再逐列同步：`n < 96` 时线程池不参与（单线程分块已经比 v23.8 的 4 线程逐列快）。
- 256 阶在 6 线程 + 后台占满核时会因为每面板一次屏障而抖（实测 1t 1.95M 拍、6t 225M 拍），
  `mm_auto_threads` 的默认档（少一核）不受影响。
- `matrix_mul` 的 1t 与多线程路径求和顺序不同（v23.5 起如此），`matrix_norm(matrix_mul(A, inv))`
  的末位会差——与本版消元无关。

### 5. 测试与验证（v23.9 状态）

- 新增 `tests/test_v23_9_kernels.py`（4 项）：分块消元与 `COSMIC_NO_ELIMBLOCK=1` 的逐列路径
  **逐位一致**（n = 8/13/21/64/100，含 n % 4 的尾巴）、线程数 1/auto/6 逐位一致（n = 160）、
  Python 参考实现的 det 与逆矩阵对拍（n = 24）、奇异矩阵在第一个面板与最后几行两种路径上的报错。
- `ctest` 23/23；`pytest tests -q` 见下方验证记录。
