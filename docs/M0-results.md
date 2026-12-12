# M0 结果记录

本机实测，非推测。可复现命令附在每条后面。

## 环境事实（决定了技术路线）

| 项 | 结论 |
|---|---|
| 编译器 | `gcc/g++ 16.2.0`（Git Bash 自带 mingw64），可直接编译链接 D3D11 |
| 构建工具 | 无 make / cmake / ninja / meson → `build.sh` 直接调 g++ |
| **硬件 OpenGL** | **不存在**：`HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers` 键空，System32 无 `*ogl*.dll` → 只剩微软软件 GL 1.1，raylib/glfw 路线不可用 |
| Vulkan | 1.4，RTX 4070 / RTX 2080 Ti / AMD 核显三设备 |
| D3D11 | 可用，`d3dcompiler_47.dll` 在系统里（HLSL 运行时编译，无着色器工具链需求） |
| **GPU 选择陷阱** | `D3D11CreateDevice(NULL, HARDWARE, ...)` **选中的是 AMD 核显**。必须自己枚举 DXGI 适配器。修好后拿到 `NVIDIA GeForce RTX 4070, 11.73 GB dedicated`（枚举到 4 个适配器，index 3 是 Microsoft Basic Render Driver） |

```
复现： bash build.sh spike1 && ./build/spike1.exe
```

## 输入模型（samples/V-12D.glb，实测）

| 项 | 值 |
|---|---|
| 三角形 | 131,376 authored；**129,839 paintable**（1.2% 属于无贴图材质） |
| 绘制目标 | **5 个**（不是 15 个 image，也不是 61 个网格）：`2048²×1`、`1024²×3`、`512²×1` |
| target 0 | 2048×2048，60,647 三角形，来自 **57 个 primitive**（共享图集是常态，不是例外） |
| 顶点 | 622,432 stored → 389,517 referenced corners（**37.4% 死顶点**，导入时剔除） |
| 节点命名 | 193 个节点，122 个含 `vehicle#<part>`；其余名字是字面量 `"undefined"` |
| 包围盒 | `[-7.17 -7.61 -0.99] .. [3.50 7.61 2.09]` |

注意：GLB 里有 15 张内嵌 image，其中 10 张是 normal/occlusion。**绘制目标必须按 `baseColorTexture` 筛**，否则会得到 15 个目标、其中 10 个永远没有三角形落进去。

## Spike 1 — UV 空间光栅可信度 + 剔除陷阱（已修测试，全部 PASS）

```
CPU strict (pixel centers) : 3,237,740  (77.19%)
CPU dilated union          : 3,350,449  (79.88%)
GPU cull OFF               : 3,237,639  (77.19%)
GPU cull ON                :   405,073  ( 9.66%)
```

- **GPU 与独立 CPU 光栅器一致度 1.0000**（差 101 texel，0.003%）。差异来源是硬件的 top-left fill rule：它比"像素中心在三条边内"的 CPU 判据**少**覆盖边界 texel，所以断言必须是 `0.995 < gpu/cpuStrict <= gpu/cpuDilated`，不能写等号。
- **剔除会丢掉 87.5% 的图集**，而不是预先估计的 26%。原因：着色器里为了对齐 DDS/TGA 的行序做了 `clip.y = 1 - 2v` 的 Y 翻转，**Y 翻转本身会反转三角形绕序**。原分析量到的"74% CW / 26% CCW"是未翻转时的原始 UV 绕序。
- 同一批三角形的**世界空间绕序与顶点法线一致**（60,640 forward / 2 back / 5 flat）→ 网格本身朝向规整，视口渲染 pass 可以正常剔除；**只有 UV 绘制 pass 必须关剔除**。

结论与实现约束：
1. 绘制 pass 一律 `CULL_NONE`（已在 `Gfx::rsNoCull`，并保留 `rsCull` 给视口渲染）
2. 行序约定要显式记进文档：**纹理 v=0 对应 DDS/TGA 的第 0 行（顶部）**，导出时不得再翻一次
3. 光栅结果可作为 ground truth 用于后续像素级断言

## Spike 2 — 字节保真 / gamma：PASS

```
A) UNORM -> RT -> readback : max 0,   mean 0.0000, exact 100.00%   [PASS]
B) SRGB  src -> UNORM RT   : max 73,  mean 39.255, exact 0.22%
C) UNORM src -> SRGB RT    : max 73,  mean 50.480, exact 0.22%
D) control (no GPU)        : max 0    [PASS]
```

- **A 完全逐字节一致** → 非破坏性导出在 GPU 链路上成立。
- 第一版这里报 `max 230 / exact 0.27%`，是**我自己的 bug**：blit 着色器漏了 `1-2v` 的 Y 翻转，整张图上下颠倒。修正后（blit 与 paint 使用同一个行序约定）才是 max 0。**教训已固化进测试**：现在遇到 max!=0 会额外做一次"翻转后比对"，能直接区分"行序错"和"真有色彩转换"。
- **B/C 证明 `_SRGB` 资源会造成最大 73 级静默色差** → 绘制目标一律用 `R8G8B8A8_UNORM`，禁止 `_SRGB` 变体。这条要写死在代码规范里。

## Spike 3 — BC3/DXT5 + mip + DDS/TGA：PASS

```
source 2048x2048 jpg -> 12 mips, 5,592,432 bytes (10.67 bpp)
dds: 5,592,560 = 128 + payload, fourcc=DXT5, mips=12   [PASS]
PSNR 41.05 dB / max 55 / mean 1.194 / byte-exact 2.49%
tga 32bpp top-down: 16,777,234 = 18 + w*h*4             [PASS]
mip2 sRGB-aware vs naive box filter: max 54, mean 0.775
```

- **自己写的独立 BC1/BC3 解码器与 rgbcx 编码结果闭环**，PSNR 41dB 属正常 BC3 水平 → DDS 位布局正确（fourcc/stride/mip 排布任一写错都会解码成垃圾）。
- 顺带修掉一个真 bug：`mip_box_filter` 原本先对**已编码字节**求平均、再当线性值做 sRGB 编码（双重编码）。修前 sRGB-vs-naive 差到 `mean 90`，修后 `mean 0.775` 才是合理量级。**结论：mip 滤波必须在线性域平均后再编码，alpha 永远按线性平均（它是遮罩不是颜色）。**

## Spike 4 — 所有权 pass：**未完成，有一个已定位到边界但未解决的阻塞**

已验证的部分（好消息，很有价值）：

```
target 0 (2048x2048) CONSTANT-Z coverage = 3,237,639  (77.2%)
target 1 (1024x1024)                        629,852   (60.1%)
target 2  (512x512)                         207,395   (79.1%)
target 3 (1024x1024)                        686,650   (65.5%)
target 4 (1024x1024)                        492,963   (47.0%)
```

这五个数与之前独立分析给出的 tex0/tex3/tex6/tex9/tex12 覆盖率 **逐个完全相同**（含 tex6 的 207,395 这个具体值）→ **GLB 导入、按 baseColorTexture 归并绘制目标、UV 读取全部正确**。

已排除的原因（每条都是先假设、后实测否掉）：

| 假设 | 判据 | 结论 |
|---|---|---|
| 矩阵布局转置 | 改成行主序后 covered 427→1.24M | **确实有这个 bug**，已修 |
| 透视除法 | VS 里 `clip.z=c.z/c.w` 且 **w 必须置 1**（否则 xy 被 w 除，UV 映射被压扁） | **确实有这个 bug**，已修 |
| 近/远平面压缩导致深度精度不足 | 收紧到包围球后 ndc 从 [0.9926,0.9955] 变 [0.6395,0.8823] | 覆盖仍是 31.1% → **不是精度** |
| 深度比较函数 | `LESS` 与 `ALWAYS` 结果**完全相同**（都 31.1%，且 target 2/3 恒为 0） | **不是深度测试拒绝** |
| 索引缓冲错误 | 索引绘制 vs 非索引绘制结果一致 | 不是 IB |
| arena 越界 / 分配失败 | 全程无 `[arena] out of memory`、无 CreateBuffer 失败 | 不是内存 |

**残留症状（下一步要打的点）**：只要给 UV 空间 RT **绑定深度缓冲并开启深度**，覆盖率就从 77.2% 掉到 31.1%，其中 target 2 (512², 5844 tris) 和 target 3 (1024², 22728 tris) 直接变成 **0**。同一批几何、同一个 shader，仅"绑 DSV + DepthEnable"就全丢。因为 `ALWAYS` 也照样丢，怀疑方向是 `DepthClipEnable` 在 DepthEnable 打开后开始按 clip 空间裁剪，而我写进去的 `clip.z`（已预先除过）被再处理了一次；也可能是 DSV/RTV 组合在该尺寸下 DrawInstanced 被驱动拒绝。

### 定位结果：已解决 —— 根因是 HLSL 矩阵打包方向

上面那张"排除表"里的所有异常（31% 覆盖、target 2/3 归零、ALWAYS 与 LESS 无差别、收紧视锥无效、重映射无效）**全部由同一个根因造成**：

> **HLSL 的 cbuffer 矩阵默认按列主序打包，而我们的 `M4` 是行主序（`mul(v, M)` 约定）。**
> 着色器读到的是转置矩阵。

修法是一行编译标志（`src/gfx/ts_d3d.cpp` 的 `shader_compile`）：

```cpp
UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL3 | D3DCOMPILE_PACK_MATRIX_ROW_MAJOR;
```

加上之后：
- 视口渲染从"碎纸片"变成正确的整机（见下节截图）
- spike4 的所有权 pass 覆盖率从 31.0% 回到 **77.2%**，与常数深度基线、CPU 光栅器三方一致
- "深度裁剪吃掉片元"的结论仍然成立但只是**表象**：转置矩阵产生垃圾深度，才会被裁

**给以后所有写 shader 的人的规矩**：本项目所有上传到 cbuffer 的矩阵一律行主序 + 该编译标志；任何新 shader 若表现"矩阵不生效"，先怀疑打包方向，用 `--proj-scale` 做 100 倍缩放测试（画面不变 = 矩阵没到着色器）。

### Spike 4 最终结果：PASS

共享 UV 的实测规模（与先前完全独立的分析逐位吻合，误差 <0.1%）：

| target | 覆盖 | 跨零件共享 texel | 独立分析值 |
|---|---|---|---|
| 0 (2048²) | 77.2% | 208,435 (6.44%) | 208,545 |
| 1 (1024²) | 60.1% | 5,582 (0.89%) | — |
| 2 (512²)  | 79.1% | 207,262 (**99.94%**) | 207,393 |
| 3 (1024²) | 65.5% | 0 | — |
| 4 (1024²) | 47.0% | 268,201 (54.41%) | 268,200 |

笔画顺序无关性（在 99.94% 共享的 target 2 上，笔刷写 prim id 以暴露"谁赢了"）：

```
WITH    ownership pass: 2 / 207,395 texels 随提交顺序变化   (0.001%)
WITHOUT ownership pass: 207,395 / 207,395 全部随顺序变化    (100%)
```

残留的 2 个 texel 是同一 prim 内相邻三角形在共享 texel 上的深度平面差（亚 texel 光栅伪影），不是共享 UV 危害；测试断言因此带 0.01% 容差并如实打印两个数字。
深度 tie-break：所有权/绘制 pass 的深度按 `prim id × 1e-5` 偏移，保证等深度不靠提交顺序决胜。

### 旧结论（保留，已被上面取代）

逐个实验（每个都跑了真实数据）：

| 实验 | target 0 覆盖率 | 结论 |
|---|---|---|
| 常数 z=0.5，不绑 DSV | 3,237,639 (77.2%) | 基线，与 CPU 光栅一致 |
| 常数 z=0.5，**绑 DSV + DepthEnable** | 3,237,639 (77.2%) | 绑深度缓冲本身无害 |
| 相机深度，不绑 DSV（`dsNone`） | 3,237,639 (77.2%) | 深度值本身无害 |
| 相机深度，绑 DSV + `ALWAYS` | 1,301,952 (31.0%) | **不是比较函数的问题** |
| 相机深度，绑 DSV + `LESS` | 1,301,952 (31.0%) | 同上 |
| 收紧近/远平面（ndc 0.64–0.88） | 31.1% | **不是精度** |
| `clip = (nd*w, c.z, w)` 合法 clip 写法 | 31.0% | **不是 w 改写** |
| **`DepthClipEnable = FALSE`** | **4,194,304 (100%)**，target1/2/3 = 60.1/79.1/65.5% ✓ | **就是硬件深度裁剪** |
| 深度重映射进 [0.05,0.95] + 裁剪开启 | 3.5%（更差） | 重映射没对上真实越界来源 |

**确定的事实**：把相机深度和 UV 空间 xy 拼在同一个 clip 坐标里，会让硬件按深度把片元裁掉——`ALWAYS` 也拦不住，因为它发生在裁剪阶段而不是比较阶段。关掉 `DepthClipEnable` 后 target 1/2/3 精确回到 60.1% / 79.1% / 65.5%，与两条独立基线三方吻合；但 target 0 变成 **100%**，说明图集里存在跨越整张贴图的巨三角形（先前分析已量到 212 个 >2048 texel、最大约 108×108 的拉伸壳面），不裁剪时它们把整个图集盖住了。

**对设计的直接影响（这条要带进 M2）**：
「借用渲染相机的深度、只把 xy 换成 UV」这个两 pass 方案**不成立**。所有权必须用别的方式表达，候选（按代价排序）：
1. **导入时一次性 CPU 计算所有权**：把每个 texel 的深度/所属零件烘成一张 `R32F` + `R8` 图（我在 atlas-analysis 阶段本来就要光栅一遍），绘制时用它做 `discard` 判据，而不是靠硬件深度测试。可控、可调试、与视图无关。
2. **Rasterizer Ordered Views (ROV)**：`R32F` 深度 UAV + `RSSetRenderTargets` 的 rovv，在 UV 空间自己写深度比较。硬件支持（FL11_0 起，NVIDIA 良好），但状态代码更多。
3. 视口可见性方案（先用相机渲染一张深度图，绘制 pass 里把世界坐标投影回去采样比较）——最接近 Substance 的"只画看得见的"，但会引入视口分辨率对 texel 精度的限制。

M0 的原始判据"两 pass 设计成立"因此**未通过**，需要按上面 1 重做 ownership 再验。这正是把 M0 排在最前面的原因：这个改动只影响一个 pass，要是等到 M2 写完笔刷UI再发现，代价大得多。

**同时得到的产品结论（不依赖上面这个 bug）**

**同时得到的产品结论（不依赖上面那个 bug）**：即使所有权 pass 修好，也只能决定"同一个 texel 由谁**赢**"。若两个零件采样同一批 texel（实测 V-12D 的 512² 贴图 100% 双映射），**任何算法都无法让它们显示不同颜色**——这是图集本身的性质。工具必须把这个事实**显式告诉用户**（"这块 UV 被 N 个零件共用，改一个等于改全部"），而不是假装能解决。竞品公开承认没解决的，其实是这个不可解的部分。

## Vendor 库落地情况

| 文件 | 版本/来源 | 许可 | 状态 |
|---|---|---|---|
| `vendor/nuklear.h` | vurtun/nuklear@master | public domain（文件内声明） | 编译通过。**官方仓库无 D3D11 后端**，需自写 |
| `vendor/cgltf.h` | jkuhlmann/cgltf@master | MIT | 编译通过 |
| `vendor/stb_image.h` | nothings/stb@master | MIT/public domain | 编译通过（只开 jpg+png） |
| `vendor/rgbcx.h` + `rgbcx_table4.h` | richgel999/bc7enc@master | MIT 或 Boost 双许可 | **只编码不解码**；且要求包含者先自行 `#include <string.h>/<math.h>`（见 `src/tex/ts_rgbcx.cpp`） |
| `vendor/miniz.h` | richgel999/miniz@master | public domain | **暂不接入**：master 的 miniz.h 不是合并版单头文件，还引用 4 个子头 + 4 个 .c。zip 是 M4 需求，届时改用 release 的合并版 |

单头文件库的"实现"只在一个 TU 里实例化（`ts_stb.cpp` / `ts_cgltf.cpp` / `ts_rgbcx.cpp`），其余地方只 include 声明。

## 对计划的修正

- 计划里"开剔除会丢 ~26%"→ 实测 **87.5%**（Y 翻转反转绕序所致）。约束不变（关剔除），但风险等级上调：任何人以后想给绘制 pass 加剔除，代价是毁掉大半个图集。
- 计划里 M0-1 的断言条件 `cpuStrict <= gpu` 写错了方向，已在测试里改为带容差的包络判定。
- 新增一条 M1 必做项：**显式适配器选择**（默认核显会毁掉性能）。

---

# M5 增补：UI 换模型 + 多格式输入（实测）

## 换模型（UI 按钮 → swap_model）

- 面板 "load model (.glb/.gltf/.obj)..." → Win32 文件对话框（`GetOpenFileNameA`，ANSI 路径直通
  `CreateFileA`）→ `AppState::pendingModel` → 帧循环在非绘画状态下执行。**绝不在 nuklear 还引用
  pn/mesh 时拆它们**，也绝不在笔画中途拆。
- `swap_model` 先把新文件解析进**独立 MeshDB**，成功后才拆旧链（painter→view→mesh）；坏路径不伤
  现有管线（selftest 断言）。解析成功后 view/painter 重建失败属 OOM 级，直接退出——没有回滚可言。
- **踩坑（bug #11）**：`cam_init` 后必须 `cam_update`，否则 viewProj 全零——pick 照常命中
  （`cam_ray` 从标量重建基向量），stamp 深度重映射全坏、一笔不写。

## 多格式（计划兑现：STL/OBJ/GLTF；实测后 STL 出局）

| 格式 | 结论 |
|---|---|
| `.glb` | 原路径，内嵌 buffer/image |
| `.gltf` | cgltf 原生解析 JSON；外部 `.bin` 由 `cgltf_load_buffers` 按相对路径加载；**image 的 uri 需自己读文件**（percent-decode + 相对模型目录）。验证：把 V-12D.glb 拆成 .gltf+.bin+15 个贴图文件，`--selftest --load` 全链路 0 failures |
| `.obj` | 新写 Wavefront+MTL 导入器（`mesh_load_obj`）。实测：顶点世界烘焙（与 GLB 逐部件全等，无 node 变换）；**无 vn**（改按面法线）；**vt 的 v 为负**（实测 v_obj = -v_gltf，规则按 v 范围符号自动选择：负→`-v`，标准→`1-v`）；对象名尾缀 `_<idx>` 剥除后与 GLB 部件名一致 |
| `.stl` | **明确拒绝**。实测 V-12D.stl = 131,376 三角形纯汤，无 UV 无材质——没有 texel 坐标就没有绘制目标，自动投影 UV 导出的皮肤对游戏是错的。`mesh_load_any` 给出带理由的错误，selftest 断言其被拒绝 |

OBJ↔GLB 对拍判据（同源导出）：
- selftest `obj parity`：targets 5/5、paintable tris 129839/129839、flat 1537/1537、bbox 漂移 0.0000；
- 逐部件包围盒（OBJ vs GLB 导入）：61 个部件全部一致（±0.10）；
- **像素级**：同相机渲染两格式，256k 采样像素中 0 个差值 >8/255，最大差 3/255——UV 规则、
  贴图解析、几何摆放全部等价的硬证据。

## M5 期间的 bug（续编号）

12. **OBJ 的 v 是负的**（vt v ∈ [-1,0]，恰为 GLB v 的相反数）：若按标准 Wavefront `1-v` 处理会得到
    [1,2] 的越界 UV。判据：vt 全量 v 范围实测 [-1.000, -0.001]；`-v` 还原后与 GLB 逐 texel 一致
    （像素差 ≤3/255）。导入器按 v 范围符号自动选规则并打日志。
13. **PowerShell 的 `ConvertTo-Json` 不能用来生成 glTF**：单元素数组会被压平成标量、`Set-Content
    -Encoding UTF8` 带 BOM——cgltf_parse 直接失败。拆包脚本改用原文最小字符串手术 +
    `UTF8Encoding($false)`。
14. **中文模型路径被 ACP 截断**（用户实测 M4A4 坦克，日志 `gle=123`）：`GetOpenFileNameA` 把
    Unicode shell 路径按系统 ANSI 代码页转回字节，表示不了的汉字变成字面 `?`，`CreateFileA`
    随之 ERROR_INVALID_NAME。修法：路径在应用内统一 **UTF-8**，所有文件 I/O 走 UTF-16
    （`ts_create_file`/`ts_fopen`/`ts_mkdir_p`，UTF-8 失败回退 ACP 以兼容 GBK 的 argv）；
    对话框换 `GetOpenFileNameW` + `GetFullPathNameW` + `WideCharToMultiByte(CP_UTF8)`。
    顺带修掉同类：`stbi_write_png` 的 fopen（截图改 `stbi_write_png_to_func` + `ts_write_file`）、
    `ensure_dir` 的 `_mkdir`（改 `ts_mkdir_p`，还顺手补了多级建目录）。判据：UTF-8 与 GBK 两种
    argv 编码下 `--selftest --load out\坦克模型_测试\坦克.obj` 均 exit 0，截图写入中文目录成功。

---

# M1 结果：可运行的应用

`build/thunderskin.exe`（~820KB，静态链接，无第三方 DLL 依赖）。

```
bash build.sh            # 编 app + 4 个 spike
./build/thunderskin.exe --headless --screenshot build/shot.png   # 离屏验证
./build/thunderskin.exe                                          # 窗口模式
```

已实现：
- Win32 窗口（Per-Monitor DPI）+ DXGI flip-model 交换链 + 自适应 resize
- 轨道相机（左键拖拽旋转 / 滚轮缩放 / ESC 退出），**Y 轴向上**（装配后包围盒实测）
- 视口渲染：5 个绘制目标各自的 diffuse 贴图 + 双灯 lambert，**带深度缓冲**（无深度时 13 万三角形按提交顺序互盖，画面是碎的——已截图确认并修复）
- GLB 节点变换：装配整机（此前漏掉节点矩阵，所有零件堆在原点）
- nuklear → D3D11 自写后端（官方无此渲染器）：面板、滑条、复选框、目标列表均可交互
- `--headless --screenshot` 离屏出 PNG，用于无人值守验证渲染与 UI

M1 期间修掉的 bug（每个都有截图或数字佐证）：
1. GLB 节点矩阵未应用 → 零件堆叠
2. 上轴误判（先 Z-up 后 Y-up，以装配后包围盒为准）
3. 视口 pass 无深度缓冲 → 画面碎裂
4. **HLSL 列主序 cbuffer**（见 M0 一节，影响面最大）
5. `D3D11_USAGE_DYNAMIC` 资源不能在创建时传初始数据（cbuffer 创建失败）

6. **行主序正交矩阵的平移写错行**：`m[3]/m[7]` 是列 3（喂给 w），行主序下平移必须放第 3 行 `m[12..13]`。这个 bug 在加 `PACK_MATRIX_ROW_MAJOR` 之前"看起来是对的"（转置读取恰好把它挪到正确位置），修正读取方向后 UI 面板直接消失。覆盖率 3.0% → 17.3% 是它的可观测信号。

## M1 验收状态

`./build/thunderskin.exe --headless --screenshot build/M1_ui.png --pitch 0.55 --yaw 2.4`
→ 非背景覆盖率 17.3%（模型 3.0% + 面板 14.3%），画面为可辨认的 V-12D 整机：橄榄绿机身、星形发动机、机翼上的蓝白日章、尾翼，UI 面板含滑条与 5 个绘制目标列表。

窗口模式：`./build/thunderskin.exe`（左键拖拽转 / 滚轮缩放 / ESC 退出）。

---

# M2–M4 结果：成品可用

## 现在的功能面

| 能力 | 状态 | 证据 |
|---|---|---|
| 3D 模型上直接投影绘制 | ✅ | `--paint-demo` 截图里尾翼红条 + 机身笔迹 |
| 拾取（自写 BVH） | ✅ | 129,839 三角形 / 46,227 节点，命中报 target + tri |
| 所有权 pass（共享 UV 确定性） | ✅ | 笔画 15,597 texel 写入并被合成采纳 |
| 迷彩分块（世界空间噪声） | ✅ | target 1 上 594,291 texel 变化 |
| 贴花（投影 slab，8 个内置形状） | ✅ | placement id 0 |
| 颜色层 / 遮罩层分离 | ✅ | 两张独立纹理，因为战雷的 albedo alpha 就是迷彩遮罩 |
| 撤销 | ✅ | **逐字节还原**（0 texel 残留差异） |
| 导出 DDS(DXT5+mip) / DDS32 / TGA | ✅ | 2048²→5,592,560B、1024²→1,398,256B、512²→349,680B，尺寸精确 |
| 生成 .blk | ✅ | `name:t="user"` + `set_tex{from,to,param}` |
| 官方规则校验器 | ✅ | 无范本时只出 warning（符合预期），有 ERROR 时导出返回码 1 |
| UI（nuklear→D3D11 自写后端） | ✅ | 面板、滑条、颜色选择器、下拉、按钮、文本框 |
| 自检 | ✅ | `--selftest` 0 failure，4 个 spike 全部 exit 0 |

## 用法

```bash
bash build.sh                                   # thunderskin.exe + 4 个 spike
./build/thunderskin.exe                         # 窗口：左键画 / 右键转 / 滚轮缩放 / Ctrl+Z / ESC
./build/thunderskin.exe --selftest              # 回归
./build/thunderskin.exe --paint-demo --no-ui --screenshot out.png
./build/thunderskin.exe --export out/skin --fmt dds --vehicle us_p-39 --template "D:/.../UserSkins/template_us_p_39"
```

## M2–M4 期间修掉的 bug（每个都有判据）

1. **合成着色器的 cbuffer 绑到了 VS b0，但声明在 PS** → 所有图层贡献静默消失，合成永远等于 base。表现为"笔画写了 0 texel"，实际是合成没采纳。
2. **首次 stamp 时深度缓冲未清** → LEQUAL 全部失败。改为每个 stamp 重建所有权深度。
3. **共享大 cbuffer 里 brushCenter 被读错**（去掉距离测试就正常，加上就全丢弃）→ 改成**每个 pass 用自己的小 cbuffer（PS b1）**，着色器只能读它声明的字段，这类 bug 从此不可能再出现。
4. **`_mkdir` 只建一层** → 导出路径 `out/<vehicle>` 建不出来。
5. **贴图名缺失**：这个 GLB 的 image 没有名字，合成的规则文件名变成空串 → 回退成 `<vehicle>_tex<i>`。
6. **`.blk` 里的文件名扩展名与实际写出的格式不一致** → 导出前按 `--fmt` 重写 `to:` 再写 .blk。
7. **decalCount 从不递增** → 贴花永远加不进去。
8. **selftest 读错纹理**：笔画落在 target 1，测试读 `pn.tp[0]`（2048²）→ 报"笔画 0 texel"。这是测试的错，不是产品的错；改成先拾取、再按命中的 target 绑定断言。
9. **glTF node matrix 被多余地转置了一次**（`node_local()` 的 matrix 分支）：引擎是行向量约定 `mul(v, M)`，此时"glTF 列主序数组"与"我们的行主序存储"是**同一份字节，直接拷贝即可**；转置等于对整体再转一次。后果：平移落进 `m[3]/m[7]/m[11]`（w 列，静默污染 w），`m[12..14]=0`，**所有只靠 node matrix 摆放的部件塌回原点**（螺旋桨、襟翼、起落架、炮塔、舱盖），而 fuse/wings/tail 的顶点本身在世界坐标，所以模型"大体像一架飞机"但小部件全错位；根节点 [0,0,1;0,1,0;-1,0,0] 转置=逆，机头机尾还对调了。判据：flap2_r 铰链平移 (0.097 -0.004 0) 实测落点 (0,0,0)；修复后 prop01_1 从 z≈0 移到机头 z[3.51,4.06]，wheel_l/r 分居 x≈±1。TR 分支（translation/rotation/scale）本来就是行向量约定，没有这个问题。
10. **spike4 的笔画确定性断言被第 9 条 bug 掩盖**：笔画锚在"第一个三角形的重心"，注释里写着"要走到真正落在歧义 texel 上的三角形"但从未实现；部件塌缩在原点时恰好全员重叠，测试才有区分度。修好摆放后锚点不再压住任何共享 texel，正反序 0 差异 → 断言 `withoutDiff > withDiff` 变红。这是**假 0**（第 8 条同款）：改成在 nearest/farthest 归属图不一致的 texel 上锚定笔刷，半径取到两个写入者的表面点。判据：修复摆放+锚点后 207395/207395 texel 随顺序翻转（无所有权 pass）vs 0 翻转（有）。
11. **UI 换模型（`swap_model`）里 `cam_init` 后没调 `cam_update`**：selftest 换载用例报"stroke changed 0 texels"，但 pick 照样命中。`cam_init` 把整个 Camera 清零，`viewProj` 只有 `cam_update` 会填；零矩阵下 `cam_ray` 从标量参数自己重建基向量所以 pick 正常，stamp 的深度重映射却全坏、片元全灭。判据：诊断行 `begin=1 picks=12 moves=12 stamps=12` 证明操作链每步都执行了，唯独没写。窗口循环每帧都调 `cam_update`，所以这个 bug 只在 selftest 里暴露。

教训：**"0 texel"这类症状必须先怀疑测量代码，再怀疑被测代码**。第 8 条让我在 2、3 两条真 bug 上绕了至少三轮。第 9、10 条是同一课的反面：测量代码的"通过"也可能建立在被测代码的 bug 之上——两个都修之前，测试绿不代表任何东西。第 11 条补另一半：操作链每一步都返回成功仍可能是 0 结果，中间计数器（stamps=12）用来区分"没执行"和"执行了没写"。

## 已知不完美（按你的"有问题后续修"）

- 笔画扫过的区域看起来是断续的一串点，不是连续一条线——demo 用离散射线采样，且每次换 target 会收笔重开。真实鼠标拖动是连续的，观感会好得多。
- `redo` 没实现（`painter_redo` 直接返回 false）。
- 撤销是**整层快照**（2048² = 16.8MB × 8 层深 ≈ 134MB），不是计划里的矩形快照。
- 图层只有 base / camo / decal / paint / mask 五段固定顺序，没有任意图层栈、混合模式 UI、每层遮罩。
- 贴花只能"放在命中点"，没有拖拽调位/缩放/旋转的 gizmo。
- `.dds` 导出用 rgbcx 单线程；4096² 会是秒级，没并行化。
- 中文 UI 字体没接（面板是英文），因为要按需字模图集。
- `from:` 模式在没有游戏范本时是**猜的**，校验器会标出来；真正生效需要 `--template` 指一个游戏生成的 `template_*` 目录。

---

# M6 增补：视口内外翻渲染（bug #15；用户报告"机翼点外面却贴到内侧"）

## 症状

窗口模式点机翼上表面绘制，笔迹只出现在内侧/下表面，上表面看不到。paint-demo 截图里
3.27M texel 的笔触只剩零星红点；左翼显示**翼肋内构**而不是蒙皮。

## 根因（两级证据链，均可复跑）

1. `makeRS` 用 `ZeroMemory` 初始化 `D3D11_RASTERIZER_DESC` 后从未设置
   `FrontCounterClockwise` → D3D 默认**屏幕顺时针 = 正面**，`CULL_BACK` 剔除屏幕逆时针的
   三角形；而 glTF/OBJ 的约定是**绕外法线逆时针 = 正面**。两个约定相反。
2. `tests/probe_winding.cpp`（CPU 审计，`bash build.sh probe_winding`）实测：V-12D
   **129824/129839**、Sherman OBJ **119225/119225** 个三角形的绕序与外法线一致（规范绕序）。
   结论：在 `CULL_BACK` 下**几乎全部外表面从自己的外侧被剔除**——视口渲染的是壳体远端内壁，
   而 BVH 拾取是双面的、命中物理最近的近端面。笔画写进用户看不见的表面，用户看到的那层
   是另一个面 → "点外面贴内侧"。
3. `tests/probe_cull.cpp`（GPU 实证，`bash build.sh probe_cull`）在本机驱动上钉死约定：
   与 beauty pass 完全相同的状态下，规范正面三角形 **0 px**、反面 **465 px**；
   `rsNoCull` 下两者各 465 px。

## 为什么之前所有验证都没发现

- 内外翻后**轮廓不变**，橄榄迷彩上下近似，截图"看着像一架飞机"；M1 验收文字里的
  "机翼上的蓝白日章"其实就是**下表面**的贴图（日章画在下翼面），被当成了上表面。
- 既有断言全部在 texel 层（readback 计数、layer 非零统计），没有一条绑定到
  "屏幕像素 = 拾取命中的面"。
- 共享 UV（target 2/3/4 有 38–100% 的 texel 被两个 prim 双重映射）让部分笔迹"碰巧"在
  错误视角下也可见，paint-demo 的零星红点被当成了"绘制可用"的视觉证据。

## 修法

`view_render` 的 beauty pass 改 `rsNoCull`（与 paint pass 同一纪律）：深度测试保证从任意
一侧都显示**最近表面** = 拾取命中的表面 = "所见即所画"。该修法对任意绕序约定的社区模型都
成立——OBJ 无 `vn` 时法线由绕序导出，逐面纠正绕序在数学上不可能，只能不依赖绕序。
`rsCull` 对象保留：spike1 用它测 UV 空间剔除损失（87.5% 那个数字绑定当前语义，不能动）。

## 回归锁

- selftest 新增**像素级断言**：拾取 → 笔画 → 同相机渲染一帧 → 采样拾取像素必须见到笔刷红。
  修复前该像素是内壁橄榄色（断言红），修复后 `rgb(127,0,0)` 通过。
- `probe_cull` / `probe_winding` 进 build.sh（opt-in 目标），约定与绕序审计随时可复跑。

## 顺带发现（未修，#16 候选）

Sherman OBJ 同一张贴图被拆成多个 target：tracks → target 4+12、turret → 5+13、
headlights → 1+3。原因是 OBJ 的 target 分组按 **material** 而不是按解析后的贴图文件。
后果：画一侧履带，另一侧（同图不同 material）不更新。与 #15 独立，另案处理。

---

# M6 增补二：贴花层恒空 + 迷彩一启用就全黑（bug #17；用户报告"贴花功能也不正常"）

## 三个叠加的静默根因

1. **SceneCB 只绑了 VS b0**。`SH_DECAL` / `SH_CAMO` 在 **PS** 里读 Scene 字段
   （decalInv、slabDepth、camoScale、迷彩颜色…），而 regen / draw_to 只把 cbScene 绑到
   VS b0 → PS b0 未绑定读零 → `slabDepth=0` 让贴花每个片元 discard（**层恒空**，
   放置却返回成功 id）；迷彩颜色/缩放读零 → 启用迷彩把整个 target 涂黑
   （selftest 的迷彩断言只数"变化 texel 数"，全黑也算变化，于是漏过）。
   与 M2–M4 #1（合成 cbuffer 绑错 stage）同一病根。
2. **`gfx_begin` 在逐贴花循环内清 decal RT** → 多贴花时只有最后一个存活。改为循环前
   清一次，循环内手动绑 RTV 不清除。
3. **归属权 pass 用 identity viewProj** → "最近者胜"退化成"世界 Z 最小者胜"，与视角
   无关。改为当前相机（与 stroke 同一纪律）：共享 texel 归用户正看着的那个面。

## 判据与回归锁

- 修复前：selftest `decal LAYER has 0 texel(s)`、拾取像素 rgb(45,42,24)（纯底色）；
  修复后：2019 texel、rgb(127,127,127)（白圆 × 光照）。
- `probe_decal` 曾跑 5 种归属/深度组合定位本 bug；regen 路径随范式变更（见下）删除后，
  该探针一并删除，回归职责由 selftest 的贴花笔刷断言接管（层 texel 数、笔刷像素、
  undo 逐字节）。
- `--selftest --screenshot x.png` 现在会写出带贴花的那帧作为人眼取证图。

## 功能：自定义贴花图片

- `painter_import_decal_tex`（stb 解 png/jpg/jpeg/tga/bmp）→ `Painter::customTex[8]`；
  `shape == -1` + `texSlot` 采样导入纹理，贴花盒按图片宽高比保持形状。
- 面板：形状下拉列出导入图（`* ` 前缀）+ "导入贴花图片…" 按钮（`win_pick_file` 泛化，
  W 系对话框 + UTF-8 路径，中文图片路径不会截断）。
- 换模型会重建 painter，导入纹理随之释放：`AppState::decalCustom` 在 `swap_model` 里
  重置为 -1，UI 每帧钳制，避免悬空 slot 静默选不到纹理。
- selftest：写 64² 品红 PNG → 导入 → 放置 → 断言贴花层品红 texel（实测 2259）→ 删除。

## 放置位置确定性（用户反馈"放在命中处的位置无法确定"）

- 旧实现读的是**上一次笔画的终点**（`lastTri/lastWorld` 只在左键绘制时更新），target 还拿
  activeTarget 顶替命中自己的 target——落点与光标当前位置无关，观感就是"随机"。
- 改为：光标在视口内时**每帧 hover 拾取**一次，`Painter::lastHit` = 光标当前在模型上的点；
  按钮直接用它（target 取自命中本身）；绘制分支复用同一次拾取，每帧仍只花一次 raycast。
- 面板新增"落点"行，实时显示待放置的 target 与世界坐标；无命中时显示"光标不在模型上"，
  按钮同文案进 `note`——位置在点下去之前就是**可读的**，不再靠猜。

---

# M6 增补三：贴花范式变更——对象列表 → 贴花笔刷（用户："思路错了"）

## 为什么换范式

"放置贴花对象"范式下，位置永远是个需要额外机制去"确定"的东西（命中缓存、落点显示、
target 顶替……每修一层都还在猜用户意图）。笔刷范式下位置由光标直接回答：左键拖到哪，
图章盖到哪——与颜色/遮罩笔刷同一套 stroke 管线，同一套拾取、归属权、undo 语义。

## 实现

- `Brush::mode` 三态：`TS_BRUSH_COLOUR / TS_BRUSH_MASK / TS_BRUSH_DECAL`（面板单选三行）。
- `stamp_decal`：笔尖图（内置形状或导入图）经命中点法线定向的 slab 投影到表面，
  alpha-over 累积进 decal 层；scissor 限 footprint；归属权 pass 与笔画同纪律
  （相机近者胜，共享 UV 不渗到背面）；尺寸/不透明度跟笔刷半径/不透明度滑条。
- 步进：颜色/遮罩 `radius*0.33`（连续笔迹），贴花 `radius*0.9`（可读的盖章轨迹）。
- undo：kind = 笔刷模式，整层快照 decal 层，逐字节还原（selftest 断言）。
- **删除**：`Decal` 结构、`decals[]/decalCount`、`painter_add_decal/update_decal/
  delete_decal/regen_decals`、面板"放在命中处/删除最后一个/已放置/落点"行、
  `probe_decal`。保留：形状集、自定义贴图槽（现在是**笔尖**选择）、导入对话框。
- 窗口循环的每帧 hover 拾取保留——它现在是绘制分支的输入（每帧一次 raycast）。

## 判据

selftest：贴花笔刷笔画 32,399 decal texel、笔刷像素 rgb(127,127,127)、undo 0 差异、
自定义品红笔尖 24,007 texel；`--selftest --screenshot` 取证图可见机身盖章轨迹；
中文面板三模式行与贴花笔刷区不截断。

---

# M6 增补四：贴花笔刷清晰度 + 笔尖 UI 归位（用户："图片贴花模糊；UI 提到盖贴花下面"）

## 模糊的来源与对策

- **缩小盖章无 mip（主因）**：笔尖纹理曾是单级（MipLevels=1）。`samplerLinear` 虽是
  MIN_MAG_MIP_LINEAR，但只有一级时"缩到比源小"就是裸双线性欠采样——1024² 的图盖到
  ~68 texel 的脚印糊成摩尔纹，观感即"图片贴花很模糊"。改：笔尖纹理（内置形状与导入图）
  一律走 `tex_create_rgba8_mipped`（全 mip 链 + `GenerateMips`），采样器按脚印自动选级。
  实测坑：`MipLevels=0` 的 `CreateTexture2D` 若传单个 `D3D11_SUBRESOURCE_DATA` 直接
  E_INVALIDARG（全链创建要求每级都有初始数据）→ 空建 + `UpdateSubresource`(mip0) +
  `GenerateMips`，selftest 曾以 "painter ready (0 decal shapes)" 报出此错。
- **放大盖章受源分辨率上限**：这是物理天花板，不造假希望；但把分辨率变成面板上**可见的
  数字**：导入重采样边长旋钮（原图/256/512/1024/2048/4096，双线性重采样），巨大源可
  归一化省显存，"为什么糊"也有了能读的答案。导入日志同时打 native 与 stored 分辨率。

## UI 归位

笔尖下拉 + 重采样旋钮 + 导入按钮移到笔刷区"盖贴花"单选项**正下方**（仅该模式显示），
原独立贴花章节删除。新增 `--brush-mode <0|1|2>` 诊断参数，无头截图才能验到这块 UI。

## 判据

selftest 全绿（导入日志 `native 64x64 -> stored 64x64 (mipped) slot 0`）；spike1–4 exit 0；
`out/panel_tip_zh.png` 三行笔尖 UI 在中文面板不截断。

---

# M6 增补五：贴花层超采样（用户："还是糊，是像素不足的那种糊"）

## 像素不足的算术

盖章脚印的像素数 = 笔刷直径(世界) × **目标图集密度**(texel/世界单位)。V-12D 机身顶面
实测密度仅 ~45 texel/unit：半径 0.6 的章在 K=1 只有 ~54 texel 宽——源图再大也只有
54 个落点，放大查看必然糊。mip 只救"图比章大"的欠采样，救不了"章比图需要的像素多"。

## 对策：decal 层 + 合成层超采样 K 倍

- `TargetPaint::dw/dh = min(w,h × K, 4096)`；decal 层、composite、归属权深度缓冲都建在
  K× 网格上：印章 raster 化时拿到 K 倍落点像素（K=4 时上例 = 216 texel 宽）。
- 笔刷/迷彩/base 层保持图集分辨率不变（它们是游戏贴图本身的分辨率）。
- composite 在 K>1 时用 linear 采样把图集层升采样到 K× 网格（decal 层 1:1）；K=1 时
  仍用 point，保持字节精确。
- **导出**：`painter_readback` 把 K× composite 箱式下采样回图集尺寸（白赚超采样边缘）；
  未触碰过的 target 直接回读 base 原字节（`tp.dirty` 标志）——**字节保真承诺与 K 无关**，
  spike2 在默认 K=1 下继续锁死。
- 切换 K（面板"贴花层分辨率"1×/2×/4× 循环按钮，或 `--decal-res`）会重建三层、清空贴花
  笔迹与撤销历史（颜色/遮罩/迷彩笔迹存活），面板 note 明说代价；视口 paintSrv 每帧重挂，
  不会采样到已销毁的 SRV。
- VRAM 上限：边长 cap 4096（2048 图集 K=2 = 4096²；K=4 对 2048 图集自动降为 2×）。

## 判据

selftest：K=2 盖章前后 readback 差 2,387 texel（与 K=1 单章面积自洽），下采样路径走通；
K 切回 1 后导出链路不变；spike1–4 exit 0；`--selftest --screenshot` 附 K=2 取证帧
`out/selftest_decal_k2.png`。

# M6 增补六：笔刷不连贯（bug #18；用户报告"笔刷不连贯"）

## 真根因：`ts_max` 只有 u32 版本，插值步长被静默截成 0

`src/core/ts_core.h` 的 `ts_min/ts_max` 签名是 `(u32, u32)`。`painter_stroke_move` 里

```cpp
f32 step = ts_max(p->brush.radius * 0.33f, 1e-5f);   // 0.198 -> ts_max(0u, 0u) -> 0.0f
u32 n = (u32)(len / step) + 1;                        // len/0 = inf；(u32)inf 低 32 位 = 0
```

**每一次 move 恰好落 1 枚 stamp**（`n==1`），插值从未执行过——线是否连续完全取决于
帧间鼠标移动距离与半径之比，快速拖动必然断成虚线。探针实测（临时 WARN 日志）：
`len=1.7749 radius=0.600000 step=0.000000000 div=inf n=1`。编译器不报警（float->u32
隐式转换不在默认 -Wall 里），运行结果"看起来只是帧率低"——本项目定义的那种静默失败。
修复 = 模板化 `ts_min/ts_max`；全树 grep 确认只有本行与 app 子采样 `stepPx` 两处是
浮点调用（整数补码位模式处如 `ts_max(x0, 0)` 语义不变）。

## 帮凶：每 stamp 全量 ownership + 陈旧 scissor + 每 stamp Flush

- `draw_to` 把 `RSSetScissorRects` 设在 ownership draw **之后**：同一笔刷的第 2 枚起，
  ownership 只跑在上一枚残留 rect 里，新区域深度保持 clear 的 1.0，`LESS_EQUAL` 放行
  远端面——共享 UV 上笔迹越拖越脏（V-12D 那张 99.94% 双映射的 512² 图集首当其冲）。
- 每 stamp 清空重跑整个 target 的 ownership（全图集像素）+ `fill_scene` 全角点 CPU 扫描
  + `gfx_end` 的 `Flush()`——帧率被拖垮，鼠标采样更稀疏，与上一条互相放大。

修复 = `ensure_ownership` 按 (viewProj, 图层 kind) 缓存、每笔刷一趟全屏剪；`fill_scene`
的 dScale/dBias 按 viewProj 缓存；stamp 路径不再 Flush（`painter_stroke_move` 末尾统一
解绑 RTV，防 RT-as-SRV 绑定环）。缓存成立的前提：paint/decal pass 的 `LESS_EQUAL+write`
写回的是自己刚测试到的同一个深度值（同 VS 同顶点），深度图内容跨 stamp 不变。
`painter_set_decal_res` 重建 depth 时必须 `ownValid=false`。

## 采样策略：屏幕空间子采样 + 逐点重拾取

窗口层把帧间鼠标线段按 `0.33r × 像素/世界` 细分（≤48 段），每段重新 `cam_ray+pick`
再喂 `stroke_move`：uv/tri 来自真实命中（scissor rect 落在 stamp 真正光栅化的地方），
路径贴着可见轮廓走，不再穿棱边切弦。按下瞬间补打第一枚 stamp（旧行为短于 1 帧的点击
一笔都不落）。`stroke_move` 的插值上限 512 -> 2048（旧上限在小半径长跳时静默拉大间距）。

## 判据

selftest 新增两条回归锁（旧代码下均为红）：
- `continuity: jump 1.96 world needs >=9 stamps at 0.33r, got 10` +
  `stroke endpoints 2/2 painted`（密度锁直接钉死 step 截断类 bug；端点锁钉 scissor/归属
  摆放，中点故意不测——长跳的弦穿空气，其 UV 无意义）；
- `stamp cap: span 2.96 wants ~896 stamps at r=0.01, got 897`（钉死上限截断）。
另：spike1-4 全绿；`--paint-demo` 截图笔迹连续；`undo` 仍逐字节还原。

## 第二轮反馈：真正的主诉是"抬笔才显示"（同一 bug 的另一半）

用户复测："落笔没有任何效果，起笔时才有圆形出现，拖动是拖影而不是线条"。上面第一轮修的是
stamp 间距，但**视口采样的是 composite，而 composite 只在 `stroke_end` 刷新**——拖动期间
所有 stamp 都写进了 paint 层，屏幕却显示抬笔前的旧合成图：整段拖动零反馈，松手瞬间整笔
出现（快速拖动时看起来就是一坨"拖影"）。selftest 只断言层内容，测不出这种"层对了、
屏幕不动"——又是只有读截图/实机才能发现的一类。

修复 = `Painter::liveDirtyMask`（stamp 触及的 target 位图，`stroke_begin` 清零）+
`painter_stroke_live()`（按位图合成触及 target 并清掩码）；窗口循环在落笔分支每帧调用；
`stroke_end` 先补一次 live 合成再合成 active target。代价 = 每帧每个被触及 target 一次
4M 像素 pass（RTX 级 GPU 可忽略），换来笔迹跟手。

新增回归锁（旧行为必红）：`live preview: 1583 composite texel(s) changed BEFORE
stroke_end`——begin+move 后、end 前 readback composite 必须已变。

# M6 增补七：重画擦除旧画 + 笔画仍不连贯（bug #19）与 cbuffer 浮点数组陷阱（bug #20）

## bug #19：`blendNormal` 是纯覆盖，stamp 却在用它

第三轮反馈："重画可能直接擦除之前的画；笔刷还是不连贯"。查 `makeBlend(g, true)`：
`SrcBlend=ONE, DestBlend=ZERO`——**整 texel 替换，没有任何混合**。soft falloff 的 stamp
边缘（a≈0.2）落上去就是把该 texel 连同旧笔迹一起替换成 (color, 0.2)：

- 在画好的地方再画 → 新笔画的软边扫过旧笔画本体 → 旧画被"擦"淡/擦没；
- 同一笔内后一枚 stamp 的软前沿覆盖前一枚的本体 → 线条断成一串圆点 = "不连贯"。

贴花笔刷从来没问题，因为它一直用 `blendAlpha`（SRC_ALPHA/INV_SRC_ALPHA + alpha 通道
ONE/INV_SRC_ALPHA，标准 straight-alpha over）。修复 = stamp 改 `blendAlpha` 一行；
camo/composite 保持覆盖语义（整层重写是故意的）。

## bug #20：HLSL cbuffer `float[8]` 按 vec4 步长打包

图层功能的合成 pass 用 `float layerOp[8]` 传每层不透明度：CPU 侧全 1.0，GPU 侧
`layerOp[1]` 恒 0 → 第 2 层起折叠系数 0 = 静默消失。隔离实验（让 PS 把字段当颜色返回、
readback 单像素）证明：GPU 的 `layerOp[1]` 读字节 48，即 CPU 数组的 `[4]`——**数组元素
vec4 步长**。改 8 个标量 `lop0..lop7` 后全绿。教训进 AGENTS：cbuffer 逐元素参数写标量；
怀疑 GPU 侧常量就让 PS 把它画出来读像素，别猜。

## 功能：PS 式图层栈（每绘制目标）

- `TargetPaint::layer[8]` + `layerCount/activeLayer/layerOpacity/layerVisible`；颜色笔刷
  落进 active 层，遮罩/贴花仍是专用层（WT 里 albedo alpha 即迷彩遮罩，不是用户层）。
- 合成顺序 base → camo → decal → 图层 0..7（自下而上 straight-alpha over）→ mask 重建；
  隐藏层 opacity 归 0 不采样。导出读 composite，链路不变；未触碰目标仍字节保真。
- API：`painter_layer_add/delete/set_active/set_opacity/set_visible`；删除下移上层并
  **清空撤销历史**（快照按槽位记名，移位后会还原错层——与贴花分辨率切换同规则）。
- 撤销 `UndoEntry.kind` 扩为 `mode | layer<<8`。
- 面板（笔刷模式下方）：每层一行 [选择][显示/隐藏] + [新建][删除] + 活动层不透明度滑条；
  文案全走 `TS_STR_LIST`（SEC_LAYERS/LAYER_*），中文烘焙覆盖校验照旧通过。
- 回归锁：selftest `layers:` 一行五断言（红落 layer0 / 新层盖顶 / 隐藏露出下层 /
  删除复原 / 删层清历史），偏移命中点取样以免污染中心像素锁。

判据：selftest 0 failure（含 layers/live preview/continuity/stamp cap/字节还原/cjk/obj
parity）；spike1-4 exit 0；中文面板截图 `out/layers_ui.png` 行款正确。

# M6 增补八：贴花异常拉伸（bug #21）+ 贴花并入图层 + 悬空 SRV 崩溃（bug #22）

## bug #21：贴花投影厚度轴与 v 轴写反

第四轮反馈："贴花会被异常拉伸（仅视觉观察）"。`SH_DECAL` 里贴花局部坐标
`l = mul(world, decalInv)`：x/y 是章平面内轴、z 是法线（厚度）轴。旧代码
`if (abs(l.y) > slabDepth) discard; puv = (l.x/W + .5, .5 - l.z/H);`——**厚度测试用了面内
轴、v 纹理坐标读了法线轴**。平面命中处 `l.z≈0` 恒成立 → 整枚章采样贴图源**同一行**→ 圆章
变横条；曲面上 `l.z` 扫动 → v 被拉满 → 糊成大片。像素锁（中心白）与 texel 计数全绿，只有
眼睛/截图能发现——取证帧 `out/decal_round.png` 修复前是抹痕、修复后是圆斑笔道。
修复 = `abs(l.z) > slabDepth` 丢弃、`puv.v = 0.5 - l.y/decalH`。

## 贴花并入图层栈

"贴花也应该被图层所支持"：独立 `tp.decal` 层删除，**章 raster 进 active 用户层**；用户层
分辨率从 w×h 提升到 dw×h（= 原贴花层/合成分辨率），颜色笔刷同享 K 倍落点（K 旋钮语义改为
"图层分辨率"，切换清空图层与撤销——面板 note 同步改文案）。合成顺序简化为
base → camo → 图层 0..7 → mask；隐藏/不透明度/按层撤销对贴花自然生效。
mask 仍是 w×h 专用层（游戏数据 = albedo alpha，不吃超采样）。
ownership 缓存 kind 语义随之收敛：kind0 = w×h（mask），kind1 = dw×h（颜色+贴花）。

## bug #22：`--selftest --screenshot` 访问违例

K=2 取证帧崩溃（0xC0000005）：`painter_set_decal_res` 重建 composite 后 view 的
`paintSrv` 悬空（窗口循环每帧重挂掩盖了它；无头路径没人挂）。selftest 在两次
set_decal_res 后手动重挂修复。顺带给 `ts_log` 的 stdout 加逐行 fflush——崩溃时带缓冲的
stdout 会整段丢失，尸检只能靠 log 文件的日子结束了。

判据：selftest（含 `--screenshot` 取证路径）0 failure；spike1-4 exit 0；
`out/decal_round.png` 圆斑笔道；图层五断言与 live preview 保持绿。

# M6 增补九：机翼上贴花仍拉伸（bug #23）——三个叠加成因

第五轮反馈："机翼上这种地方贴花还是会被拉伸得比较糟糕"。俯视角取证帧里翼面章是**直边
平行四边形**，逐层隔离（PS 把 puv/alpha/mip0 角点当颜色写回图层再读像素）后确认三因叠加：

1. **自动 LOD 在 UV 空间光栅化下不可靠**：`shapeTex.Sample` 在翼面岛返回粗 mip，粗 mip 的
   alpha 在全方块 >0 → 圆章变实心方块（mip0 角点 alpha=0、中心=1 由探针证实）。改
   `SampleLevel(ss, puv, 0)`：别名是代价，K 超采样是清晰度旋钮。
2. **scissor 按平均密度取正方形**：各向异性岛上世界圆的 UV 足迹是椭圆，正方形剪把它裁成
   直边 quad（平行四边形即此）。`uv_rect_of` 改用命中三角的世界→UV 雅可比：两个正交面内
   轴映射进 UV 后按分量取半径和，矩形贴合椭圆外接盒。颜色笔刷同享此修复。
3. **曲面 wrap 拉伸**：平面投影在倾斜面按 1/cosθ 拉长。PS 用 `ddx/ddy(i.pos)` 面法线与章
   法线（SceneCB brushCenter.xyz 顺带传递）点积 <0.5 丢弃；**UV pass 的 Y 翻转反绕序使
   导数法线反号，必须 abs(dot)**（第一版没 abs，贴花整片消失，取证帧一眼看出）。

顺带两处基础设施修复：`tex_readback_rgba8` 的 staging 描述符继承源纹理的
`GENERATE_MIPS` misc 标志导致 mipped 纹理读回静默失败（清 MiscFlags）；selftest 离屏像素
锁的 pick 曾用 aspect=1.0，离中心处与真实渲染像素错位而采样到背景（改真实 aspect，贴花块
同时改为自适应扫描选点，任意相机下都落在模型上）。

判据：selftest 0 failure（贴花像素锁改锁翼面起笔点）；`--selftest --screenshot` 与俯视
取证帧 `out/wing_decal.png` 均为圆头笔道、无直边 quad；spike1-4 exit 0。

# M6 增补十：原图贴花仍拉伸（bug #24）——GenerateMips 的粗 mip alpha 恒 1

第六轮反馈："贴画不可以以真正的原图导入吗？放了参考图（1024² 不透明 PNG），拉伸没改善"。
导入链路本身没问题（盖贴花模式 → 导入贴花图片，重采样边长默认"原图"= native 分辨率），
坏在 **mip 链**：D3D `GenerateMips` 给这些 RGBA8 tip 纹理生成的粗 mip **alpha 恒 1**
（探针：mip0 角点 alpha=0、中心=1，而 `Sample` 自动 LOD 在翼面返回 alpha=1）。简单圆章
表现为实心方块（增补九的第 1 因当时用 SampleLevel(0) 绕开），而细节丰富的原图缩小盖章时
采到坏 mip = 拉伸糊乱——正是"原图拉伸没改善"。

修复 = `tex_create_rgba8_mipped_cpu`：CPU 侧 alpha 加权 box 滤波自建 mip 链
（rgb 按覆盖加权平均、alpha 独立平均，透明邻域不污染颜色），CreateTexture2D 一次性上传
全链，不用 RTV/GenerateMips；形状纹理与导入图片都走它，`SH_DECAL` 恢复自动 LOD
（正确 mip 下缩小盖章 = 干净 minify，别名消失）。顺带：`tex_readback_rgba8` 的 staging
描述符清 MiscFlags（源带 GENERATE_MIPS 时读回静默失败）。

复现验证：把用户的 ComfyUI_00019_.png 以 native 导入、翼面盖章、俯视取证
`out/decal_custom.png`——原图内容比例正确可读，无拉伸/ scrambling；随后探针代码移除。
不透明背景的原图会整矩形盖章（含背景色）——alpha 通道即章的遮罩，想要异形章需带透明底
的 PNG；这是设计语义，不是 bug。

判据：selftest 0 failure；spike1-4 exit 0；`out/decal_round.png` / `out/wing_decal.png` /
`out/decal_custom.png` 三帧形状正确。

# M6 增补十一：机翼贴花拉伸的终局——贴花章改 CPU 光栅化（bug #23 续）

第七轮反馈："机身上已经没问题了，拉伸主要在机翼上"。俯视图单章 A/B 取证：机身圆、机翼
**直边四边形**。逐层隔离（puv 场 / mip0 alpha / l 分量当颜色写回图层读像素）排除了 tip 纹理、
cbuffer、LOD、scissor 单点故障后，剩下唯一能同时解释"直边 + 跨 prim 变形"的机制：
**机翼由多个 prim（翼面/襟翼/副翼）拼成，各自 UV 映射不一致**；scissor 矩形只按命中三角的
密度/雅可比取，邻 prim 在同一世界圆内的 UV 足迹落在矩形外被裁掉 → 章被 prim 边界切裂重排
= 拉伸四边形。机身 prim 大而少，单章覆盖内映射一致，所以没事。

BVH 头文件里 `bvh_sphere_query` 的注释本来就写着"限制 paint pass 到这些三角"——正解是
**取球内所有三角的 UV 足迹并集**。但并集矩形在 GPU 路径里仍要面对自动 LOD / 归属权在异
映射区的一系列实测怪行为，于是终局方案：**贴花章整体改 CPU 光栅化**（`stamp_decal` 重写）：

1. `bvh_sphere_query` 取候选；**cap 溢出时回退扫目标三角范围 + 世界 bbox 排斥**（溢出当空
   会静默丢整枚章，实测 magenta 0 texel）；
2. 候选三角 UV bbox 并集 = 工作矩形；矩形 readback → CPU 合成 → `UpdateSubresource` 回传；
3. 逐 texel：点-in-UV三角 → 重心 → 世界坐标 → 相机深度取最近者（= 归属权 pass 同规则）→
   slab / 倾斜(|dot(fn,n)|<0.5 丢) / puv 边界 → 按 tip密度/层密度 比做 1..4× box 超采样 →
   straight-alpha over。

形状正确性从此与 GPU 采样链解耦。颜色/遮罩笔刷仍走 GPU（球测试本身是世界的，无此病）。

判据：selftest 0 failure（magenta 72,612 texel、K=2 下采样 12,073、贴花像素锁改锁翼面
起笔点）；spike1-4 exit 0；俯视取证帧 `out/wing_decal.png` 机翼笔道为圆头胶囊、直边 quad
消失。俯视图下唯一红锁是正交俯视共面 z-fight 的 pick/beauty 像素锁误报（支持配置=默认相机）。

# M6 增补十二：游戏范本首次实测——模板解析重复规则（bug #25）+ 规则→目标位置映射错误（bug #26）

用户把游戏内 "Create Camouflage Example" 生成的真实范本（`cn_object_122tm`：1 条
replace_tex 迷彩 + 5 条 set_tex）复制进仓库对照。这是 wt_template_load 分支第一次吃到
真模板，两个静默错误当场现形：

## bug #25：每份加载的模板都会在末尾多出一条重复的第一规则（6→7）

`ts_read_file` 精确 push len 字节（arena_push 只对齐起点、不补尾部），`text[len]=0`
写在 arena 记账之外的第 1 个字节上；而第一个块拷贝 `arena_push(&a, span+1, 1)`
（align=1）**恰好返回 base+len**，memcpy 直接吃掉终止符。文件文本与全部块拷贝在 arena
里连成一个长字符串：扫完最后一个真块后 p 落进第一个块的拷贝，把它再解析一遍。实测写出
的 .blk 是 7 条规则，第 7 条与第 1 条逐字相同（ussr_camo_green 被写两次，第二次的内容
覆盖第一次）。修复：读入后拷进 len+1 的新缓冲区，终止符归 arena 管。

## bug #26：loaded 模板的规则按位置盲配目标，每个文件内容错位

两层根因：① 122 的 GLB 42 张 image / 16 个 material 全部无名（JSON chunk 实证），
子串匹配无从命中；② 即使有名也命不中——`strstr(ru.from, name)` 方向反了，39 字符的
`object_122tm_body_c_ussr_camo_green.jpg` 永远塞不进 20 字符的 `object_122tm_body_c*`。
于是每条规则都掉进 `tp[i]` 位置回退：实测 object_122tm_body.tga 写成了 256² 大灯图集
（262KB，应为目标 0 的 2048² 车体），camo 文件被重复规则再覆盖一次——而 validator 全绿、
exit 0，游戏里车体直接贴错图。修复：

1. 新增 `wt_rule_matches`：from 模式去 `*` 取词干，与目标贴图基名（去目录）做
   大小写不敏感**前缀**匹配；空词干（`*`）拒绝匹配一切。子串双向都实测是错的：
   `ussr_camo_green*` 是每个 `..._c_ussr_camo_green` 名字的子串（camo 规则会偷走
   body 目标）。
2. **删除 loaded 模板的位置回退**——位置配对只属于 synthesized 模板（构造上规则 i =
   目标 i）。未匹配规则：跳过 + WARN（提示换 OBJ）+ 从输出 .blk 移除（.blk 引用不存在
   的文件会让 validator 正确报红）；全部未匹配 → rc=1、不写任何文件、lastExportOk=0。
3. `wt_validate` 增加 skippedRules 参数，跳过的规则数以 WARN 进报告——5 文件/6 规则
   的导出是部分皮肤，不能报 "no problems found"。

OBJ（mtlName = map_Kd 文件名）+ 真实范本实测：5 条 set_tex 全部正确映射（body 2048²、
gun/rocket_mount 1024×512→拉方 1024²、turret 1024²、mg_dshkm_mount 512²），camo 规则
跳过且从 .blk 移除，exit 0。GLB + 范本：诚实拒绝（rc=1、目录 0 文件、逐条 WARN）。
顺带发现：**游戏范本自带非正方 TGA**（gun/rocket_mount 2048×1024）——模板生成器按原生
分辨率出图，正方并非游戏硬约束；我们按 wiki 拉方是更保守的选择，不改。

判据：selftest 0 failure，新增四锁全绿——`template parse`（fixture 复刻真范本形状：
CRLF/空行/无尾换行，断言 3 条不重复）、`template match`（9 例决策表，含 camo 偷 body
的反例）、`template on nameless model`（rc=1、0 文件、lastExportOk=0）、
`template export (obj)`（6/6 文件尺寸逐一对上自己的目标、camo 跳过、blk 规则数正确）；
spike1-4 exit 0。

# M6 增补十三：无名 GLB 配游戏模板的配对密钥——结构签名内容匹配（bug #27）+ 载具类别选择器

第八轮反馈："导入游戏中无法使用，似乎是命名的问题……在范本中会标注出 object_122tm_gun
的 _gun 这些，导出的成果却没对应上"，并猜想"飞机、坦克为两种规范，让用户选一种对应着就好"。

先证伪猜想：.blk 机制在所有载具类别完全相同；逐载具不同的是**内部纹理名**（from: 模式），
唯一来源是游戏为该载具生成的模板文件夹；与类别真正相关的只有两条**校验**规则（飞机 alpha
必须近白、高阶飞机允许 8192）。validator 本有 isAircraft 开关而 run_export 硬编码 false——
现改为面板复选框 + `--aircraft`。

真断链：GLB 42 image / 16 material 全无名，from: 无从匹配。先试 RGB 内容匹配，实测否证：
**范本自带的纹理不是带迷彩的 diffuse**（"Create Camouflage Example"  dump 的是另一种迷彩配色
的 base diffuse）——游戏原始 jpg 与我们图集 id 距离 0.05（我方干净），而范本 tga 与游戏 jpg
在**四个朝向**下都 ~64.9（排除翻转），降采样预览图实证"同一 UV 岛布局、不同配色"。

于是配对键改为**配色不变的结构签名**：64×64 box 亮度 → 梯度幅值 → 按均值归一。实测矩阵
（真范本 × 14 目标）：五个身份对 0.257..0.560 且全部显著最优（runner-up 0.753..1.077，
margin 0.235..0.621）；错对下界 ≥0.704；camo 瓦片（近平坦）margin 过小被拒。阈值
MAX=0.60 / MARGIN=0.15 由此取。另：宽高比交叉相乘精确门控；平坦纹理（均值梯度 <0.75）
直接拒绝（没有可匹配的布局）；**有名目标不走此路径（名字永远权威）**；歧义跳过 + WARN，
绝不猜。

顺带三修：vendored stb 原为 STBI_ONLY_JPEG/PNG，而游戏模板纹理是 TGA → ts_stb.cpp 补
STBI_ONLY_TGA（模型导入仍只喂 jpg/png，行为不变）；probe 读文件走 ts_fopen（W 系），中文
范本路径不再踩 ACP 陷阱；64MB 上限恰好切掉 4096² 32bpp TGA（67108882 字节），放宽到 512MB。

真范本 + GLB 端到端：5 条规则正确配对（body→t0 2048²、gun→t4、rocket→t5、turret→t2、
mg→t9，与 OBJ ground truth 逐一相同），camo 规则诚实跳过，exit 0。

判据：selftest 0 failure，新锁 `template export (content)`（fixture = 目标基贴图反色 +
2× 重采样，复刻真范本"同布局不同配色"关系：4/4 配对 dist 0.000；噪声纹理与平坦纹理均拒）
与 `aircraft rules`；spike1-4 exit 0；真范本 + GLB 导出与 OBJ ground truth 映射一致。
