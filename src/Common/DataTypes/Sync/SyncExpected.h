//
// Created by WuBin on 2026/12/10.
// Result 轻量模板（std::expected 的 C++17 替代）。
//
// 工程约束（owner 拍板）：DataTypes 是被全部下游插件链接的 ABI 敏感共享库，
// 现行编译标准 C++17 且禁止提升（MSVC 14.41 下 C++23 才有 std::expected），
// 故在 syncv2 命名空间内自写极小 Result——语义对齐设计规范中 std::expected
// 的用法（unexpected(e) / has_value() / error() / operator bool），
// 只用 C++17 特性，不包含 <expected>。
//
// 命名为 expected/unexpected 而非 Result：调用点与设计规范伪代码逐字对齐，
// 将来若工程整体升级 C++23，仅需在本头文件顶部加一行 using 转发即可切换。
//
#pragma once

#include <utility>

namespace NodeDataTypes {
namespace syncv2 {

/// 错误值包装（使用子集对齐 std::unexpected，CTAD 推导 E）
template <class E>
class unexpected {
public:
    constexpr explicit unexpected(E e) : m_error(std::move(e)) {}
    constexpr const E& error() const noexcept { return m_error; }
private:
    E m_error;
};

/// 期望值（使用子集对齐 std::expected；T/E 限小对象，双成员存储换取
/// 对任意可默认构造 T 的平凡安全，避免 union 的特殊成员函数复杂性）
template <class T, class E>
class expected {
public:
    constexpr expected(T v) : m_has(true), m_value(std::move(v)) {}
    constexpr expected(unexpected<E> u) : m_has(false), m_error(u.error()) {}
    constexpr bool has_value() const noexcept { return m_has; }
    constexpr explicit operator bool() const noexcept { return m_has; }
    constexpr T&       value()        { return m_value; }
    constexpr const T& value()  const { return m_value; }
    constexpr const E& error()  const { return m_error; }
private:
    bool m_has;
    T    m_value{};
    E    m_error{};
};

/// void 特化：成功态不携带值（如 applyPlay 重试状态机的返回）
template <class E>
class expected<void, E> {
public:
    constexpr expected() = default;
    constexpr expected(unexpected<E> u) : m_has(false), m_error(u.error()) {}
    constexpr bool has_value() const noexcept { return m_has; }
    constexpr explicit operator bool() const noexcept { return m_has; }
    constexpr void value() const noexcept {}
    constexpr const E& error() const noexcept { return m_error; }
private:
    bool m_has = true;
    E    m_error{};
};

} // namespace syncv2
} // namespace NodeDataTypes
