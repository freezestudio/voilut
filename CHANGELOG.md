# 更新日志

本项目遵循[语义化版本](https://semver.org/lang/zh-CN/)；日志格式参考
[Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)。
版本号同步于 `CMakeLists.txt` 的 `project(voilut VERSION ...)`。

## [未发布]

### 变更

- README 移除「结构」章节，目录布局与数据流以源码和头文件注释为准；
  文档章节增加本更新日志的入口。
- 细节纹理从 4 层 2048² 提升到 4 层 4096²（GPU 约 256 MB），可覆盖 8K 视口的
  2×2；大视口细节改为批量并行读取，默认最多 4 块（浮点 2、HighBit 左对齐 1）。
  整数图像按 R16Uint 创建细节纹理（128 MB），浮点才使用 R32Uint（256 MB）。
- 全量解码多帧切帧改为复制单帧到后台线程生成纹理与直方图，主线程不再做 mipmap；
  预览路径与全量路径均使用 `target_frame_index` 显示目标帧。
- Windows 完整构建加入手动触发的 CI job（`workflow_dispatch`）。

### 修复

- TIFF 仅接受 MINISBLACK / MINISWHITE 光度解释；调色板 / CFA 等不再被误当灰度
  索引显示，`decode_test` 增加调色板 fixture 覆盖。
- DICOM `HighBit > BitsStored-1` 的左对齐像素改为从原始 PixelData 右移还原；
  区域读取 / 流式预览回退全量解码，压缩且左对齐时明确报错。
- 新增 `dicom_highbit_test` / `dicom_bigendian_test` / `dicom_highbit_be_test`，
  覆盖左对齐、显式 VR 大端及两者组合。
- DICOM `VOILUTFunction=SIGMOID` 已支持（CPU 探针与 WGSL 同步），并按文件默认
  切换简化 / DICOM 线性 / SIGMOID；`VOI LUT Sequence`、`Modality LUT Sequence`、
  Enhanced Multi-frame 功能组会检测并在 UI/日志提示当前仅应用线性窗。
- 负 `RescaleSlope` 的影像显示方向：显示层自动对灰度做一次反转，探针读数与
  界面标注保持同一口径。
- 重新开启「高分辨率细节」后不再需要移动视口：开关边沿会主动标脏并重新请求。
- DICOM 默认窗不再被统计值域夹窄；窗宽滑块上限至少覆盖当前位深的最小自动窗宽。
- DICOM 精确 VOI 模式下直方图的窗区间高亮按 `W-1` 公式绘制。
- 窗口最小化、Surface `Outdated` / `Lost`、图形资源创建失败时不再崩溃；
  优先选择非 sRGB Surface 格式，避免重复 gamma。
- 后台解码 / 细节读取的 `std::async` 启动失败会给出错误提示，不再终止进程。
- 未安装 Python 时不再注册依赖 fixture 的 DICOM 测试，避免 CTest 误报失败。
- 大视口（4K/8K）按 4096² 网格批量并行加载细节，一批最多 4 块；此前只有
  中心一块清晰。探针优先读取细节层的 CPU 像素副本，大图放大后显示真实 1:1 值，
  UI 标注「1:1 细节值」。
- 虚拟切片的 1:1 细节采样按实际区域尺寸（`rect.zw`）换算，而不是固定按
  纹理层尺寸采样；此前非整层的细节区域会放大/偏移并读到未写入纹素。
- 大图上传不再受 Dawn 默认 256 MiB `maxBufferSize` 限制：设备请求 adapter 的
  上限，纹理创建/绑定组失败时保留旧图像（上传改为事务式）。
- 多帧、小尺寸 DICOM 堆栈（如 512×512×3000）总字节超 1.5 GB 时改走流式预览，
  不再因「单帧很小但总量超限」直接拒绝打开。
- 负 `RescaleSlope` 的 DICOM 窗宽改为 `width / |slope|`，不再退化为 1。
- 直方图最后一个桶不再丢弃 `value == high` 的像素（整数与浮点路径）。
- 后台解码/细节读取捕获异常并保证唤醒；主循环在加载期间使用超时兜底，
  避免丢失唤醒导致界面挂起。
- 输入框/弹窗获得焦点时不再触发调窗快捷键与滚轮缩放；无图启动时探针不再
  对 0×0 占位图像做除零/NaN 取样。
- 关闭「记住窗值」后不再恢复历史窗值；加载中连续翻页不再丢步。
- macOS / Apple Clang 21：细节批量读取避开 libc++ 中 `std::expected` 隐藏友元的
  约束自递归（`vector<expected>` 的范围 for、`vector<future<expected>>` 扩容），
  改用下标遍历与 `std::future<void>` 写回结果。

### 新增

- 大图 / 大堆栈多帧切帧：`RegionSource::preview_frame(max, frame)` 按帧生成预览，
  `DecodedImage::stored_frame` 标记内存中实际保存的帧；切帧在后台线程完成，
  完成后替换纹理、重算统计/直方图并清空旧帧细节缓存。
- `dicom_multiframe_test`：覆盖多帧 DICOM 的全量解码、区域读取、小图预览与
  流式预览按帧取值；`region_source_test` 增加多页 TIFF 的 `preview_frame` 覆盖。
- 首帧与切帧的显示直方图改在后台解码 / 帧预览线程计算，主线程不再为每张图
  额外遍历一遍像素。
- 新增 `texture_prepare`（`voilut_model`）：降采样、8 位收窄与完整 mipmap 链
  在后台线程生成 `PreparedTexture`；首帧与帧预览只做 GPU 纹理写入，主线程不再
  执行 CPU mipmap 生成。
- `texture_prepare_test` 覆盖全分辨率 / 降采样 / 8 位收窄 / 浮点 / 预览数据路径。
- `dicom_decode_test`：用合成 fixture 覆盖全量解码、窗值/Rescale、
  DICOM 区域读取与预览。
- `detail_cache_test` 覆盖请求区域尺寸（1600×900 等非 2048² 的情况）。
- `full-build.yml`：main 分支/手动触发完整构建与全部 CTest。
- `scripts/build_macos.sh`：macOS 发行构建（嵌入着色器、CTest、strip、
  ad-hoc 签名与 `otool -L` 依赖检查）。
- model-only 门禁现在也编译 detail_cache / detail_integration 测试。

## [0.1.0] - 2026-12-07

首个版本：16 位影像窗宽窗位显示引擎，附带示例程序 `windower`。

### 新增

- GPU 窗宽窗位映射：WGSL 片元着色器完成线性映射，8 位用 `r8uint`、
  16 位用 `r16uint`，拖动调窗无 CPU 回读
- 位数取文件属性：TIFF `BitsPerSample` / DICOM `BitsStored` 决定纹理格式、
  窗宽上限与显示精度，`BitsAllocated` 只用于字节宽计算
- 整数纹理的着色器内 4 邻域双线性插值，最近邻 / 双线性可切换
- 自动定窗（65536 桶直方图取 p1/p99）、ROI 实时定窗、Shift + 左键手动调窗、
  按值域比例定义的预设窗
- DICOM 精确 VOI 公式（PS3.3 C.11.2.1.2.1）与默认简化公式可切换，
  CPU 侧 `display_ratio` 与着色器行为一致
- DICOM 模态值：Rescale Slope/Intercept 贯通窗值、探针与 ROI 记录，
  CT 显示 HU；支持多组 WindowCenter/WindowWidth 切换与 PixelPadding 排除
- 反色（MONOCHROME1 自动）、旋转 / 翻转、缩放平移、一键重置图像
- 直方图联动、像素探针、ROI 记录、菜单栏与面板显隐
- 解码：TIFF（stripped / tiled、多页、大端、MINISWHITE、常见压缩）、
  DICOM（GDCM，含压缩传输语法）、32 位浮点 TIFF
- 多页 / 多帧导航（滑块或 `,` `.`），后台线程解码，加载不冻结界面
- 大图处理：超出纹理上限时盒式滤波降采样为预览纹理，CPU 生成 mipmap 按 LOD 采样；
  TIFF 区域读取与 DICOM `ImageRegionReader` 分块流式预览；
  放大后按需加载 1:1 细节纹理（4 区域 LRU + 25% 预取边距）
- 高 DPI 支持：窗口、ImGui 样式、字体与面板尺寸按系统 content scale 缩放
- 单文件发行：着色器嵌入与静态链接（`VOILUT_PORTABLE` / `VOILUT_EMBED_SHADERS`），
  Linux / Windows 一键构建脚本与依赖检查
- 测试与 CI：纯计算窗口模型单测、TIFF 解码回归、区域读取、细节缓存与集成测试；
  model-only 门禁与手动触发的单文件发行流水线

### 已知限制

- 超过纹理上限的大图以预览纹理显示，1:1 细节仅覆盖当前视口；
  完整的虚拟切片尚未实现
- Linux 单文件产物仍依赖系统 glibc 与 Vulkan 驱动，glibc 下限等于构建机版本
