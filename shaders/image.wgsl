// ============================================================
// image.wgsl —— 8 / 16 位灰度图像显示（窗宽窗位 / 反色 / 插值）
// ============================================================
// voilut 的显示映射核心：像素值 → 窗宽窗位 → 灰度。
//
// 【两个入口】
//   @vertex   vs：把图像四边形（quad）的顶点变换到裁剪空间，并传递 UV。
//   @fragment fs：按 UV 采样整数纹理，做窗宽窗位映射与反色。
//
// 【绑定】
//   @group(0) @binding(0) WindowParams ：窗位 / 窗宽 / 反色 / 插值开关。
//   @group(1) @binding(0) texture_2d<u32>：8 / 16 位单通道图像
//                          （格式 r8uint 或 r16uint，按文件位深选择）。
//   @group(2) @binding(0) texture_2d_array<u32>：4 层 1:1 细节纹理
//                          （虚拟切片路径；无细节时 detail_layers 全为 -1）。
//
// 【坐标系】
//   UV 原点在图像左上角，与图像像素坐标一致（顶点缓冲由 C++ 侧提供）。
// ============================================================

// 窗宽窗位参数：128 字节，与 C++ 侧 voilut::WindowParams 逐字段对应。
struct WindowParams {
  level: f32,     // 窗位（Window Level）
  width: f32,     // 窗宽（Window Width）
  invert: f32,    // 是否反色：>0.5 为反色
  linear: f32,    // 是否线性插值：>0.5 为双线性
  transform: f32, // 显示方向编码：bit0-1 旋转，bit2 水平翻转，bit3 垂直翻转
  mode: f32,      // 映射公式：0 = 简化，1 = DICOM 精确（C.11.2.1.2.1）
  value_type: f32, // 像素类型：0 = uint16，1 = float32（R32Uint 存位模式）
  _pad0: f32,
  detail_rects: array<vec4<f32>, 4>, // 细节区域（原图像素坐标 x,y,w,h）
  detail_layers: vec4<f32>,          // 每层对应的纹理数组层号（<0 无效）
  source_size: vec2<f32>,            // 原图逻辑尺寸
  _pad1: vec2<f32>,
}

@group(0) @binding(0) var<uniform> params: WindowParams;
@group(1) @binding(0) var image: texture_2d<u32>;
@group(2) @binding(0) var detail: texture_2d_array<u32>;

struct VSOut {
  @builtin(position) position: vec4<f32>,
  @location(0) uv: vec2<f32>,
}

// 显示方向变换：把「显示 UV」映射到「原图 UV」。
// 公式必须与 C++ 侧 voilut::display_uv_to_image_uv 保持一致。
fn orient_uv(uv: vec2<f32>) -> vec2<f32> {
  var p = uv;
  let code = i32(params.transform + 0.5);
  let rot = code & 3;
  if (rot == 1) {
    p = vec2<f32>(p.y, 1.0 - p.x);
  } else if (rot == 2) {
    p = vec2<f32>(1.0 - p.x, 1.0 - p.y);
  } else if (rot == 3) {
    p = vec2<f32>(1.0 - p.y, p.x);
  }
  if ((code & 4) != 0) {
    p.x = 1.0 - p.x;
  }
  if ((code & 8) != 0) {
    p.y = 1.0 - p.y;
  }
  return p;
}

@vertex
fn vs(@location(0) pos: vec2<f32>, @location(1) uv: vec2<f32>) -> VSOut {
  var out: VSOut;
  out.position = vec4<f32>(pos, 0.0, 1.0);
  out.uv = uv;
  return out;
}

// 选择 mipmap 层级：由 UV 在图像像素空间的导数为屏幕足迹，取其 log2。
// 缩小显示大图时用低分辨率层采样，避免最近邻跳过像素造成的锯齿。
fn select_lod(image_uv: vec2<f32>) -> i32 {
  let size = vec2<f32>(textureDimensions(image, 0));
  let footprint = max(length(dpdx(image_uv * size)), length(dpdy(image_uv * size)));
  let lod = log2(max(footprint, 1.0));
  let max_level = f32(textureNumLevels(image)) - 1.0;
  return i32(clamp(floor(lod + 0.5), 0.0, max(0.0, max_level)));
}

// 读取纹理值并转成 f32：uint16 直接转换，float32 用 bitcast（纹理为 R32Uint）。
fn load_value(coord: vec2<i32>, level: i32) -> f32 {
  let raw = textureLoad(image, coord, level).r;
  if (params.value_type > 0.5) {
    return bitcast<f32>(raw);
  }
  return f32(raw);
}

// 最近邻采样：按 UV 取最近像素，放大时保留锐利边缘。
fn sampleNearest(uv: vec2<f32>, lod: i32) -> f32 {
  let size = vec2<i32>(textureDimensions(image, lod));
  let coord = clamp(vec2<i32>(vec2<f32>(size) * uv), vec2<i32>(0), size - vec2<i32>(1));
  return load_value(coord, lod);
}

// 双线性采样：手动对 4 个邻居按小数权重混合。
// （整数纹理不能直接用采样器做插值，因此手动实现；浮点也走同一路径。）
fn sampleBilinear(uv: vec2<f32>, lod: i32) -> f32 {
  let size = vec2<i32>(textureDimensions(image, lod));
  let p = vec2<f32>(size) * uv - vec2<f32>(0.5);
  let base = vec2<i32>(floor(p));
  let frac = p - floor(p);
  let lo = clamp(base, vec2<i32>(0), size - vec2<i32>(1));
  let hi = clamp(base + vec2<i32>(1), vec2<i32>(0), size - vec2<i32>(1));
  let v00 = load_value(vec2<i32>(lo.x, lo.y), lod);
  let v10 = load_value(vec2<i32>(hi.x, lo.y), lod);
  let v01 = load_value(vec2<i32>(lo.x, hi.y), lod);
  let v11 = load_value(vec2<i32>(hi.x, hi.y), lod);
  return mix(mix(v00, v10, frac.x), mix(v01, v11, frac.x), frac.y);
}

// 读取细节纹理的值（1:1，无 mipmap）。
fn load_detail_value(coord: vec2<i32>, layer: i32) -> f32 {
  let raw = textureLoad(detail, coord, layer, 0).r;
  if (params.value_type > 0.5) {
    return bitcast<f32>(raw);
  }
  return f32(raw);
}

// 细节区域采样：最近邻 / 双线性。
// size 是「已上传区域的宽高」，不是纹理层的 2048×2048：
// upload_detail 只把 width×height 写在层左上角，必须按区域尺寸换算纹素坐标。
fn sample_detail(uv: vec2<f32>, layer: i32, size: vec2<f32>) -> f32 {
  let dims = vec2<i32>(max(size, vec2<f32>(1.0)));
  if (params.linear > 0.5) {
    let p = size * uv - vec2<f32>(0.5);
    let base = vec2<i32>(floor(p));
    let frac = p - floor(p);
    let lo = clamp(base, vec2<i32>(0), dims - vec2<i32>(1));
    let hi = clamp(base + vec2<i32>(1), vec2<i32>(0), dims - vec2<i32>(1));
    let v00 = load_detail_value(vec2<i32>(lo.x, lo.y), layer);
    let v10 = load_detail_value(vec2<i32>(hi.x, lo.y), layer);
    let v01 = load_detail_value(vec2<i32>(lo.x, hi.y), layer);
    let v11 = load_detail_value(vec2<i32>(hi.x, hi.y), layer);
    return mix(mix(v00, v10, frac.x), mix(v01, v11, frac.x), frac.y);
  }
  let coord = clamp(vec2<i32>(size * uv), vec2<i32>(0), dims - vec2<i32>(1));
  return load_detail_value(coord, layer);
}

@fragment
fn fs(@location(0) uv: vec2<f32>) -> @location(0) vec4<f32> {
  // 显示方向变换：quad 提供的是显示 UV，这里映射到原图 UV 再采样。
  let image_uv = orient_uv(uv);
  // dpdx/dpdy 必须在统一控制流中调用，因此先无条件计算预览 LOD。
  let preview_lod = select_lod(image_uv);
  let source_px = image_uv * params.source_size;

  var value: f32;
  var used_detail = false;
  for (var i = 0; i < 4; i = i + 1) {
    let layer = params.detail_layers[i];
    if (layer >= 0.0) {
      let rect = params.detail_rects[i];
      let detail_min = rect.xy;
      let detail_max = detail_min + rect.zw;
      if (source_px.x >= detail_min.x && source_px.x < detail_max.x &&
          source_px.y >= detail_min.y && source_px.y < detail_max.y) {
        let detail_uv = (source_px - detail_min) / rect.zw;
        value = sample_detail(detail_uv, i32(layer), rect.zw);
        used_detail = true;
        break;
      }
    }
  }
  if (!used_detail) {
    if (params.linear > 0.5) {
      value = sampleBilinear(image_uv, preview_lod);
    } else {
      value = sampleNearest(image_uv, preview_lod);
    }
  }
  // 窗宽窗位映射：三种模式都必须与 C++ 侧 voilut::display_ratio 完全一致。
  var mapped: f32;
  if (params.mode > 1.5) {
    // DICOM SIGMOID：1 / (1 + exp(-4 * (v - L) / W))，指数钳制避免溢出。
    let w = max(params.width, 1e-6);
    let exponent = clamp(-4.0 * (value - params.level) / w, -60.0, 60.0);
    mapped = 1.0 / (1.0 + exp(exponent));
  } else if (params.mode > 0.5) {
    // DICOM PS3.3 C.11.2.1.2.1：下界 L-0.5-(W-1)/2，分母 W-1；W==1 时为阈值。
    if (params.width <= 1.0) {
      mapped = select(0.0, 1.0, value > params.level - 0.5);
    } else {
      let center = params.level - 0.5;
      let lower = center - (params.width - 1.0) * 0.5;
      let upper = center + (params.width - 1.0) * 0.5;
      if (value <= lower) {
        mapped = 0.0;
      } else if (value > upper) {
        mapped = 1.0;
      } else {
        mapped = clamp((value - center) / (params.width - 1.0) + 0.5, 0.0, 1.0);
      }
    }
  } else {
    // 本项目简化公式：把 [L - W/2, L + W/2] 线性拉伸到 [0,1]。
    let lower = params.level - params.width * 0.5;
    mapped = clamp((value - lower) / params.width, 0.0, 1.0);
  }
  if (params.invert > 0.5) {
    mapped = 1.0 - mapped;
  }
  return vec4<f32>(mapped, mapped, mapped, 1.0);
}
