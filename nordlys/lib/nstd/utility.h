#pragma once
#include "types.h"

namespace nstd {

template <class T, T v> struct integral_constant {
    static constexpr T value = v;
    constexpr operator T() const { return v; }
};
using true_type = integral_constant<bool, true>;
using false_type = integral_constant<bool, false>;

template <class T> struct remove_reference { using type = T; };
template <class T> struct remove_reference<T&> { using type = T; };
template <class T> struct remove_reference<T&&> { using type = T; };
template <class T> using remove_reference_t = typename remove_reference<T>::type;

template <class T> struct remove_cv { using type = T; };
template <class T> struct remove_cv<const T> { using type = T; };
template <class T> struct remove_cv<volatile T> { using type = T; };
template <class T> struct remove_cv<const volatile T> { using type = T; };
template <class T> using remove_cvref_t = typename remove_cv<remove_reference_t<T>>::type;

template <class A, class B> struct is_same : false_type {};
template <class A> struct is_same<A, A> : true_type {};
template <class A, class B> inline constexpr bool is_same_v = is_same<A, B>::value;

template <bool B, class T = void> struct enable_if {};
template <class T> struct enable_if<true, T> { using type = T; };
template <bool B, class T = void> using enable_if_t = typename enable_if<B, T>::type;

template <bool B, class T, class F> struct conditional { using type = T; };
template <class T, class F> struct conditional<false, T, F> { using type = F; };
template <bool B, class T, class F> using conditional_t = typename conditional<B, T, F>::type;

template <class T> inline constexpr bool is_trivially_copyable_v = __is_trivially_copyable(T);
template <class T> inline constexpr bool is_trivially_destructible_v = __is_trivially_destructible(T);
template <class T> inline constexpr bool is_integral_v = __is_integral(T);
template <class T> inline constexpr bool is_signed_v = __is_signed(T);
template <class T> inline constexpr bool is_pointer_v = __is_pointer(T);
template <class T> inline constexpr bool is_enum_v = __is_enum(T);

template <class T> constexpr remove_reference_t<T>&& move(T&& t) noexcept {
    return static_cast<remove_reference_t<T>&&>(t);
}
template <class T> constexpr T&& forward(remove_reference_t<T>& t) noexcept { return static_cast<T&&>(t); }
template <class T> constexpr T&& forward(remove_reference_t<T>&& t) noexcept { return static_cast<T&&>(t); }

template <class T> constexpr void swap(T& a, T& b) noexcept {
    T tmp = move(a);
    a = move(b);
    b = move(tmp);
}
template <class T, class U = T> constexpr T exchange(T& obj, U&& nv) {
    T old = move(obj);
    obj = forward<U>(nv);
    return old;
}
template <class T> constexpr const T& min(const T& a, const T& b) { return b < a ? b : a; }
template <class T> constexpr const T& max(const T& a, const T& b) { return a < b ? b : a; }
template <class T> constexpr const T& clamp(const T& v, const T& lo, const T& hi) {
    return v < lo ? lo : (hi < v ? hi : v);
}
template <class T> constexpr T abs(T v) { return v < 0 ? -v : v; }

template <class A, class B> struct Pair {
    A first;
    B second;
};

// Simple introsort-free sort (heap sort + insertion sort for small ranges).
template <class T, class Less> void insertion_sort(T* a, usize n, Less less) {
    for (usize i = 1; i < n; i++) {
        T v = move(a[i]);
        usize j = i;
        while (j > 0 && less(v, a[j - 1])) {
            a[j] = move(a[j - 1]);
            j--;
        }
        a[j] = move(v);
    }
}
template <class T, class Less> void sift_down(T* a, usize start, usize n, Less less) {
    usize root = start;
    while (2 * root + 1 < n) {
        usize child = 2 * root + 1;
        if (child + 1 < n && less(a[child], a[child + 1])) child++;
        if (!less(a[root], a[child])) return;
        swap(a[root], a[child]);
        root = child;
    }
}
template <class T, class Less> void sort(T* a, usize n, Less less) {
    if (n < 24) return insertion_sort(a, n, less);
    for (usize s = n / 2; s-- > 0;) sift_down(a, s, n, less);
    for (usize end = n - 1; end > 0; end--) {
        swap(a[0], a[end]);
        sift_down(a, 0, end, less);
    }
}
template <class T> void sort(T* a, usize n) {
    sort(a, n, [](const T& x, const T& y) { return x < y; });
}

}  // namespace nstd
