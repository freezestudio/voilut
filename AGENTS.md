# AGENTS.md —— voilut 仓库的代理约定

> 记录对自动化代理（agent）的长期约定，防止跨会话遗忘。
> 人类可读，但主要服务于在本仓库工作的 AI 代理。

## 项目概述

- 项目名：`voilut`（DICOM 的 *VOI LUT* 就是窗宽窗位这条映射，故名）
- 应用名：`Windower`，可执行文件 `windower`
- 语言 / 标准：C++26（GCC，`-std=c++26`；MSVC 走 C++23 档映射 `/std:c++latest`）
- 图形：Dawn（WebGPU 原生实现）+ GLFW；着色器 WGSL（`shaders/`）
- 构建：CMake + Ninja
  - 配置：`cmake -B build -G Ninja`
  - 编译：`cmake --build build`
  - 运行：`./build/windower <图像或目录>`
- 注释：中文，Doxygen（`///`、`@brief` / `@param` / `@return` / `@note`）
- API 文档：`doxygen Doxyfile` 或 `cmake --build build --target docs`
  → `build/doxygen/html/index.html`

## 核心定位（重要）

- 本项目的**核心功能只有一项：16 位影像的窗宽窗位显示映射**。
  新增功能时应先判断：它是否服务于定窗、调窗或理解窗参数的映射行为？
  若无关且实现成本较高（标注、序列管理、测量工具、导出管线），不应纳入核心路径。
- 允许的周边能力：解码、视口缩放平移、方向变换、探针读数、直方图。
  这些都是为了让调窗更可靠，属于同一目标。

## 目录约定

- `core/`：与影像无关的基础设施（WebGPU 环境、协程、WGSL 读取、窗口常量）。
  目标 `voilut_core`。这里**不放**任何窗宽窗位业务逻辑。
- `imaging/`：核心库（解码 → 统计 → 定窗 → GPU 渲染）。目标 `voilut`。
  - `image_model.*`：纯计算（统计、直方图、自动窗、ROI 窗、预设窗、拖动调窗），
    必须可在无 GPU 环境下单独测试。
  - `image_renderer.*`：Dawn 管线；`WindowParams` 必须与 `shaders/image.wgsl`
    的 `WindowParams` 逐字段一致（128 字节，补齐 padding；含细节区域字段）。
  - `decode/`：格式分派 + TIFF（libtiff）+ DICOM（GDCM）。
- `apps/`：可执行入口。UI 只调库，不重复实现映射逻辑。已按职责拆分：
  `app_state.h`（共享状态）、`app_ops.cxx`（窗值/视口/ROI/帧）、
  `image_io.cxx`（播放列表与异步解码）、`input.cxx`（GLFW 回调）、
  `ui.cxx`（菜单/面板/直方图/叠层）、`detail_cache.h`（细节 LRU 策略）、
  `windower.cxx`（入口与主循环）。
  新增交互时优先放进对应文件，不要重新堆回 `windower.cxx`。
- `shaders/`：WGSL。**映射公式改动必须同时改 CPU 侧**（`display_ratio`），
  并保持注释里互相引用的说法一致。
- `third_party/`：不入库（见 `.gitignore`）。Dawn / GDCM 由 `scripts/*.sh` 获取。

## 命名与 API 约定

- 命名空间统一 `voilut`（不再有 `app::viewer` 前缀）。
- 窗宽窗位的术语固定为：`level`（窗位）、`width`（窗宽）、
  `WindowSetting{level, width}`；着色器里是 `WindowParams{level, width, …}`。
- 纯计算函数保持 `[[nodiscard]]` + `noexcept`（尽量全部添加），
  错误用 `std::expected<T, std::string>`，不抛异常。
- 跨平台差异必须保留现有处理，请勿移除：
  - `= delete("原因")` → 用 `APP_DELETE_REASON`（`core/include/coroutine.h`）
  - `path::display_string()` → 用 `voilut::path_display()`
  - 目录选择：Windows 走 COM `IFileOpenDialog`，Linux 走 `zenity`
  - Windows 需要 `d3dcompiler_47.dll`（CMake 已自动拷贝）

## 验证要求

- 代码改动后必须 `cmake --build build` 通过，无新增警告。
- 涉及窗宽窗位数值语义时，至少验证：自动窗、ROI 窗、拖动调窗、预设窗
  四条路径都能改变显示，且 VOI 两种公式的边界值正确。前四项与 VOI 已有 CTest 覆盖，
  先跑 `ctest --test-dir build --output-on-failure`（窗口模型 / TIFF / DICOM /
  区域源 / 细节缓存 / 多帧预览共 20 个测试）；
  涉及渲染时再用真实 TIFF/DICOM 图像跑一次 `./build/windower <图像>`。
- 无依赖环境（CI）用 `cmake -B build -DVOILUT_MODEL_ONLY=ON`，构建
  `voilut_model` + 4 个无依赖测试（window_model / texture_prepare / detail_cache / detail_integration），
  秒级完成。
- 纯计算逻辑一律放进 `voilut_model`（`imaging/src/image_model.cxx`），
  不要依赖 Dawn / 窗口系统，以便无 GPU 环境下测试。
- 高 DPI（4K/200%）下 UI 尺寸按系统 content scale 缩放：窗口创建后调用
  `window_ui_scale()` 放大窗口，ImGui 样式用 `ScaleAllSizes()` + `FontScaleDpi`，
  所有 96 DPI 设计尺寸（面板宽、边距、固定列宽、直方图高度、线宽等）必须经
  `ui_px()` 换算。新加布局常量时不要直接写物理像素，否则高 DPI 下只有一半大小。
  Surface 初始配置必须用 `glfwGetFramebufferSize()`，不能用 `kWidth` / `kHeight`。
- 头文件注释改动后跑 `doxygen Doxyfile`，确认无 `WARN_IF_DOC_ERROR` 报警。
- 依赖不全时一律使用 `bash scripts/install_deps.sh`（或单独运行其中某个脚本）：
  它会安装 jinja2/markupsafe，并在网络较慢时逐个重新获取被中断的子依赖。
- 已知工具链问题（脚本已应用补丁，请勿删除）：
  - GCC 17 对 `uint64_t{X}` 形式的 constexpr 花括号初始化会 ICE，abseil 里那处
    必须保持 `static_cast<uint64_t>(X)` 写法。
  - Dawn 的 `tint/utils/rtti/traits.h` 必须补 `#include <sstream>`。
  - Apple Clang 21 / libc++ 下，`std::vector<std::expected<...>>` 的范围 for
    以及 `std::vector<std::future<std::expected<...>>>` 的扩容会触发 expected
    隐藏友元的约束自递归。`app_ops.cxx` 的细节读取因此使用下标遍历 +
    `std::future<void>` 直接写结果，不要改回范围 for / `future<expected>`。
- Windows / MSVC 的已知约束（已处理，修改时不要回退）：
  - 源码是 UTF-8 无 BOM，项目目标必须带 `/utf-8`（`CMakeLists.txt` 已加）；
    否则中文区域按 GBK 解析，会把中文注释当成语法错误。
  - `scripts/*.ps1` 保存为 UTF-8 with BOM：Windows PowerShell 5.1 会把无 BOM
    的 UTF-8 按 ANSI 解析，导致脚本解析失败。`.gitattributes` 已放行 BOM。
  - `std::setvbuf(stdout, nullptr, _IOLBF, 0)` 在 MSVC 上会触发 invalid parameter
    并直接终止进程，`size` 必须 > 0。
  - 中文路径：libtiff 的 `TIFFOpen` 按 ANSI 解释路径，Windows 下必须用
    `TIFFOpenW`（`tiff_decode.cxx` 已处理）；GDCM 当前可直接接受 UTF-8。
- 按需渲染与 ImGui 的两个已知问题（已修复，修改代码时不要回退）：
  - 面板尺寸不要使用自动适应（高度为 0）：首帧之后程序阻塞在 `glfwWaitEvents`，
    没有事件就不会重绘，窗口会停在只有标题栏、高度异常的状态。请使用固定尺寸。
  - 主循环前 3 帧使用 `glfwPollEvents` 预热，让字体图集与布局稳定。
- `std::println` 在 stdout 重定向时是全缓冲：`main` 中已设置行缓冲，
  否则日志文件里看不到「已加载 …」。

## 窗宽窗位映射与显示

- 位深一律取文件属性：TIFF `BitsPerSample`、DICOM `BitsStored`（`ImageMeta` /
  `RegionInfo.bits_per_sample`）；DICOM 的 `BitsAllocated` 只用于
  `RegionInfo.bits_allocated` 与字节宽计算。窗宽上限用 `max_stored_value()`（2^bits-1），
  自动窗 / ROI 窗最小宽用 `min_auto_width()`；8 位无符号像素走 `R8Uint` 纹理
  （`fits_uint8_storage()`），有符号偏移像素仍用 `R16Uint`。
- `WindowParams`（128 字节）与 `shaders/image.wgsl` 逐字段一致；前 8 个 float 之后是
  4 个细节矩形、4 个层号、原图尺寸；`mode` 字段区分
  简化公式（默认）与 DICOM 精确公式（C.11.2.1.2.1）。改公式必须同时改
  `display_ratio` 与 WGSL，并在 `tests/window_model_test.cxx` 覆盖两种模式。
- 大图：`Context` 向 adapter 请求 `min(adapter.maxTextureDimension2D, 16384)`，
  并把 `maxBufferSize` 提到 adapter 上限（Dawn 首次写入会为整层创建 staging buffer，
  默认 256 MiB 只够约 11585² 的 16 位图像）；
  `ImageRenderer::upload` 返回 `expected`，先构建新纹理/绑定组，成功后才替换成员，
  失败时保留旧图像。超过纹理上限时 `upload` 内部按整数倍盒式滤波降采样成预览纹理
  （`preview_scale()` 供 UI 提示），不要改回“直接报错”或静默空白；
  内存不足仍必须走错误弹窗。
  真正的分块/虚拟切片（>16k 仍能 1:1 查看细节）尚未实现。
- mipmap 由 CPU 盒式滤波生成（`r16uint` 不能由采样器生成），着色器按 UV 导数选 LOD；
  缩图质量依赖这条链，不要回退成只读 level 0。
- TIFF：tiled、多页（逐页解码并校验尺寸）、大端字节交换、`PHOTOMETRIC_MINISWHITE`；
  多页 / 多帧受 `kMaxDecodeBytes` 限制（超出时只加载前 N 帧并告警）。
  多帧 DICOM 必须按 `GetBufferLength()` 全量分配（再逐帧转换），
  按单帧分配会堆溢出。
- 帧导航：`DecodedImage::frame_pixels(index)` / `frame_floats(index)` 是唯一取帧入口；
  切换帧只重传纹理并重算该帧统计/直方图，窗值保持不变（z-stack 对比）。
  不要把 `image->pixels` / `float_pixels` 当单帧传给 `compute_histogram` /
  `window_for_roi` / `pixel_at`。
- 虚拟切片的帧预览：`RegionSource::preview_frame(max, frame)` 只把请求的一帧放进
  `DecodedImage`，`DecodedImage::stored_frame` 记录该帧号；`frame_pixels(index)`
  会自动按 `stored_frame` 偏移。`set_frame` 在 `region_source != nullptr` 时走
  后台 `frame_future`（`poll_frame` 应用），不要假设预览 `pixels` 含全部帧。
  帧预览使用 `state->region_source` + `AppState::region_mutex` 串行；细节批量读取
  为每块 `open_region_source` 独立打开，不共享同一 `RegionSource`。
- 全量解码多帧：`set_frame` 会复制目标帧到后台 `direct_frame_future`，由
  `poll_direct_frame` 应用；不替换 `DecodedImage`（保留其余帧），不要退回主线程
  重新生成 mipmap。
- 浮点 TIFF：`pixel_type = Float32`、数据在 `float_pixels`、`meta.is_float = true`。
  渲染用 `R32Uint` 纹理存 float 位模式，`WindowParams.value_type = 1`，WGSL 用
  `bitcast<f32>` 读取；mipmap 必须在 float 域平均后再按位上传。
- 纹理预处理（降采样 / 8 位收窄 / mipmap）在 `imaging/src/texture_prepare.cxx`
  （`voilut_model` 内，可无 GPU 测试）。首帧与帧预览在后台线程生成
  `PreparedTexture`，渲染器只调用 `upload_prepared` 逐层写入；不要在
  `ImageRenderer::upload` 路径里重新实现 CPU mipmap（会退回主线程卡顿）。
- 解码在后台线程：`start_load` 启动 `std::async`，主循环每帧 `poll_load` 取结果，
  只有主线程做 GPU 上传。不要在主线程直接调用 `decode_image`（启动首图也已异步）。
  加载期间翻页会排队（`pending_index`），完成后自动加载。
- 模态值：内部像素仍是存储域（有符号 +32768，uint16 纹理）；UI 的窗位/窗宽、探针、
  ROI 记录必须经 `ValueScale::to_modality` / `to_storage` / `width_to_*` 换算。
  `display_ratio` 与着色器继续使用存储域，不要混用。CT 的 RescaleType 会显示为 HU。
- 细节纹理：group 2 是 **4 层 4096² 纹理数组**（整数 R16Uint 约 128 MB，
  浮点 R32Uint 约 256 MB），
  `update_detail` 在视口停止变化 120 ms 后按 `plan_detail_tiles` 批量并行
  `read_region`（默认最多 4 块；浮点图像 2 块、HighBit 左对齐 1 块以限制内存峰值），
  完成后选空层或 LRU 写入；`set_detail_entries` 把有效矩形/层号写进 uniform，
  shader 按 `source_size` 判断并采样。
  按需渲染下 detail_dirty 时主循环必须用 `glfwWaitEventsTimeout`（否则阻塞在
  WaitEvents，防抖到期后不再触发）。
  缓存策略在 `apps/detail_cache.h`（不依赖 GPU），由 `detail_cache_test` 覆盖
  选层/覆盖判断/按帧收集/LRU/批量瓦片；`detail_integration_test` 用计数版
  `RegionSource` 验证缓存命中时不再调用 `read_region`。改策略时先补测试再接
  `update_detail`。
- 大视口（可见区域 > 4096²）由 `plan_detail_tiles` 按原图 4096² 网格分批，
  一批最多 4 块，可覆盖 8K 视口的 2×2；不要退回“只请求中心一块”。
  每块在独立线程中用新打开的 `RegionSource` 读取（不共享状态），上传成功后把
  像素移入 `AppState::detail_pixels_u16/f32`，探针优先用 `detail_pixel_index`
  读 1:1 值；清图/换帧时同步清理这些 CPU 副本。
- 着色器 `sample_detail` 必须按 `rect.zw`（实际上传区域）换算纹素坐标，
  不能用 `textureDimensions(detail, 0)` 的 4096² 层尺寸。
- 大图预览路径：`DecodedImage.meta.width/height` 是**原图逻辑尺寸**，
  `preview_width/height` 是纹理尺寸（0 表示两者相同）；像素索引用
  `texture_width()/texture_height()`，不要用 `meta.width` 索引 `pixels`。
  `ImageRenderer::upload(..., data_size)` 接受预览数据尺寸；`preview_scale()` 供 UI 提示。
  当前超大 TIFF / DICOM 由 `image_io::load_for_viewer` 走 `RegionSource::preview`，
  放大后由 `update_detail` 按需加载 1:1 细节（预取 25% 边距）。
  DICOM 区域读取用 `gdcm::ImageRegionReader`（元数据 `ReadInformation`，不加载 PixelData）；
  预览：小图全量解码，大图按 4096×512 块流式读取并降采样（不再受 `kMaxDecodeBytes` 限制）。
  预览的自动窗统计：TIFF 流式路径累加全图抽样直方图；DICOM 沿用全量首帧统计，
  不要退化为只用预览像素统计（会受降采样影响）。
- 区域读取（虚拟切片 Phase 0）：`imaging/include/region_source.h` +
  `imaging/src/decode/tiff_region_source.cxx`。libtiff 的 `TIFFReadScanline/TIFFReadTile`
  **已经返回本机字节序**，不要再手动 `TIFFIsByteSwapped` 交换（会双重交换）；
  写大端 fixture 时必须拷贝行再 `TIFFWriteScanline`，因为它会原地交换输入缓冲区。
- DICOM 语义：多组 `WindowCenter/WindowWidth` 存入 `DecodedImage::window_presets`
  （第一个作为默认窗）；`PixelPaddingValue` / `PixelPaddingRangeLimit` 换算到存储域后
  存入 `padding`，统计 / 直方图 / ROI 必须传 `ValueExclusion`，新增统计路径也不例外。
  浮点窗宽下限按值域比例计算：`auto_window` / `preset_window` / `drag_window` /
  `apply_window` / 键盘步进都已分支，新加窗操作时要同步处理。
- HighBit 左对齐：`HighBit > BitsStored-1` 时 GDCM 会按 BitsStored 掩码而丢失高位，
  全量解码必须改用原始 PixelData 右移还原；区域读取 / 流式预览回退全量解码，
  压缩且左对齐的 DICOM 明确报错。显式 VR 大端与左对齐组合有 CTest fixture。

## 发行构建（单文件）

- 单文件产物：`-DVOILUT_PORTABLE=ON -DVOILUT_EMBED_SHADERS=ON -DCMAKE_BUILD_TYPE=Release`，
  产物目录只有一个 `windower`（Linux strip 后约 19 MB）。
- shader 嵌入由 CMake 生成 `build/generated/embedded_shaders.h`（不用 `#embed`：
  MSVC 支持度不确定；GCC 17 已支持 `#embed`，二者等价）。新增着色器时要在
  `VOILUT_EMBEDDED_SHADERS`（文件名=数组名）里登记。开发时用环境变量
  `VOILUT_SHADERS_DIR` 覆盖，改 WGSL 免重编译。
- **glibc 不能静态化**（实测：Dawn / GLFW 用 `dlopen` 加载 libvulkan / libX11 /
  libwayland，全静态 `-static` 启动即崩溃）；`libm` / `libpthread` 也必须保持
  动态（`libm.a` 引用 glibc 内部符号 `_dl_x86_cpu_features`）。静态化范围只到
  libtiff 及其压缩依赖、zlib、libstdc++、libgcc。发行前请确认 `readelf -d` 的
  `NEEDED` 只剩 `libm.so.6` / `libc.so.6` / `ld-linux`。
- 单文件仍依赖系统显卡驱动（Vulkan ICD），无法随包分发；glibc 下限 = 构建机
  版本，要兼容旧发行版请在对应容器里构建。
- Windows：CMake 已固定 `DAWN_USE_BUILT_DXC=OFF`，D3D12 用系统 `d3dcompiler_47.dll`
  （FXC / SM 5.1）；不要打开它——会额外依赖 `dxcompiler.dll` 与 `dxil.dll`，
  单文件发行就破了。便携构建同时要求 `/MT`（CMake 已自动设置）与静态 vcpkg
  triplet（`x64-windows-static`）。
- Windows 便携构建的两个额外关键选项（CMake 在 `VOILUT_PORTABLE AND WIN32` 时自动设置）：
  `ABSL_MSVC_STATIC_RUNTIME=ON`（Dawn 内嵌 abseil 默认 `/MD`，与 `/MT` 混链会
  `LNK2038`）与 `DAWN_FORCE_SYSTEM_COMPONENT_LOAD=ON`（否则 Dawn 对裸文件名
  `d3dcompiler_47.dll` 使用 `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR`，返回
  `ERROR_INVALID_PARAMETER`，单文件版启动失败）。
- Windows 一键发行：
  `powershell -ExecutionPolicy Bypass -File scripts\build_windows.ps1 -VcpkgRoot <vcpkg>`。
  脚本会安装静态依赖、构建、检查非系统 DLL 依赖并复制到 `dist/`。
- Linux 一键发行：`bash scripts/build_linux.sh`（构建 + CTest + strip + 依赖检查，
  产物 `dist/windower`）。
- macOS 一键发行：`bash scripts/build_macos.sh`（Release + 嵌入着色器 + CTest +
  strip + ad-hoc 签名 + `otool -L` 依赖检查，产物 `dist/windower`）。macOS 没有
  `VOILUT_PORTABLE` 静态分支，Homebrew libtiff 仍是动态依赖。
- 版本号在 `CMakeLists.txt` 的 `project(voilut VERSION ...)`，通过
  `VOILUT_VERSION` 宏传给 `windower`；`--version` / `--help` 走这条路径。
- Windows 实机回归清单：`docs/windows-regression.md`（构建、单文件依赖、D3D12、
  虚拟切片细节/缓存、DICOM 区域读取、HiDPI）。合成 DICOM 用
  `python scripts/make_test_dicom.py <out.dcm> <宽> <高>`。
- CI：`.github/workflows/ci.yml` 是秒级的 model-only 门禁（Linux + Windows）；
  `.github/workflows/release-linux.yml` / `release-windows.yml` 是手动触发的完整
  单文件发行流水线（会缓存 third_party 与 vcpkg）。

## 文档约定

- `README.md` 面向使用者：特性、构建、操作、文档、许可。
  不要写成开发日志；不要列出未完成计划。
- `CHANGELOG.md` 记录版本变更（Keep a Changelog 格式，中文条目）；
  发版时把「未发布」改为版本号与日期，并同步 `CMakeLists.txt` 的 `VERSION`。
- 接口细节写在头文件注释里；`README.md` 只给阅读顺序，不重复 API。
