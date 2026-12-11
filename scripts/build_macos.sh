#!/usr/bin/env bash
# ============================================================
# build_macos.sh —— macOS 发行构建
# ============================================================
# 与 build_linux.sh / build_windows.ps1 对应：
#   1) 检查 third_party 依赖与 Homebrew / pkg-config 提供的 libtiff
#   2) 配置 Release + 嵌入着色器（Dawn 在 macOS 上使用 Metal 后端）
#   3) 构建并运行 CTest
#   4) strip 后重新做 ad-hoc 签名（Apple Silicon 上改动机器码会使旧签名失效）
#   5) 用 otool -L 检查动态依赖，复制到 dist/windower
#
# 用法：
#   bash scripts/build_macos.sh
#   BUILD_DIR=build-release DIST_DIR=dist bash scripts/build_macos.sh
#
# 可选环境变量：
#   CONFIG=Release                     构建类型
#   JOBS=8                             并行编译任务数（默认取逻辑核数）
#   TIFF_PREFIX=/opt/homebrew/opt/libtiff  手动指定 libtiff 安装前缀
#   CMAKE_OSX_DEPLOYMENT_TARGET=14.0   最低系统版本（默认由 SDK 决定）
#   CMAKE_OSX_ARCHITECTURES=arm64      目标架构（默认当前机器）
#
# 说明：macOS 没有 Linux 的 glibc 静态化流程，libtiff 及其压缩依赖通常由
# Homebrew 以动态库提供；脚本会把这些非系统依赖列出来，运行环境需要安装
# 对应库（brew install libtiff）。着色器已经嵌入，不需要随附 shaders/。
# ============================================================
set -euo pipefail

cd "$(dirname "$0")/.."
BUILD_DIR="${BUILD_DIR:-build-release}"
DIST_DIR="${DIST_DIR:-dist}"
CONFIG="${CONFIG:-Release}"

fail() {
    echo "错误: $*" >&2
    exit 1
}

info() {
    echo "==> $*"
}

[[ "$(uname -s)" == "Darwin" ]] || fail "此脚本只用于 macOS。"

for tool in cmake ninja clang++; do
    command -v "$tool" >/dev/null 2>&1 ||
        fail "找不到 $tool。请先安装 Xcode Command Line Tools（xcode-select --install）与 Ninja（brew install ninja）。"
done

if command -v xcode-select >/dev/null 2>&1 && ! xcode-select -p >/dev/null 2>&1; then
    fail "Xcode Command Line Tools 未安装，请先运行：xcode-select --install"
fi

# ---- 依赖检查 ----
missing=0
for path in third_party/dawn/CMakeLists.txt third_party/GDCM/CMakeLists.txt third_party/imgui/imgui.h; do
    if [[ ! -e "$path" ]]; then
        echo "缺少 $path"
        missing=1
    fi
done
if [[ "$missing" -ne 0 ]]; then
    fail "请先运行：bash scripts/install_deps.sh"
fi

# libtiff：优先使用 Homebrew 的安装前缀；也可用 pkg-config 或
# 调用者传入的 CMAKE_PREFIX_PATH 定位。
TIFF_PREFIX="${TIFF_PREFIX:-}"
if [[ -z "$TIFF_PREFIX" ]] && command -v brew >/dev/null 2>&1; then
    TIFF_PREFIX="$(brew --prefix libtiff 2>/dev/null || true)"
fi
if [[ -z "$TIFF_PREFIX" ]] && command -v pkg-config >/dev/null 2>&1; then
    if pkg-config --exists libtiff-4; then
        TIFF_PREFIX="$(pkg-config --variable=prefix libtiff-4)"
    fi
fi
if [[ -z "$TIFF_PREFIX" && -n "${CMAKE_PREFIX_PATH:-}" ]]; then
    IFS=';' read -r -a _prefixes <<< "$CMAKE_PREFIX_PATH"
    for prefix in "${_prefixes[@]}"; do
        if [[ -f "$prefix/include/tiff.h" ]]; then
            TIFF_PREFIX="$prefix"
            break
        fi
    done
fi
if [[ -z "$TIFF_PREFIX" || ! -f "$TIFF_PREFIX/include/tiff.h" ]]; then
    fail "缺少 libtiff 开发文件。请先安装：brew install libtiff"
fi

info "架构: $(uname -m)，系统: $(sw_vers -productVersion 2>/dev/null || echo macOS)"
info "使用 libtiff: $TIFF_PREFIX"

# ---- 配置 / 编译 / 测试 ----
prefix_path="$TIFF_PREFIX"
if [[ -n "${CMAKE_PREFIX_PATH:-}" ]]; then
    prefix_path="$TIFF_PREFIX;${CMAKE_PREFIX_PATH}"
fi

cmake_args=(
    -B "$BUILD_DIR" -G Ninja
    -DCMAKE_BUILD_TYPE="$CONFIG"
    -DVOILUT_EMBED_SHADERS=ON
    -DCMAKE_PREFIX_PATH="$prefix_path"
)
if [[ -n "${CMAKE_OSX_DEPLOYMENT_TARGET:-}" ]]; then
    cmake_args+=(-DCMAKE_OSX_DEPLOYMENT_TARGET="$CMAKE_OSX_DEPLOYMENT_TARGET")
fi
if [[ -n "${CMAKE_OSX_ARCHITECTURES:-}" ]]; then
    cmake_args+=(-DCMAKE_OSX_ARCHITECTURES="$CMAKE_OSX_ARCHITECTURES")
fi

info "配置（${CONFIG} + 嵌入着色器 + Metal 后端）..."
cmake "${cmake_args[@]}"

info "编译..."
cmake --build "$BUILD_DIR" --parallel "${JOBS:-$(sysctl -n hw.logicalcpu)}"

info "运行单元测试..."
ctest --test-dir "$BUILD_DIR" --output-on-failure

EXE="$BUILD_DIR/windower"
[[ -f "$EXE" ]] || fail "没有生成 $EXE"

# ---- 去除调试符号并重新签名 ----
if command -v strip >/dev/null 2>&1; then
    info "strip 调试符号..."
    strip -x "$EXE"
fi

# Apple Silicon 要求所有 arm64 可执行文件带签名；strip 会修改 Mach-O 并
# 使链接器写入的 ad-hoc 签名失效，因此必须重新签名，否则启动即被系统终止。
if command -v codesign >/dev/null 2>&1; then
    info "重新进行 ad-hoc 签名..."
    codesign --force --sign - --timestamp=none "$EXE"
fi

# ---- 依赖检查 ----
if command -v otool >/dev/null 2>&1; then
    deps="$(otool -L "$EXE" | tail -n +2 | awk '{print $1}')"
    non_system="$(printf '%s\n' "$deps" |
        grep -Ev '^(/usr/lib/|/System/Library/|/System/iOSSupport/|@rpath/|@loader_path/|@executable_path/)' || true)"
    if [[ -n "$non_system" ]]; then
        echo "提示: 以下动态库来自系统之外，运行环境需要安装对应依赖："
        printf '  %s\n' "$non_system"
        echo "      （通常来自 Homebrew，例如：brew install libtiff）"
    fi
    info "动态依赖: $(printf '%s\n' "$deps" | tr '\n' ' ')"
else
    echo "提示: 未找到 otool，跳过依赖检查。"
fi

# ---- 产物 ----
mkdir -p "$DIST_DIR"
cp "$EXE" "$DIST_DIR/windower"
chmod +x "$DIST_DIR/windower"

# 冒烟测试：--version 不初始化 GLFW，可在无窗口环境执行。
info "冒烟测试..."
"$DIST_DIR/windower" --version

size="$(du -h "$DIST_DIR/windower" | awk '{print $1}')"
info "完成: $DIST_DIR/windower（$size）"
if command -v shasum >/dev/null 2>&1; then
    (cd "$DIST_DIR" && shasum -a 256 windower)
fi
info "运行时要求：支持 Metal 的 macOS；如上面列出了非系统动态库，还需在运行环境安装它们"
