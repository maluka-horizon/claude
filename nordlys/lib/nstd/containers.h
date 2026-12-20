// Containers for freestanding code. Allocation goes through the global
// operator new/delete supplied by the environment (kernel heap or libc malloc).
// Allocation failure is reported by return values rather than exceptions.
#pragma once
#include "types.h"
#include "utility.h"

extern "C" {
void* memcpy(void*, const void*, size_t);
void* memmove(void*, const void*, size_t);
void* memset(void*, int, size_t);
int memcmp(const void*, const void*, size_t);
size_t strlen(const char*);
}

namespace nstd {

template <class T> class Vector {
public:
    Vector() = default;
    Vector(const Vector& o) { *this = o; }
    Vector(Vector&& o) noexcept : data_(o.data_), size_(o.size_), cap_(o.cap_) {
        o.data_ = nullptr;
        o.size_ = o.cap_ = 0;
    }
    ~Vector() {
        clear();
        ::operator delete(data_);
    }
    Vector& operator=(const Vector& o) {
        if (this == &o) return *this;
        clear();
        if (!reserve(o.size_)) return *this;
        for (usize i = 0; i < o.size_; i++) new (&data_[i]) T(o.data_[i]);
        size_ = o.size_;
        return *this;
    }
    Vector& operator=(Vector&& o) noexcept {
        if (this == &o) return *this;
        clear();
        ::operator delete(data_);
        data_ = o.data_;
        size_ = o.size_;
        cap_ = o.cap_;
        o.data_ = nullptr;
        o.size_ = o.cap_ = 0;
        return *this;
    }

    bool reserve(usize n) {
        if (n <= cap_) return true;
        usize nc = cap_ ? cap_ * 2 : 4;
        if (nc < n) nc = n;
        T* nd = static_cast<T*>(::operator new(nc * sizeof(T)));
        if (!nd) return false;
        for (usize i = 0; i < size_; i++) {
            new (&nd[i]) T(move(data_[i]));
            data_[i].~T();
        }
        ::operator delete(data_);
        data_ = nd;
        cap_ = nc;
        return true;
    }
    bool resize(usize n) {
        if (n < size_) {
            for (usize i = n; i < size_; i++) data_[i].~T();
            size_ = n;
            return true;
        }
        if (!reserve(n)) return false;
        for (usize i = size_; i < n; i++) new (&data_[i]) T();
        size_ = n;
        return true;
    }
    bool push_back(const T& v) {
        if (size_ == cap_ && !reserve(size_ + 1)) return false;
        new (&data_[size_++]) T(v);
        return true;
    }
    bool push_back(T&& v) {
        if (size_ == cap_ && !reserve(size_ + 1)) return false;
        new (&data_[size_++]) T(move(v));
        return true;
    }
    template <class... A> T* emplace_back(A&&... a) {
        if (size_ == cap_ && !reserve(size_ + 1)) return nullptr;
        return new (&data_[size_++]) T(forward<A>(a)...);
    }
    bool insert(usize idx, T v) {
        if (idx > size_) idx = size_;
        if (size_ == cap_ && !reserve(size_ + 1)) return false;
        if (idx == size_) {
            new (&data_[size_++]) T(move(v));
            return true;
        }
        new (&data_[size_]) T(move(data_[size_ - 1]));
        for (usize i = size_ - 1; i > idx; i--) data_[i] = move(data_[i - 1]);
        data_[idx] = move(v);
        size_++;
        return true;
    }
    void erase(usize idx) {
        if (idx >= size_) return;
        for (usize i = idx; i + 1 < size_; i++) data_[i] = move(data_[i + 1]);
        data_[--size_].~T();
    }
    template <class Pred> usize remove_if(Pred p) {
        usize w = 0, removed = 0;
        for (usize r = 0; r < size_; r++) {
            if (p(data_[r])) {
                removed++;
                continue;
            }
            if (w != r) data_[w] = move(data_[r]);
            w++;
        }
        for (usize i = w; i < size_; i++) data_[i].~T();
        size_ = w;
        return removed;
    }
    void pop_back() {
        if (size_) data_[--size_].~T();
    }
    void clear() {
        for (usize i = 0; i < size_; i++) data_[i].~T();
        size_ = 0;
    }
    T* release_data() {
        T* d = data_;
        data_ = nullptr;
        size_ = cap_ = 0;
        return d;
    }

    T& operator[](usize i) { return data_[i]; }
    const T& operator[](usize i) const { return data_[i]; }
    T& back() { return data_[size_ - 1]; }
    const T& back() const { return data_[size_ - 1]; }
    T& front() { return data_[0]; }
    T* data() { return data_; }
    const T* data() const { return data_; }
    usize size() const { return size_; }
    usize capacity() const { return cap_; }
    bool empty() const { return size_ == 0; }
    T* begin() { return data_; }
    T* end() { return data_ + size_; }
    const T* begin() const { return data_; }
    const T* end() const { return data_ + size_; }

private:
    T* data_ = nullptr;
    usize size_ = 0;
    usize cap_ = 0;
};

class StringView {
public:
    constexpr StringView() = default;
    constexpr StringView(const char* s, usize n) : s_(s), n_(n) {}
    StringView(const char* s) : s_(s), n_(s ? strlen(s) : 0) {}
    constexpr const char* data() const { return s_; }
    constexpr usize size() const { return n_; }
    constexpr bool empty() const { return n_ == 0; }
    constexpr char operator[](usize i) const { return s_[i]; }
    constexpr const char* begin() const { return s_; }
    constexpr const char* end() const { return s_ + n_; }
    bool operator==(StringView o) const { return n_ == o.n_ && (n_ == 0 || memcmp(s_, o.s_, n_) == 0); }
    bool operator!=(StringView o) const { return !(*this == o); }
    bool starts_with(StringView p) const { return n_ >= p.n_ && memcmp(s_, p.s_, p.n_) == 0; }
    bool ends_with(StringView p) const { return n_ >= p.n_ && memcmp(s_ + n_ - p.n_, p.s_, p.n_) == 0; }
    StringView substr(usize pos, usize len = (usize)-1) const {
        if (pos > n_) pos = n_;
        if (len > n_ - pos) len = n_ - pos;
        return {s_ + pos, len};
    }
    isize find(char c, usize from = 0) const {
        for (usize i = from; i < n_; i++)
            if (s_[i] == c) return (isize)i;
        return -1;
    }
    isize rfind(char c) const {
        for (usize i = n_; i-- > 0;)
            if (s_[i] == c) return (isize)i;
        return -1;
    }
    isize find(StringView p, usize from = 0) const {
        if (p.n_ == 0) return (isize)from;
        for (usize i = from; i + p.n_ <= n_; i++)
            if (memcmp(s_ + i, p.s_, p.n_) == 0) return (isize)i;
        return -1;
    }
    StringView trim() const {
        usize a = 0, b = n_;
        while (a < b && (s_[a] == ' ' || s_[a] == '\t' || s_[a] == '\n' || s_[a] == '\r')) a++;
        while (b > a && (s_[b - 1] == ' ' || s_[b - 1] == '\t' || s_[b - 1] == '\n' || s_[b - 1] == '\r')) b--;
        return {s_ + a, b - a};
    }
    // Parse unsigned decimal (or 0x-prefixed hex). Returns false on garbage.
    bool to_u64(u64& out) const {
        if (n_ == 0) return false;
        u64 v = 0;
        usize i = 0;
        u32 base = 10;
        if (n_ > 2 && s_[0] == '0' && (s_[1] == 'x' || s_[1] == 'X')) {
            base = 16;
            i = 2;
        }
        for (; i < n_; i++) {
            char c = s_[i];
            u32 d;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (base == 16 && c >= 'a' && c <= 'f') d = c - 'a' + 10;
            else if (base == 16 && c >= 'A' && c <= 'F') d = c - 'A' + 10;
            else return false;
            v = v * base + d;
        }
        out = v;
        return true;
    }

private:
    const char* s_ = nullptr;
    usize n_ = 0;
};

class String {
public:
    String() = default;
    String(StringView v) { assign(v); }
    String(const char* s) { assign(StringView(s)); }
    String(const char* s, usize n) { assign(StringView(s, n)); }
    String(const String& o) { assign(o.view()); }
    String(String&& o) noexcept : p_(o.p_), n_(o.n_), cap_(o.cap_) {
        o.p_ = nullptr;
        o.n_ = o.cap_ = 0;
    }
    ~String() { ::operator delete(p_); }
    String& operator=(const String& o) {
        if (this != &o) assign(o.view());
        return *this;
    }
    String& operator=(String&& o) noexcept {
        if (this != &o) {
            ::operator delete(p_);
            p_ = o.p_;
            n_ = o.n_;
            cap_ = o.cap_;
            o.p_ = nullptr;
            o.n_ = o.cap_ = 0;
        }
        return *this;
    }
    String& operator=(StringView v) {
        assign(v);
        return *this;
    }

    String& operator=(const char* c) {
        assign(StringView(c));
        return *this;
    }

    bool reserve(usize n) {
        if (n + 1 <= cap_) return true;
        usize nc = cap_ ? cap_ * 2 : 16;
        if (nc < n + 1) nc = n + 1;
        char* np = static_cast<char*>(::operator new(nc));
        if (!np) return false;
        if (p_) memcpy(np, p_, n_ + 1);
        else np[0] = 0;
        ::operator delete(p_);
        p_ = np;
        cap_ = nc;
        return true;
    }
    bool assign(StringView v) {
        n_ = 0;
        if (!reserve(v.size())) return false;
        if (v.size()) memcpy(p_, v.data(), v.size());
        n_ = v.size();
        p_[n_] = 0;
        return true;
    }
    bool append(StringView v) {
        if (!reserve(n_ + v.size())) return false;
        if (v.size()) memcpy(p_ + n_, v.data(), v.size());
        n_ += v.size();
        p_[n_] = 0;
        return true;
    }
    bool append(char c) { return append(StringView(&c, 1)); }
    String& operator+=(StringView v) {
        append(v);
        return *this;
    }
    String& operator+=(char c) {
        append(c);
        return *this;
    }
    void clear() {
        n_ = 0;
        if (p_) p_[0] = 0;
    }
    void truncate(usize n) {
        if (n < n_) {
            n_ = n;
            p_[n_] = 0;
        }
    }
    const char* c_str() const { return p_ ? p_ : ""; }
    char* data() { return p_; }
    usize size() const { return n_; }
    bool empty() const { return n_ == 0; }
    char operator[](usize i) const { return p_[i]; }
    char& operator[](usize i) { return p_[i]; }
    StringView view() const { return StringView(c_str(), n_); }
    operator StringView() const { return view(); }
    bool operator==(StringView o) const { return view() == o; }
    bool operator!=(StringView o) const { return view() != o; }
    bool operator==(const String& o) const { return view() == o.view(); }
    bool operator<(const String& o) const {
        usize m = n_ < o.n_ ? n_ : o.n_;
        int c = m ? memcmp(c_str(), o.c_str(), m) : 0;
        return c < 0 || (c == 0 && n_ < o.n_);
    }

private:
    char* p_ = nullptr;
    usize n_ = 0;
    usize cap_ = 0;
};

inline u64 hash_bytes(const void* p, usize n) {
    // FNV-1a 64
    const u8* b = static_cast<const u8*>(p);
    u64 h = 0xcbf29ce484222325ull;
    for (usize i = 0; i < n; i++) {
        h ^= b[i];
        h *= 0x100000001b3ull;
    }
    return h;
}
inline u64 hash_u64(u64 x) {
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ull;
    x ^= x >> 33;
    return x;
}
template <class K> struct Hash {
    u64 operator()(const K& k) const { return hash_u64((u64)k); }
};
template <> struct Hash<String> {
    u64 operator()(const String& k) const { return hash_bytes(k.c_str(), k.size()); }
    u64 operator()(const StringView& k) const { return hash_bytes(k.data(), k.size()); }
};
template <> struct Hash<StringView> {
    u64 operator()(const StringView& k) const { return hash_bytes(k.data(), k.size()); }
};

// Open addressing hash map with linear probing and tombstones.
template <class K, class V, class H = Hash<K>> class HashMap {
    enum : u8 { EMPTY = 0, FULL = 1, DEAD = 2 };
    struct Slot {
        u8 state;
        alignas(K) u8 kbuf[sizeof(K)];
        alignas(V) u8 vbuf[sizeof(V)];
        K& key() { return *reinterpret_cast<K*>(kbuf); }
        V& val() { return *reinterpret_cast<V*>(vbuf); }
    };

public:
    HashMap() = default;
    HashMap(const HashMap&) = delete;
    HashMap& operator=(const HashMap&) = delete;
    ~HashMap() {
        clear();
        ::operator delete(slots_);
    }
    usize size() const { return count_; }

    template <class KK> V* find(const KK& k) {
        if (!cap_) return nullptr;
        u64 h = H()(k);
        for (usize i = 0; i < cap_; i++) {
            Slot& s = slots_[(h + i) & (cap_ - 1)];
            if (s.state == EMPTY) return nullptr;
            if (s.state == FULL && s.key() == k) return &s.val();
        }
        return nullptr;
    }
    bool contains(const K& k) { return find(k) != nullptr; }
    V* insert(const K& k, V v) {
        if (V* e = find(k)) {
            *e = move(v);
            return e;
        }
        if ((count_ + dead_ + 1) * 4 >= cap_ * 3 && !rehash(cap_ ? (count_ * 4 >= cap_ * 2 ? cap_ * 2 : cap_) : 16))
            return nullptr;
        u64 h = H()(k);
        for (usize i = 0;; i++) {
            Slot& s = slots_[(h + i) & (cap_ - 1)];
            if (s.state != FULL) {
                if (s.state == DEAD) dead_--;
                s.state = FULL;
                new (s.kbuf) K(k);
                new (s.vbuf) V(move(v));
                count_++;
                return &s.val();
            }
        }
    }
    template <class KK> bool remove(const KK& k) {
        if (!cap_) return false;
        u64 h = H()(k);
        for (usize i = 0; i < cap_; i++) {
            Slot& s = slots_[(h + i) & (cap_ - 1)];
            if (s.state == EMPTY) return false;
            if (s.state == FULL && s.key() == k) {
                s.key().~K();
                s.val().~V();
                s.state = DEAD;
                count_--;
                dead_++;
                return true;
            }
        }
        return false;
    }
    void clear() {
        for (usize i = 0; i < cap_; i++) {
            if (slots_[i].state == FULL) {
                slots_[i].key().~K();
                slots_[i].val().~V();
            }
            slots_[i].state = EMPTY;
        }
        count_ = dead_ = 0;
    }
    template <class F> void for_each(F f) {
        for (usize i = 0; i < cap_; i++)
            if (slots_[i].state == FULL) f(slots_[i].key(), slots_[i].val());
    }

private:
    bool rehash(usize nc) {
        Slot* ns = static_cast<Slot*>(::operator new(nc * sizeof(Slot)));
        if (!ns) return false;
        for (usize i = 0; i < nc; i++) ns[i].state = EMPTY;
        Slot* old = slots_;
        usize oc = cap_;
        slots_ = ns;
        cap_ = nc;
        count_ = dead_ = 0;
        for (usize i = 0; i < oc; i++) {
            if (old[i].state != FULL) continue;
            u64 h = H()(old[i].key());
            for (usize j = 0;; j++) {
                Slot& s = slots_[(h + j) & (cap_ - 1)];
                if (s.state == EMPTY) {
                    s.state = FULL;
                    new (s.kbuf) K(move(old[i].key()));
                    new (s.vbuf) V(move(old[i].val()));
                    old[i].key().~K();
                    old[i].val().~V();
                    count_++;
                    break;
                }
            }
        }
        ::operator delete(old);
        return true;
    }
    Slot* slots_ = nullptr;
    usize cap_ = 0, count_ = 0, dead_ = 0;
};

// Intrusive doubly linked list.
struct ListNode {
    ListNode* prev = nullptr;
    ListNode* next = nullptr;
    bool linked() const { return next != nullptr; }
};

template <class T, ListNode T::*Member> class IntrusiveList {
public:
    IntrusiveList() { head_.prev = head_.next = &head_; }
    IntrusiveList(const IntrusiveList&) = delete;
    bool empty() const { return head_.next == &head_; }
    usize size() const { return count_; }
    void push_back(T* t) { insert_before(&head_, &(t->*Member)); }
    void push_front(T* t) { insert_before(head_.next, &(t->*Member)); }
    void remove(T* t) {
        ListNode* n = &(t->*Member);
        if (!n->next) return;
        n->prev->next = n->next;
        n->next->prev = n->prev;
        n->prev = n->next = nullptr;
        count_--;
    }
    T* front() const { return empty() ? nullptr : from_node(head_.next); }
    T* back() const { return empty() ? nullptr : from_node(head_.prev); }
    T* pop_front() {
        T* t = front();
        if (t) remove(t);
        return t;
    }
    T* next(T* t) const {
        ListNode* n = (t->*Member).next;
        return n == &head_ ? nullptr : from_node(n);
    }
    void insert_after(T* pos, T* t) { insert_before((pos->*Member).next, &(t->*Member)); }
    void insert_before_elem(T* pos, T* t) { insert_before(&(pos->*Member), &(t->*Member)); }
    template <class F> void for_each(F f) const {
        for (ListNode* n = head_.next; n != &head_;) {
            ListNode* nx = n->next;
            f(from_node(n));
            n = nx;
        }
    }

    struct Iterator {
        ListNode* n;
        const ListNode* head;
        T* operator*() const { return from_node(n); }
        Iterator& operator++() {
            n = n->next;
            return *this;
        }
        bool operator!=(const Iterator& o) const { return n != o.n; }
    };
    Iterator begin() const { return {head_.next, &head_}; }
    Iterator end() const { return {const_cast<ListNode*>(&head_), &head_}; }

    static T* from_node(ListNode* n) {
        // offsetof via member pointer
        const usize off = reinterpret_cast<usize>(&(static_cast<T*>(nullptr)->*Member));
        return reinterpret_cast<T*>(reinterpret_cast<u8*>(n) - off);
    }

private:
    void insert_before(ListNode* pos, ListNode* n) {
        n->next = pos;
        n->prev = pos->prev;
        pos->prev->next = n;
        pos->prev = n;
        count_++;
    }
    ListNode head_;
    usize count_ = 0;
};

template <class T> class UniquePtr {
public:
    UniquePtr() = default;
    explicit UniquePtr(T* p) : p_(p) {}
    UniquePtr(UniquePtr&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    UniquePtr(const UniquePtr&) = delete;
    ~UniquePtr() { delete p_; }
    UniquePtr& operator=(UniquePtr&& o) noexcept {
        if (this != &o) {
            delete p_;
            p_ = o.p_;
            o.p_ = nullptr;
        }
        return *this;
    }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    T& operator*() const { return *p_; }
    explicit operator bool() const { return p_ != nullptr; }
    T* release() { return exchange(p_, nullptr); }
    void reset(T* p = nullptr) {
        delete p_;
        p_ = p;
    }

private:
    T* p_ = nullptr;
};

// Intrusive reference counting.
class RefCounted {
public:
    void ref() const { __atomic_add_fetch(&refs_, 1, __ATOMIC_RELAXED); }
    // Takes a reference only if the object is still alive (refs > 0).
    bool try_ref() const {
        u32 r = __atomic_load_n(&refs_, __ATOMIC_RELAXED);
        while (r) {
            if (__atomic_compare_exchange_n(&refs_, &r, r + 1, true, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return true;
        }
        return false;
    }
    bool unref_no_delete() const { return __atomic_sub_fetch(&refs_, 1, __ATOMIC_ACQ_REL) == 0; }
    u32 refcount() const { return __atomic_load_n(&refs_, __ATOMIC_RELAXED); }

protected:
    RefCounted() = default;
    virtual ~RefCounted() = default;
    template <class T> friend class RefPtr;
    friend void unref_object(const RefCounted* o);

private:
    mutable u32 refs_ = 1;
};

inline void unref_object(const RefCounted* o) {
    if (o && o->unref_no_delete()) delete o;
}

template <class T> class RefPtr {
public:
    RefPtr() = default;
    RefPtr(decltype(nullptr)) {}
    // Adopts an existing reference.
    static RefPtr adopt(T* p) {
        RefPtr r;
        r.p_ = p;
        return r;
    }
    RefPtr(T* p) : p_(p) {
        if (p_) p_->ref();
    }
    RefPtr(const RefPtr& o) : p_(o.p_) {
        if (p_) p_->ref();
    }
    template <class U> RefPtr(const RefPtr<U>& o) : p_(o.get()) {
        if (p_) p_->ref();
    }
    RefPtr(RefPtr&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    ~RefPtr() { unref_object(p_); }
    RefPtr& operator=(const RefPtr& o) {
        if (o.p_) o.p_->ref();
        unref_object(p_);
        p_ = o.p_;
        return *this;
    }
    RefPtr& operator=(RefPtr&& o) noexcept {
        if (this != &o) {
            unref_object(p_);
            p_ = o.p_;
            o.p_ = nullptr;
        }
        return *this;
    }
    T* get() const { return p_; }
    T* operator->() const { return p_; }
    T& operator*() const { return *p_; }
    explicit operator bool() const { return p_ != nullptr; }
    bool operator==(const RefPtr& o) const { return p_ == o.p_; }
    bool operator!=(const RefPtr& o) const { return p_ != o.p_; }
    T* leak() { return exchange(p_, nullptr); }

private:
    T* p_ = nullptr;
};

template <class T, class... A> RefPtr<T> make_ref(A&&... a) {
    return RefPtr<T>::adopt(new T(forward<A>(a)...));
}

}  // namespace nstd
