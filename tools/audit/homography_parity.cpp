// ============================================================================
//  homography_parity.cpp —— solveHomography 双实现对拍（审计 RED-3a）
//
//  背景：编辑器 Canvas3DGl::solveHomography（h[8] 输出，h8 隐含 1）与
//  MediaCore 唯一真相 CanvasGeometry::solveHomography（h9[9] 输出，
//  h9[8]=1 显式）是同一数学的重复实现。删除 Canvas3DGl 副本前，本程序
//  用随机四点对拍两版输出逐位相等 + 共线四点双方同返 false。
//
//  独立编译（MSVC）：
//    cl /std:c++17 /EHsc /O2 tools/audit/homography_parity.cpp ^
//       /I src/Common/MediaCore /Fe:homography_parity.exe
//  退出码 0 = 对拍全绿（副本可删）；非 0 = 有分歧（禁止删）。
// ============================================================================
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "model/CanvasGeometry.hpp" // ms::canvas_geometry::solveHomography（h9[9]）


// ---- 副本 A：Canvas3DGl::solveHomography（删除前的逐字拷贝，h[8] 形态）----
static bool solveHomography_h8(const double dst[8], double h[8]) {
    double A[8][9] = {};
    static constexpr double kUv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i = 0; i < 4; ++i) {
        const double u = kUv[i][0], v = kUv[i][1];
        const double x = dst[i * 2 + 0], y = dst[i * 2 + 1];
        double* r1   = A[i * 2 + 0];
        r1[0] = u;     r1[1] = v;     r1[2] = 1.0;
        r1[6] = -x * u; r1[7] = -x * v; r1[8] = x;
        double* r2   = A[i * 2 + 1];
        r2[3] = u;     r2[4] = v;     r2[5] = 1.0;
        r2[6] = -y * u; r2[7] = -y * v; r2[8] = y;
    }
    for (int col = 0; col < 8; ++col) {
        int    piv  = col;
        double best = std::fabs(A[col][col]);
        for (int r = col + 1; r < 8; ++r) {
            const double a = std::fabs(A[r][col]);
            if (a > best) { best = a; piv = r; }
        }
        if (best < 1e-12) return false;
        if (piv != col) {
            for (int c = col; c <= 8; ++c) std::swap(A[col][c], A[piv][c]);
        }
        for (int r = col + 1; r < 8; ++r) {
            const double f = A[r][col] / A[col][col];
            if (f == 0.0) continue;
            for (int c = col; c <= 8; ++c) A[r][c] -= f * A[col][c];
        }
    }
    for (int r = 7; r >= 0; --r) {
        double s = A[r][8];
        for (int c = r + 1; c < 8; ++c) s -= A[r][c] * h[c];
        h[r] = s / A[r][r];
        if (!std::isfinite(h[r])) return false;
    }
    return true;
}

int main() {
    // 1) 随机非退化四点：两版 h[0..7] 逐位相等
    unsigned seed = 20261207u;
    int    bits_equal = 0;
    int    tested     = 0;
    int    rejected   = 0;
    for (int trial = 0; trial < 10000; ++trial) {
        double dst[8];
        for (int i = 0; i < 8; ++i)
            dst[i] = (std::rand() % 2000001 - 1000000) / 1000.0; // [-1000,1000]
        double ha[8] = {}, hb[9] = {};
        const bool oa = solveHomography_h8(dst, ha);
        const bool ob = ms::canvas_geometry::solveHomography(dst, hb);
        if (oa != ob) {
            std::printf("FAIL: accept mismatch at case %d (A=%d B=%d)\n",
                        tested, (int)oa, (int)ob);
            return 1;
        }
        if (!oa) { ++rejected; continue; }
        for (int i = 0; i < 8; ++i) {
            if (std::memcmp(&hb[i], &ha[i], sizeof(double)) != 0) {
                std::printf("FAIL: h[%d] bitwise mismatch at case %d\n",
                            i, tested);
                return 1;
            }
        }
        ++bits_equal;
        ++tested;
    }
    std::printf("random cases: %d bitwise-equal, %d rejected-by-both\n",
                bits_equal, rejected);

    // 2) 共线四点：双方同返 false
    {
        const double collinear[8] = {0, 0, 1, 0, 2, 0, 3, 0};
        double ha[8] = {}, hb[9] = {};
        const bool oa = solveHomography_h8(collinear, ha);
        const bool ob = ms::canvas_geometry::solveHomography(collinear, hb);
        if (oa || ob) {
            std::printf("FAIL: collinear case accepted (A=%d B=%d)\n",
                        (int)oa, (int)ob);
            return 1;
        }
        std::printf("collinear case: both reject\n");
    }

    // 3) 位姿语义抽检：单位方映射回 dst 角点（两版同查）
    {
        const double dst[8] = {10, 20, 110, 25, 108, 122, 8, 118};
        for (int ver = 0; ver < 2; ++ver) {
            double h[9] = {};
            if (ver == 0) {
                if (!solveHomography_h8(dst, h)) { std::printf("FAIL\n"); return 1; }
            } else {
                if (!ms::canvas_geometry::solveHomography(dst, h)) {
                    std::printf("FAIL\n"); return 1;
                }
            }
            static const double U[4] = {0, 1, 1, 0};
            static const double V[4] = {0, 0, 1, 1};
            for (int i = 0; i < 4; ++i) {
                const double w = h[6] * U[i] + h[7] * V[i] + 1.0;
                const double x = (h[0] * U[i] + h[1] * V[i] + h[2]) / w;
                const double y = (h[3] * U[i] + h[4] * V[i] + h[5]) / w;
                if (std::fabs(x - dst[i * 2]) > 1e-6 ||
                    std::fabs(y - dst[i * 2 + 1]) > 1e-6) {
                    std::printf("FAIL: corner %d roundtrip (%.9f,%.9f)\n",
                                i, x, y);
                    return 1;
                }
            }
        }
        std::printf("roundtrip corners: both hit dst\n");
    }

    std::printf("homography parity: ALL GREEN\n");
    return 0;
}
