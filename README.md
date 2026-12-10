# ThunderSkin

**直接在 3D 模型上绘制 War Thunder 载具涂装** —— 原生 Windows 工具（Direct3D11 + Win32 + nuklear），
单个静态 exe，导出游戏可直接读取的 `UserSkins` 文件夹。

- 中文界面（含 IME 中文输入），可一键切换 English
- 无需安装，无需 Python / .NET / 运行时依赖（约 1.3 MB，静态链接）
- 未改动的皮肤导出后与输入**逐字节相同**（有回归测试锁死）

[English README](README.en.md)

![ThunderSkin 中文界面](docs/img/screenshot-ui-zh.png)

## 功能

| 能力 | 说明 |
|---|---|
| 模型上直接绘制 | 左键拖动即画。UV 空间 GPU 光栅化 + 所有权 pass，共享 UV 上落笔结果确定、与笔画顺序无关 |
| 三种笔刷 | **绘制颜色**（RGB）/ **绘制遮罩**（迷彩覆盖 alpha）/ **盖贴花**（笔尖 = 8 个内置形状或导入的自定义图片） |
| 迷彩 | 世界空间噪声色块，可调缩放 / 羽化 / 随机种子 / 2–4 组颜色 |
| 图层 | 每个绘制目标最多 8 个颜色图层（新建 / 删除 / 显示 / 隐藏 / 不透明度）；贴花盖进当前图层，同样受图层控制 |
| 贴花清晰度 | 图层分辨率 1×/2×/4× 超采样；自定义图片按原图或 256–4096 重采样导入 |
| 撤销 | `Ctrl+Z`，整层快照**逐字节还原** |
| 模型格式 | `.glb` / `.gltf` / `.obj`（+`.mtl`+贴图目录）。`.stl` 明确拒绝——无 UV 无材质，永远产生不了绘制目标 |
| 导出 | DDS（DXT5+mip，推荐）/ DDS32（无损）/ TGA，外加 `<载具内部名>.blk` 配置 |
| 官方规则校验 | 导出后自动检查：`.blk` 唯一、贴图尺寸合法、文件名合法、`param:t="camo_skin_tex"` 位置、法线图走 `replace_tex` 等 |
| 无头模式 | `--selftest` / `--headless --screenshot`，可无人值守验证与脚本化导出 |

![自定义图片贴花（俯视取证帧）](docs/img/screenshot-decal.png)

## 快速开始

要求：Windows + 支持 D3D11 的显卡（NVIDIA / AMD / Intel 均可，工具会自动选择显存最大的适配器，
避开"默认选核显"陷阱）。

**方式一（最简单）**：双击 `run.bat`——若 `build\thunderskin.exe` 不存在会自动先构建再启动。

**方式二（命令行构建）**：需要 Git for Windows（自带 g++）。在 PowerShell 里裸 `bash` 会命中坏掉的
WSL 存根，必须用 Git Bash 绝对路径：

```powershell
& 'C:\Program Files\Git\bin\bash.exe' build.sh app
build\thunderskin.exe
```

**窗口内操作**：

- 左键拖动 = 绘制；右键拖动 = 环绕旋转；**中键拖动 = 平移视角**（没有中键就用 `Shift+右键`）；
  滚轮 = 缩放；`F` = 重置视角；`Ctrl+Z` = 撤销；`ESC` = 退出
- 平移按屏幕像素 **1:1 跟随光标**（在取景平面上），且被限制在可视范围内：模型能被推到画面边缘，
  但不会被推出画面；缩放越近可平移范围越小（这是"贴脸画细节"的正确行为）
- 侧栏面板可拖动；光标在面板上时滚轮滚动面板、不会转模型，拖滑条不会误画到模型
- 文本框支持中文输入法（IME 候选窗跟随光标定位）
- 面板按钮：载入模型、重置视角、切换语言、笔刷参数、图层管理、迷彩、导出并校验

## 导出：让皮肤在游戏里生效

产物是 `<游戏目录>/UserSkins/<文件夹>/` 里的散装文件：`.dds`/`.tga` 贴图 +
**恰好一个** `<vehicle_internal_name>.blk`（规格权威来源：
<https://wiki.warthunder.com/cdk/creation_camo>）：

```
name:t="user"
replace_tex { from:t="us_camo_olive*"      to:t="us_camo_modern_green.tga" }
set_tex     { from:t="m1a1_abrams_body_c*" to:t="m1a1_abrams_body.tga" param:t="camo_skin_tex" }
```

必须知道的几条硬规则（违反的后果不是报错，而是游戏读不到甚至崩溃）：

- `param:t="camo_skin_tex"` **只能**出现在 `set_tex` 里；法线贴图（`_n`）必须走 `replace_tex`。
- 贴图必须正方形，边长 ∈ {128, 256, 512, 1024, 2048, 4096}；文件名只用小写 ASCII / 数字 / 下划线。
  中文材质名会被自动折叠成合法名，**每一次改名都会在面板上逐行报告**。
- albedo 贴图的 **alpha 通道就是迷彩遮罩**（白 = 盖住游戏可缩放迷彩，黑 = 透出），所以工具把
  颜色层和遮罩层分开绘制。
- `from:` 匹配的是**游戏内部纹理名**，唯一可靠来源是游戏内生成的模板：
  游戏里 自定义涂装 → **Create Camouflage Example**，然后把生成的 `template_*` 文件夹
  用面板"载入模板 .blk"或 `--template` 指给工具。**没有模板时工具靠猜**，校验器和面板都会
  把结果标为未验证——不要把猜出来的模板当成可用皮肤交付。

命令行导出示例：

```bash
./build/thunderskin.exe --headless --export out/skin --fmt dds \
    --vehicle us_p-39 --template "D:/WarThunder/launcher/.../UserSkins/template_us_p_39"
```

## 命令行参数

```
usage: thunderskin.exe [options]
  --load <file>           模型文件 .glb/.gltf/.obj（默认 samples/122_三_机.glb）
  --headless              不开窗口
  --frames <n>            无头模式渲染帧数（默认 1）
  --screenshot <f.png>    把最后一帧写成 PNG
  --export <dir>          写出皮肤文件夹（贴图 + .blk）并校验
  --fmt <dds|dds32|tga>   导出贴图格式（默认 dds = DXT5）
  --vehicle <id>          载具内部名（.blk 文件名）
  --template <dir>        游戏生成的 UserSkins 模板文件夹（强烈建议）
  --lang <zh|en>          界面语言（默认跟随系统）
  --no-cjk-font           跳过中文字体烘焙（省 ~160ms 和 8MB 图集）
  --selftest              脚本化回归测试（绘制/撤销/迷彩/贴花/导出/中文字体），exit 0 = 通过
  --paint-demo            自动在模型上画一笔再截图（视觉取证）
  --log-input             打印每次滚轮路由决策与文本框收到的字符
  --width/--height <px>   窗口尺寸
  --adapter <n>           DXGI 适配器序号（默认选显存最大者）
  --ui-scroll <px>        强制面板滚动位置（截面板下半段用）
  --brush-mode <0|1|2>    初始笔刷模式：颜色 / 遮罩 / 贴花
  --decal-res <1|2|4>     图层分辨率超采样倍数
  --dist/--yaw/--pitch    相机初始位姿；--pan-x/--pan-y 初始平移（屏幕像素）；
                          --proj-scale 诊断矩阵送达；--no-vsync；--no-ui
```

完整列表：`build\thunderskin.exe --help`。

## 验证与测试

改动后跑这三样（全部通过才算好）：

```bash
bash build.sh                 # 编 app + 4 个 spike
./build/thunderskin.exe --selftest          # exit 0 = 通过
./build/spike1.exe && ./build/spike2.exe && ./build/spike3.exe && ./build/spike4.exe
```

- 四个 spike 是 GPU 管线的单元测试：spike1 = UV 空间光栅化一致性，spike2 = 字节保真，
  spike3 = BCn/DDS/TGA 编码，spike4 = UV 归属权确定性。
- `--headless --screenshot out.png` 出图取证；中文排版用
  `--headless --lang zh --ui-scroll 800 --screenshot out.png` 拍面板下半段。
- `probe_winding` / `probe_cull` 是 opt-in 诊断（绕序审计 / 剔除约定实证）。
- 所有日志同时写入工作目录下的 `thunderskin.log`——"UI 里点了没反应"先看这个文件。

## 项目结构

```
src/app/      应用入口、窗口循环、命令行解析、中英双语文案表（ts_locale）
src/core/     arena 分配器、行主序 M4 等基础件
src/gfx/      D3D11 设备/适配器选择、视口渲染、自写 nuklear→D3D11 后端
src/model/    GLB/GLTF/OBJ 导入（按 baseColorTexture 归并绘制目标）
src/paint/    BVH 拾取、笔刷/图层/迷彩/贴花、所有权 pass、撤销
src/tex/      BC1/BC3 编解码、DDS/TGA/PNG 写出
src/wt/       UserSkins .blk 解析/生成、官方规则校验器
tests/        spike1–4、probe_winding、probe_cull
vendor/       第三方单头文件库（版本以 SHA-256 钉版，见 VENDOR.md）
samples/      示例模型 122_三_机（glb/obj/mtl/zip + 贴图；stl 是"拒绝加载"回归用例的占位文件）
docs/         M0-results.md：全部实测记录（环境结论、每个 bug 的判据与修法）
build/        产物（*.exe 及测试输出，可随时删除重建）
out/          测试/取证截图与自检导出目录（可随时删除）
```

## 技术要点（为什么是这个样子）

- **D3D11 而非 OpenGL**：开发机实测无硬件 OpenGL（任何 GL 上下文都是软件后备），
  绝不引入 raylib/glfw/SDL-GL。着色器经 `d3dcompiler_47.dll` 运行时编译，无着色器工具链。
- **绘制目标是"按贴图分组"而不是"按网格部件分组"**：122_三_机 的 91 个 primitive / 256 个 node
  收敛成 14 个绘制目标（一张纹理 = 一张图集 = 一套图层）。
- **共享 UV 是图集的硬限制，不是 bug**：122 模型的火箭弹架与履带图集（target 12/13）里
  100% 的 texel 被 2 个以上部件双重映射，机身 2048² 图集也有 22%。所有权 pass 只决定"谁赢得"
  一个 texel，无法让采样同一 texel 的两个表面显示不同颜色——面板会如实说明这一点。
- **逐字节精确的管线**：绘制目标用 `R8G8B8A8_UNORM`（`_SRGB` 实测引入最高 73 个色阶的静默色差）；
  行约定 v=0 = 第 0 行，导出不再翻转；未触碰的贴图直接回读原字节。
- **贴花章走 CPU 光栅化**：GPU 路径的自动 LOD / scissor / 归属权在多 prim 异 UV 映射区
  （机翼）实测失守过，CPU 路径逐 texel 确定性光栅，慢一点但形状正确性完全可控。
- **文本与路径 UTF-8，Win32 边界 UTF-16**：中文路径 / 中文文件名 / 中文界面全链路实测可用。
- 更完整的实测记录见 [`docs/M0-results.md`](docs/M0-results.md)；
  给贡献者的"静默失败"约束清单见 [`AGENTS.md`](AGENTS.md)。

## 已知限制

- 没有 redo；撤销是整层快照（2048² × 8 层深 ≈ 134 MB 上限），不是矩形快照。
- 图层栈固定 8 层上限、固定合成顺序（base → 迷彩 → 图层 → 遮罩），没有任意混合模式。
- 贴花没有拖拽调位/旋转 gizmo——尺寸/不透明度跟随笔刷滑条。
- DDS 编码单线程，4096² 会是秒级。
- 不传 `--template` / 不载入游戏模板时，`.blk` 的 `from:` 模式是合成的（未验证）。
- PNG 仅作预览格式——官方文档未把 PNG 列为游戏可接受格式，永远不会写进 `.blk`。

## 第三方依赖

全部为 vendored 单头文件库（钉 SHA-256，详见 [`vendor/VENDOR.md`](vendor/VENDOR.md)）：
nuklear（public domain）、cgltf（MIT）、stb_image / stb_image_write（MIT/public domain）、
rgbcx（MIT 或 Boost 双许可）。树内**禁止** GPL/AGPL 代码；不捆绑任何游戏资产（Gaijin ToS）。
