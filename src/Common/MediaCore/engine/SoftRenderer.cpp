// ============================================================================
//  SoftRenderer.cpp —— 软件合成实现（最近邻采样 + alpha 混合 + scissor 裁剪）
// ============================================================================

#include "engine/SoftRenderer.hpp"

#include <algorithm>
#include <cmath>

#include "model/CanvasGeometry.hpp" // homographyMapPoint（屏姿态单应逆）

namespace ms {

// ---------------------------------------------------------------------------
// draw —— 把素材帧按 DrawItem 合成到画布
//
// 双路径：
//   * 轴对齐（affine=false，历史语义）：目标矩形内逐像素 (px-左上)×比例
//     采样帧——与既有测试逐像素一致；
//   * 旋转（affine=true）：x/y/w/h 为外接 AABB，每像素经 inv_map 逆仿射
//     还原画布点，再绕 clip 中心逆旋转（R(-rot)）落到未旋转矩形框架内
//     采样帧像素；逆映射落在 clip 矩形外的像素不写（旋转角外露底色）。
//     复合仿射每 DrawItem 预合成一次，逐像素仅 6 乘 2 加。
// ---------------------------------------------------------------------------
bool SoftRenderer::draw(const DrawItem& di, const FrameView& frame) {
    if (!frame.valid() || width_ <= 0 || height_ <= 0) return false;
    // 【域防御】软合成只消费 CPU RGBA 像素：GpuCudaNv12（native 句柄）与
    // CpuDxt（裸 DXT 块，rgba 为空）均无 rgba 载荷——不查域直接解引用
    // frame.rgba 即空指针崩溃。按"未知/不支持的域跳过绘制"兜底（占位，
    // 与 GlRenderer 域拒绝语义对齐；HAP DXT 走 GL 后端消费）。
    if (frame.domain != FrameDomain::CpuRgba) return false;
    // 【入口防御】NaN/Inf 矩形拒绘——double→int 转换的 UB 源（ScreenMapper
    // 正常有界，此处兜底异常变换数据，如素材 w=0 除零、场景数据损坏）
    if (!std::isfinite(di.x) || !std::isfinite(di.y) ||
        !std::isfinite(di.w) || !std::isfinite(di.h))
        return false;
    if (di.w <= 0 || di.h <= 0) return false; // 退化矩形
    // 【极小正分母防御（2026-12-07 审计 BUG-1）】isfinite+>0 拦不住
    // denormal 极小值（w=1e-300 是合法 double）——缩放比 su=frame.width/w
    // 爆到 1e308 后采样坐标的 static_cast<int> 落入 UB 域。入口把宽高
    // 下限钳到 1e-6（缩放比天然有界），采样 cast 点另有 clamp-then-cast
    // 兜底（双保险）。
    constexpr double kMinSide = 1.0e-6;
    const double w_safe = std::max(di.w, kMinSide);
    const double h_safe = std::max(di.h, kMinSide);

    // ---- scissor：目标矩形（或 AABB）裁剪到画布范围（等价 GL scissor；
    //      跨屏素材在本屏的出屏部分在此被裁掉）----
    // 【double 域先钳制再 cast】直接 cast 越界大值（如 1e300）是未定义
    // 行为；先 clamp 到 [0, 画布宽/高]，结果必然可安全转 int。
    // 与原语义等价：矩形完全出画布时钳制后 x0>=x1（或 y0>=y1）仍拒绘。
    const int x0 = static_cast<int>(std::floor(
        std::clamp(di.x, 0.0, static_cast<double>(width_))));
    const int y0 = static_cast<int>(std::floor(
        std::clamp(di.y, 0.0, static_cast<double>(height_))));
    const int x1 = static_cast<int>(std::ceil(
        std::clamp(di.x + di.w, 0.0, static_cast<double>(width_))));
    const int y1 = static_cast<int>(std::ceil(
        std::clamp(di.y + di.h, 0.0, static_cast<double>(height_))));
    if (x0 >= x1 || y0 >= y1) return false; // 与画布不相交：零写入

    // 整体不透明度（DrawItem 透传；与像素 alpha 相乘）
    const double opacity = std::clamp(di.opacity, 0.0, 1.0);
    if (opacity <= 0.0) return true; // 全透明：无视觉变化，但矩形合法（已绘制）

    // 颜色合成（2026-11-20 片段级）：任一增益偏离 1 或 gamma≠1 时激活
    //（blendPixel 指针判空直通——默认零开销，历史行为逐位一致）
    const bool color_active = di.rgb_gain[0] != 1.0 || di.rgb_gain[1] != 1.0 ||
                              di.rgb_gain[2] != 1.0 || di.gamma != 1.0;
    const double* const gain_ptr = color_active ? di.rgb_gain : nullptr;
    const double gamma_v = std::clamp(di.gamma, 0.1, 4.0);

    // 抠像（2026-12-06 片段级）：启用才组装参数（栈上小结构零堆分配），
    // blendPixel 指针判空直通——默认零开销，历史行为逐位一致
    KeyPx key_px;
    const KeyPx* key_ptr = nullptr;
    if (di.key_mode != 0) {
        key_px.mode = std::clamp(di.key_mode, 1, 2);
        for (int i = 0; i < 3; ++i)
            key_px.color[i] = std::clamp(di.key_color[i], 0.0, 1.0);
        key_px.min = std::clamp(di.key_min, 0.0, 1.0);
        key_px.max = std::clamp(di.key_max, key_px.min, 1.0);
        key_px.spill = di.key_spill;
        key_px.view_mask = di.key_view_mask;
        key_px.invert = di.key_invert;
        key_ptr = &key_px;
    }

    // 整体不透明度的 0~255 整数因子（+0.5 四舍五入）
    const std::uint32_t clip_a =
        static_cast<std::uint32_t>(opacity * 255.0 + 0.5);

    if (!di.affine) {
        // ================================================================
        // 轴对齐快速路径（原实现，逐像素一致）
        // ================================================================
        // 采样窗（v3 裁切）：di.x/y/w/h 已是裁后可见矩形——帧采样窗 =
        // [u0·fw, u1·fw]×[v0·fh, v1·fh]。未裁切（u0=0/u1=1）时与历史
        // 公式 sx=(px+0.5−x)·su 逐位一致。
        const double fu0 = di.crop_u0 * frame.width;
        const double fv0 = di.crop_v0 * frame.height;
        // 采样步长：目标像素 → 帧像素（1:1 时 = 1，无重采样畸变）
        // （w_safe/h_safe：入口极小分母钳制——su/sv 恒有界非 inf）
        const double su = (di.crop_u1 - di.crop_u0) * frame.width  / w_safe;
        const double sv = (di.crop_v1 - di.crop_v0) * frame.height / h_safe;

        // 逐目标像素：最近邻采样 + alpha 混合
        for (int py = y0; py < y1; ++py) {
            // 目标像素中心 py+0.5 → 帧行号（窗原点偏移 + 钳到帧内）。
            // 【clamp-then-cast】先在 double 域钳到帧内再转 int——cast 的
            // UB 源（值超 int 域/NaN）被消除；正常域与原"先 cast 后 clamp"
            // 逐位一致。
            const int sy = static_cast<int>(std::clamp(
                fv0 + (py + 0.5 - di.y) * sv,
                0.0, static_cast<double>(frame.height - 1)));
            const std::uint8_t* src_row = frame.rgba +
                static_cast<std::size_t>(sy) * frame.stride;

            std::uint8_t* dst_row = canvas_.data() +
                static_cast<std::size_t>(py) * width_ * 4;

            for (int px = x0; px < x1; ++px) {
                const int sx = static_cast<int>(std::clamp(
                    fu0 + (px + 0.5 - di.x) * su,
                    0.0, static_cast<double>(frame.width - 1)));
                const std::uint8_t* s = src_row + static_cast<std::size_t>(sx) * 4;
                blendPixel(dst_row, px, s, clip_a, gain_ptr, gamma_v, key_ptr);
            }
        }
        return true;
    }

    // ====================================================================
    // 旋转仿射路径：output 像素 → 画布点 → clip 局部（逆旋转）→ 帧坐标
    // ====================================================================
    // 防御：inv_map/画布矩形异常拒绘（数据损坏时宁缺勿错）
    for (int i = 0; i < 6; ++i)
        if (!std::isfinite(di.inv_map[i])) return false;
    if (!std::isfinite(di.canvas_x) || !std::isfinite(di.canvas_y) ||
        !std::isfinite(di.canvas_w) || !std::isfinite(di.canvas_h) ||
        !std::isfinite(di.rotation) ||
        di.canvas_w <= 0.0 || di.canvas_h <= 0.0)
        return false;

    // ---- 四边形分流（2026-11-09 corner pin；2026-11-17 屏姿态）：----
    // 任一角位移非 0 / clip 姿态透视（pose3d——quad 预投影四角）/ 屏姿态
    //（screen_posed——output→canvas 需单应逆）→ 目标不再是单仿射像，走
    // drawQuadSampling 专用内核（三角分解与 GL 条带同构，对拍逐像素可
    // 比；pose3d 补分流修复"无角位移姿态漏透视"缺口）；全 0 → 原单仿射
    // 路径（历史行为逐位不变）。
    if (di.cornerActive() || di.pose3d || di.screen_posed) {
        drawQuadSampling(di, frame, x0, y0, x1, y1, clip_a, key_ptr);
        return true;
    }

    // 帧采样仿射 M_cf（画布→帧）：s = S_f·R(-rot)·(p - A) + half_frame
    //   R(-rot)=[[ct,st],[-st,ct]]（rot 为顺时针角，y 向下坐标系）；
    //   S_f=diag(fw/cw, fh/ch)（画布长度→帧像素长度）
    //   A = 锚点（2026-11-09；Transform.anchor 指定枢轴，默认中心与历史
    //   "绕中心"逐位一致——ScreenMapper/GlRenderer/画布同口径）
    constexpr double kPi = 3.14159265358979323846;
    const double rad = di.rotation * kPi / 180.0;
    const double ct  = std::cos(rad), stn = std::sin(rad);
    // 裁切采样窗（v3）：可见矩形 [canvas_*] 映射到帧窗 [u0·fw..u1·fw]
    // ——比例按窗宽、平移按窗中心。未裁切窗=全帧 → 与历史 half_frame
    // 公式逐位一致（0.5·fw 与 fw/2 同为精确运算）。
    const double fu0 = di.crop_u0 * frame.width;
    const double fv0 = di.crop_v0 * frame.height;
    // 【极小分母防御（审计 BUG-1 同源）】canvas_w/h 仅保证 >0——denormal
    // 分母令 su/sv=inf → fx/fy=inf/NaN → 下方采样 cast UB。钳有界：
    // 畸形数据时采样点全落帧边缘（宁错不崩）。
    const double su = std::clamp(
        (di.crop_u1 - di.crop_u0) * frame.width  / di.canvas_w,
        -1.0e9, 1.0e9);
    const double sv = std::clamp(
        (di.crop_v1 - di.crop_v0) * frame.height / di.canvas_h,
        -1.0e9, 1.0e9);
    double au = 0.5, av = 0.5;
    Transform::anchorUV(di.anchor, au, av);
    const double acx = di.canvas_x + au * di.canvas_w; // 锚点（画布域）
    const double acy = di.canvas_y + av * di.canvas_h;
    const double m_a =  su * ct,  m_b = su * stn;
    const double m_d = -sv * stn, m_e = sv * ct;
    const double m_c = (di.crop_u0 + di.crop_u1) * 0.5 * frame.width
                         - (m_a * acx + m_b * acy);
    const double m_f = (di.crop_v0 + di.crop_v1) * 0.5 * frame.height
                         - (m_d * acx + m_e * acy);

    // 复合 output→frame：M = M_cf ∘ inv_map（先逆映射到画布，再采帧）
    const double A = m_a * di.inv_map[0] + m_b * di.inv_map[3];
    const double B = m_a * di.inv_map[1] + m_b * di.inv_map[4];
    const double C = m_a * di.inv_map[2] + m_b * di.inv_map[5] + m_c;
    const double D = m_d * di.inv_map[0] + m_e * di.inv_map[3];
    const double E = m_d * di.inv_map[1] + m_e * di.inv_map[4];
    const double F = m_d * di.inv_map[2] + m_e * di.inv_map[5] + m_f;

    // 逐目标像素：逆仿射采样 + 出 clip 矩形不写 + alpha 混合
    for (int py = y0; py < y1; ++py) {
        std::uint8_t* dst_row = canvas_.data() +
            static_cast<std::size_t>(py) * width_ * 4;
        const double pcy = py + 0.5;
        for (int px = x0; px < x1; ++px) {
            const double pcx = px + 0.5;
            // 帧采样坐标（同时等价于 clip 局部坐标 × 采样比例）
            const double fx = A * pcx + B * pcy + C;
            const double fy = D * pcx + E * pcy + F;
            // 落在采样窗（= 裁后可见内容帧域）外 → 不写，露画布底色。
            // 判窗坐标等价判局部坐标（线性对应）；半像素容差内钳入，
            // 避免浮点边界把边界行误判出界（未裁切窗=全帧 → 与历史
            // fx∈[-0.5, fw] 判定逐位一致）。
            if (fx < fu0 - 0.5 || fy < fv0 - 0.5 ||
                fx > fu0 + (di.crop_u1 - di.crop_u0) * frame.width ||
                fy > fv0 + (di.crop_v1 - di.crop_v0) * frame.height)
                continue;
            // 【clamp-then-cast（审计 BUG-1）】fx/fy 在 double 域钳入帧内
            // 再转 int——消除超域 cast UB；正常域逐位一致。
            const int sx = static_cast<int>(std::clamp(
                fx, 0.0, static_cast<double>(frame.width - 1)));
            const int sy = static_cast<int>(std::clamp(
                fy, 0.0, static_cast<double>(frame.height - 1)));
            const std::uint8_t* s = frame.rgba +
                static_cast<std::size_t>(sy) * frame.stride +
                static_cast<std::size_t>(sx) * 4;
            blendPixel(dst_row, px, s, clip_a, gain_ptr, gamma_v, key_ptr);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// drawQuadSampling —— 四边形两三角形仿射采样（corner pin / 透视路径内核）
//
// 目标四边形（canvas 域）顶点：
//   * 2D（pose3d=false）：未旋转角绕【锚点】R(θ) + Transform::corner 位移；
//   * 3D（pose3d=true，v3 俯仰/偏航）：ScreenMapper 已用
//     cg::quadCorners3DP 预投影填 di.quad（画布域 CornerIdx 序——滚转/
//     锚点/角位移/透视缩放全部烘焙在内），此处仅顶点序重排。
// 顶点序 [LT, RT, LB, RB]（i bit0=右→u、bit1=下→v——与 GlRenderer
// drawQuad 的 GL 顶点序逐一同构——三角分解 {0,1,2}+{1,2,3}、对角线
// LB→RT 一致，保证 GL 对拍逐像素可比：同一像素必落同一三角形、同一仿射）。
// uv 分配与顶点序直通（v3 起为裁切采样窗）：P0↔(u0·fw, v0·fh)
// P1↔(u1·fw, v0·fh) P2↔(u0·fw, v1·fh) P3↔(u1·fw, v1·fh)——未裁切
// 窗=全帧时与历史直通表逐位一致。
// 每三角形求 canvas→frame 仿射（3 点对解 6 参），逐像素先 inv_map 到
// canvas 再判重心归属。零面积三角形防御跳过（退化四边形宁缺勿错）。
// 【TODO 透视校正】两三角形仿射 = 分片线性近似，大幅 corner pin 时帧
// 纹理非严格透视。【2026-11-24 折线根修】GL 端已升级：ScreenMapper 对
// corner 拖角解 uv→canvas 单应填 di.quad_q + pose3d=true，GL FS 用
// uv/v_q 有理插值精确复现单应；软端此处仍分片线性（q 权重插值升级时
// 两端同步）——大幅 corner pin 下软端仍有轻微折痕（兜底路径可容忍）。
// ---------------------------------------------------------------------------
void SoftRenderer::drawQuadSampling(const DrawItem& di, const FrameView& frame,
                                    int x0, int y0, int x1, int y1,
                                    std::uint32_t clip_a,
                                    const KeyPx* key) {
    // output→canvas 逆仿射（ScreenMapper 提供；防御已在 draw 入口完成）
    const double ia = di.inv_map[0], ib = di.inv_map[1],
                 ic = di.inv_map[2], id = di.inv_map[3],
                 ie = di.inv_map[4], iff = di.inv_map[5];
    const double det0 = ia * ie - ib * id;
    if (!std::isfinite(det0) || std::fabs(det0) < 1e-12) return;

    // 目标四角（canvas 域）：顶点序 [LT, RT, LB, RB]（i bit0=右→u、
    // bit1=下→v——与 GlRenderer verts 逐一同构，条带三角 {0,1,2}+
    // {1,2,3} 对角线 LB→RT 同一条）。
    static constexpr int kVtxToCorner[4] = {0, 1, 3, 2}; // 顶点 i → CornerIdx
    double P[4][2];
    if (di.pose3d) {
        // 3D 透视（v3）：预投影四角直取（CornerIdx → 顶点序重排）。
        for (int i = 0; i < 4; ++i) {
            P[i][0] = di.quad[kVtxToCorner[i]][0];
            P[i][1] = di.quad[kVtxToCorner[i]][1];
        }
    } else {
        // 2D 路径（原实现）：旋转：未旋转角 → 相对【锚点】偏移 →
        // R(θ) → + 锚点（p' = R·(p−A)+A，锚点在旋转中不动；anchor=
        // 中心时与历史"绕中心"逐位一致）+ 角位移。
        constexpr double kPi = 3.14159265358979323846;
        const double rad = di.rotation * kPi / 180.0;
        const double ct  = std::cos(rad), stn = std::sin(rad);
        double au = 0.5, av = 0.5;
        Transform::anchorUV(di.anchor, au, av);
        const double acx = di.canvas_x + au * di.canvas_w;
        const double acy = di.canvas_y + av * di.canvas_h;
        for (int i = 0; i < 4; ++i) {
            const double vx = di.canvas_x + ((i & 1) ? di.canvas_w : 0.0);
            const double vy = di.canvas_y + ((i & 2) ? di.canvas_h : 0.0);
            const double rx = vx - acx, ry = vy - acy; // 相对锚点偏移
            P[i][0] = acx + ct * rx - stn * ry
                        + di.corner[kVtxToCorner[i] * 2 + 0];
            P[i][1] = acy + stn * rx + ct * ry
                        + di.corner[kVtxToCorner[i] * 2 + 1];
        }
    }
    // 帧空间对应点（uv 采样窗与顶点序直通：P0↔窗左上、P1↔右上、
    // P2↔左下、P3↔右下；未裁切窗=全帧 → 历史直通表逐位一致）
    const double U[4] = {di.crop_u0 * frame.width, di.crop_u1 * frame.width,
                         di.crop_u0 * frame.width, di.crop_u1 * frame.width};
    const double V[4] = {di.crop_v0 * frame.height, di.crop_v0 * frame.height,
                         di.crop_v1 * frame.height, di.crop_v1 * frame.height};

    // 两个三角形（与 GL 条带同构）：{0,1,2} 与 {1,2,3}
    for (int t = 0; t < 2; ++t) {
        const int i0 = t, i1 = t + 1, i2 = t + 2;
        // canvas→frame 仿射（3 点对解 6 参：U = a·X + b·Y + c）
        const double x0c = P[i0][0], y0c = P[i0][1];
        const double x1c = P[i1][0], y1c = P[i1][1];
        const double x2c = P[i2][0], y2c = P[i2][1];
        const double det = (x1c - x0c) * (y2c - y0c) -
                           (x2c - x0c) * (y1c - y0c);
        if (!std::isfinite(det) || std::fabs(det) < 1e-12) continue; // 零面积
        const double ta = ((U[i1]-U[i0]) * (y2c-y0c) -
                           (U[i2]-U[i0]) * (y1c-y0c)) / det;
        const double tb = ((U[i2]-U[i0]) * (x1c-x0c) -
                           (U[i1]-U[i0]) * (x2c-x0c)) / det;
        const double tc = U[i0] - ta * x0c - tb * y0c;
        const double td = ((V[i1]-V[i0]) * (y2c-y0c) -
                           (V[i2]-V[i0]) * (y1c-y0c)) / det;
        const double te = ((V[i2]-V[i0]) * (x1c-x0c) -
                           (V[i1]-V[i0]) * (x2c-x0c)) / det;
        const double tf = V[i0] - td * x0c - te * y0c;
        // 三角形有向面积（canvas 域，符号任一——重心判定用同构符号）
        const double area2 =
            (x1c - x0c) * (y2c - y0c) - (x2c - x0c) * (y1c - y0c);
        const double inv_area = 1.0 / area2;

        for (int py = y0; py < y1; ++py) {
            std::uint8_t* dst_row = canvas_.data() +
                static_cast<std::size_t>(py) * width_ * 4;
            const double pcy = py + 0.5;
            for (int px = x0; px < x1; ++px) {
                const double pcx = px + 0.5;
                // output → canvas（屏姿态单应 / 仿射逆——ScreenMapper 按
                // 所属屏 rot_x/rot_y 分派；inv_map 在屏姿态时恒等占位）
                double cxp, cyp;
                if (di.screen_posed) {
                    canvas_geometry::homographyMapPoint(
                        di.screen_inv_h, pcx, pcy, &cxp, &cyp);
                } else {
                    cxp = ia * pcx + ib * pcy + ic;
                    cyp = id * pcx + ie * pcy + iff;
                }
                // 重心坐标判定（canvas 域，容差 1e-9 相对面积）
                const double w0 = ((x1c - cxp) * (y2c - cyp) -
                                   (x2c - cxp) * (y1c - cyp)) * inv_area;
                const double w1 = ((x2c - cxp) * (y0c - cyp) -
                                   (x0c - cxp) * (y2c - cyp)) * inv_area;
                const double w2 = 1.0 - w0 - w1;
                if (w0 < -1e-9 || w1 < -1e-9 || w2 < -1e-9)
                    continue; // 不在本三角形（另一三角形负责或出界）
                // canvas → frame 采样坐标（凸组合保证在帧矩形内）。
                // 【clamp-then-cast（审计 BUG-1）】ta..tf 由四点对解出，
                // 畸形 P 点可令 fx 超域——double 域先钳帧内再转 int。
                const double fx = ta * cxp + tb * cyp + tc;
                const double fy = td * cxp + te * cyp + tf;
                const int sx = static_cast<int>(std::clamp(
                    fx, 0.0, static_cast<double>(frame.width - 1)));
                const int sy = static_cast<int>(std::clamp(
                    fy, 0.0, static_cast<double>(frame.height - 1)));
                const std::uint8_t* s = frame.rgba +
                    static_cast<std::size_t>(sy) * frame.stride +
                    static_cast<std::size_t>(sx) * 4;
                // 色彩合成激活判定同 draw 顶部（drawQuadSampling 独立内核
                // ——corner pin/透视路径，di 直读）
                const bool cact = di.rgb_gain[0] != 1.0 ||
                                  di.rgb_gain[1] != 1.0 ||
                                  di.rgb_gain[2] != 1.0 || di.gamma != 1.0;
                blendPixel(dst_row, px, s, clip_a,
                           cact ? di.rgb_gain : nullptr,
                           std::clamp(di.gamma, 0.1, 4.0), key);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// blendPixel —— 单像素 alpha 混合（三路径单源；语义与历史内联逐位一致）
// ---------------------------------------------------------------------------
void SoftRenderer::blendPixel(std::uint8_t* dst_row, int px,
                              const std::uint8_t* s,
                              std::uint32_t clip_a,
                              const double* rgb_gain,
                              double gamma,
                              const KeyPx* key) noexcept {
    std::uint8_t* d = dst_row + static_cast<std::size_t>(px) * 4;
    std::uint8_t r = s[0], g = s[1], b = s[2];
    // 抠像（2026-12-06 片段级，可选）：在【原始采样色】上算与目标色的
    // 距离 → alpha 因子（≤min 全透 / ≥max 全不透 / 之间线性羽化）。
    // 判据在增益前——目标色按素材原色取（增益/溢色是用户后调，不应
    // 影响选区稳定性）。未激活零开销直通。
    double kf = 1.0;
    if (key != nullptr) {
        const double sr = static_cast<double>(s[0]) / 255.0;
        const double sg = static_cast<double>(s[1]) / 255.0;
        const double sb = static_cast<double>(s[2]) / 255.0;
        double dist;
        if (key->mode == 2) {
            // 色度抠像：归一化色度 (r,g,b)/(r+g+b) 欧氏距离——色度坐标
            // 与亮度无关（同色相/饱和度比在任意亮度下恒同——绿幕光照
            // 不均不破选区）。近黑像素（max<0.04 或 sum≈0）与黑目标色
            // 无色度意义：判远不抠（前景暗部细节保全）。
            const double sum = sr + sg + sb;
            const double mx =
                (std::max)(sr, (std::max)(sg, sb));
            const double tsum =
                key->color[0] + key->color[1] + key->color[2];
            if (mx < 0.04 || sum <= 1e-6 || tsum <= 1e-6) {
                dist = 2.0; // 必 > max（≤1）→ 外圈全不透
            } else {
                const double inv = 1.0 / sum;
                const double dr = sr * inv - key->color[0] / tsum;
                const double dg = sg * inv - key->color[1] / tsum;
                const double db = sb * inv - key->color[2] / tsum;
                dist = std::sqrt(dr * dr + dg * dg + db * db);
            }
        } else {
            // 选择性抠色：全 RGB 空间欧氏距离，/√3 归一到 [0,1]
            const double dr = sr - key->color[0];
            const double dg = sg - key->color[1];
            const double db = sb - key->color[2];
            dist = std::sqrt((dr * dr + dg * dg + db * db) / 3.0);
        }
        if (dist <= key->min) {
            kf = 0.0;                       // 内圈：全透
        } else if (dist < key->max) {
            kf = (dist - key->min) / (key->max - key->min); // 羽化带
        }
        // 反选（invert）：选区翻转——保留目标色近邻、抠除其余；羽化带
        // 同步反向（kf=0→1、kf=1→0）。近黑地板 dist=2 同样被翻转 =
        // 近黑像素变全透（反选黑目标时符合"保留选中色"语义）。
        if (key->invert) kf = 1.0 - kf;
        // 溢色抑制（仅色度模式、残存像素）：把采样色度沿目标色度方向的
        // 分量去除（向亮度收敛）——绿幕抠像边缘绿边的主要手段。溢色改
        // 的是混合用颜色，不影响上面已定的选区（kf）。
        if (key->spill && key->mode == 2 && kf > 0.0) {
            const double ys = 0.299 * sr + 0.587 * sg + 0.114 * sb;
            const double yt = 0.299 * key->color[0] +
                              0.587 * key->color[1] +
                              0.114 * key->color[2];
            const double tu = key->color[2] - yt;
            const double tv = key->color[0] - yt;
            const double su = sb - ys, sv = sr - ys;
            const double t2 = tu * tu + tv * tv;
            if (t2 > 1e-12) {
                const double dot = su * tu + sv * tv;
                if (dot > 0.0) {
                    const double k = dot / t2;
                    const double nu = su - k * tu; // 去目标色度分量
                    const double nv = sv - k * tv;
                    const double nr = ys + nv;
                    const double nb = ys + nu;
                    const double ng =
                        (ys - 0.299 * nr - 0.114 * nb) / 0.587;
                    r = static_cast<std::uint8_t>(
                        std::clamp(nr * 255.0 + 0.5, 0.0, 255.0));
                    g = static_cast<std::uint8_t>(
                        std::clamp(ng * 255.0 + 0.5, 0.0, 255.0));
                    b = static_cast<std::uint8_t>(
                        std::clamp(nb * 255.0 + 0.5, 0.0, 255.0));
                }
            }
        }
    }
    // 色彩合成（2026-11-20 片段级，可选）：采样 RGB 先逐通道乘线性增益
    //（[0,2]），gamma≠1.0 时再 pow(c, 1/γ)；全程钳 [0,1]→[0,255]。
    // 未激活（rgb_gain==nullptr）零开销直通——历史行为逐位一致。
    if (rgb_gain != nullptr) {
        auto adj = [&](std::uint8_t v, double gain) -> std::uint8_t {
            double x = (static_cast<double>(v) / 255.0) * gain;
            if (gamma != 1.0) {
                x = std::clamp(x, 0.0, 1.0);
                x = std::pow(x, 1.0 / gamma);
            }
            return static_cast<std::uint8_t>(
                std::clamp(x * 255.0 + 0.5, 0.0, 255.0));
        };
        // 增益消费【当前值】（spill 开时 = 溢色抑制后的颜色——溢色属 key
        // 域先于增益；spill 关时 r==s[0]，与历史路径逐位一致）
        r = adj(r, rgb_gain[0]);
        g = adj(g, rgb_gain[1]);
        b = adj(b, rgb_gain[2]);
    }
    // 遮罩预览（调阈值用）：输出白 × key alpha——选区形状一目了然
    if (key != nullptr && key->view_mask) { r = 255; g = 255; b = 255; }
    // alpha = 像素 alpha × clip opacity（精确 ÷255 四舍五入；
    // 不能用 >>8 近似——255*255>>8=254，全不透明像素误入混合
    // 分支造成每帧 1/255 亮度衰减，纯色帧合成会肉眼可见变暗）
    std::uint32_t a =
        (static_cast<std::uint32_t>(s[3]) * clip_a + 127) / 255;
    // key 因子（2026-12-06）：选区内压 alpha——内圈全透 / 羽化带线性
    if (kf < 1.0) a = static_cast<std::uint32_t>(a * kf + 0.5);
    if (a == 0)   return;              // 全透明：保持目标像素
    if (a >= 255) {                    // 不透明：直接覆盖
        d[0] = r; d[1] = g; d[2] = b; d[3] = 255;
        return;
    }
    // 半透明：out = src*a + dst*(1-a)（四通道，+127 四舍五入）
    const std::uint32_t ia = 255 - a;
    d[0] = static_cast<std::uint8_t>((r * a + d[0] * ia + 127) / 255);
    d[1] = static_cast<std::uint8_t>((g * a + d[1] * ia + 127) / 255);
    d[2] = static_cast<std::uint8_t>((b * a + d[2] * ia + 127) / 255);
    d[3] = static_cast<std::uint8_t>(a + (d[3] * ia + 127) / 255);
}

} // namespace ms
