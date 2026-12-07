# 更新日志

本项目遵循[语义化版本](https://semver.org/lang/zh-CN/)；日志格式参考
[Keep a Changelog](https://keepachangelog.com/zh-CN/1.1.0/)。
版本号同步于 `CMakeLists.txt` 的 `project(voilut VERSION ...)`。

## [未发布]

### 变更

- README 移除「结构」章节，目录布局与数据流以源码和头文件注释为准；
  文档章节增加本更新日志的入口。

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
