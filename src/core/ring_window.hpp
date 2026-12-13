#pragma once

/// @file
/// @brief Fixed-capacity ring buffer for rolling time windows.

#include <array>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <type_traits>

namespace slipstream::core {

/// @brief What happens when a push arrives and the window is already at capacity.
///
/// Overflow is an input condition (a burst of data, a long window), not a caller bug, so every
/// policy is defined behaviour in every build.
enum class OverflowPolicy : std::uint8_t {
    Reject,       ///< push() returns false and changes nothing; the caller decides what to do.
    EvictOldest,  ///< The oldest element is dropped to make room; push() returns true.
    Abort,        ///< std::abort(), in every build: overflow is a capacity-planning bug.
};

/// @brief Fixed-capacity FIFO ring buffer: push at the back, read and pop at the front.
///
/// Backs the rolling VWAP window (and later the participation window). It knows nothing about
/// time or prices: what to evict, and when, is the owner's job.
///
/// Storage is inline, so constructing one allocates nothing, and copying copies the elements.
///
/// Preconditions (asserted; undefined in release, like std containers): front() and pop_front()
/// need a non-empty window. A correct caller checks empty() first.
///
/// @tparam T        Element type. Default-constructible (the storage is a std::array) and
///                  nothrow copy-assignable (push() is noexcept).
/// @tparam Capacity Maximum element count; must be a power of two.
/// @tparam Policy   Behaviour on push when full.
template <class T, std::size_t Capacity, OverflowPolicy Policy>
class RingWindow {
    static_assert(Capacity > 0 && std::has_single_bit(Capacity),
                  "Capacity must be a power of two so index wrap is a mask");
    static_assert(std::is_nothrow_copy_assignable_v<T>, "push() is noexcept");

public:
    static constexpr std::size_t kCapacity = Capacity;  ///< Maximum element count.
    static constexpr OverflowPolicy kPolicy = Policy;   ///< Overflow behavior.

    /// @brief Number of elements currently held.
    [[nodiscard]] constexpr std::size_t size() const noexcept { return m_size; }
    /// @brief True if the window holds no elements.
    [[nodiscard]] constexpr bool empty() const noexcept { return m_size == 0; }
    /// @brief True if the window holds kCapacity elements (the next push overflows).
    [[nodiscard]] constexpr bool full() const noexcept { return m_size == Capacity; }

    /// @brief The oldest element.
    /// @pre !empty()
    [[nodiscard]] constexpr const T& front() const noexcept;

    /// @brief Removes the oldest element.
    /// @pre !empty()
    constexpr void pop_front() noexcept;

    /// @brief Appends @p value as the newest element.
    /// @return true if @p value was stored. false only under OverflowPolicy::Reject with the
    ///   window full, in which case nothing changed. (Abort never returns when full.)
    [[nodiscard]] constexpr bool push(const T& value) noexcept;

private:
    static constexpr std::size_t kMask = Capacity - 1;

    std::array<T, Capacity> m_slots{};  ///< Element storage.
    std::size_t m_head = 0;             ///< Index of the oldest element.
    std::size_t m_size = 0;             ///< Number of elements held.
};

template <class T, std::size_t Capacity, OverflowPolicy Policy>
constexpr const T& RingWindow<T, Capacity, Policy>::front() const noexcept {
    assert(!empty() && "Cannot call front on an empty RingWindow");
    return m_slots[m_head];
}

template <class T, std::size_t Capacity, OverflowPolicy Policy>
constexpr void RingWindow<T, Capacity, Policy>::pop_front() noexcept {
    assert(!empty() && "Cannot call pop_front on an empty RingWindow");
    m_head = (m_head + 1) & kMask;
    --m_size;
}

template <class T, std::size_t Capacity, OverflowPolicy Policy>
constexpr bool RingWindow<T, Capacity, Policy>::push(const T& value) noexcept {
    if (full()) {
        if constexpr (Policy == OverflowPolicy::Reject) {
            return false;
        } else if constexpr (Policy == OverflowPolicy::EvictOldest) {
            pop_front();
        } else {
            static_assert(Policy == OverflowPolicy::Abort, "unhandled OverflowPolicy");
            std::abort();
        }
    }

    m_slots[(m_head + m_size) & kMask] = value;
    ++m_size;
    return true;
}

}  // namespace slipstream::core
