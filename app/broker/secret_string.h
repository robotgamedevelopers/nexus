// nexus application, layer A7: SecretString, a string whose every byte is zeroed before its memory is given back.
//
// A secret copied into a std::string outlives its use: each copy, each reallocation and each temporary frees a block
// that still holds the secret's bytes, and a guard on a named local never sees those copies. SecretString closes that
// structurally:
//   - its heap storage comes from WipingAllocator, whose deallocate zeroes the whole block before freeing it, so a
//     reallocation, a copy's death or the string's own death never frees secret bytes;
//   - a short secret lives inside the object (the small-string buffer), not on the heap, so the destructor also zeroes
//     the object's own bytes, and a move zeroes the object moved from;
//   - it never converts to std::string: an API that needs text takes a std::string_view of it.
// Every secret the broker holds (vault values, passwords, tokens, JWTs, Authorization headers, request and response
// bodies, mail commands, the redactor's list, the HMAC key) is a SecretString from the moment it is read.
#pragma once

#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace nexus::app::broker {

// Zero `len` bytes at `ptr`. Out of line, through volatile stores, behind a compiler barrier: a store the optimiser
// may not drop even when the memory is about to be freed or go out of scope.
void secure_wipe(void* ptr, std::size_t len) noexcept;

template <class T>
struct WipingAllocator {
    using value_type = T;
    using is_always_equal = std::true_type;
    using propagate_on_container_move_assignment = std::true_type;

    WipingAllocator() noexcept = default;
    template <class U>
    WipingAllocator(const WipingAllocator<U>&) noexcept {}

    T* allocate(std::size_t n) { return std::allocator<T>{}.allocate(n); }
    void deallocate(T* p, std::size_t n) noexcept {
        secure_wipe(p, n * sizeof(T));
        std::allocator<T>{}.deallocate(p, n);
    }

    template <class U>
    bool operator==(const WipingAllocator<U>&) const noexcept { return true; }
    template <class U>
    bool operator!=(const WipingAllocator<U>&) const noexcept { return false; }
};

using WipingBasicString = std::basic_string<char, std::char_traits<char>, WipingAllocator<char>>;

class SecretString {
public:
    static constexpr std::size_t npos = std::string_view::npos;

    SecretString() noexcept { ::new (static_cast<void*>(&storage_)) Str(); }
    SecretString(const char* s) : SecretString(std::string_view(s)) {}
    explicit SecretString(std::string_view s) : SecretString() { str().append(s.data(), s.size()); }
    SecretString(const SecretString& o) : SecretString() { str().append(o.data(), o.size()); }
    SecretString(SecretString&& o) noexcept {
        ::new (static_cast<void*>(&storage_)) Str(std::move(o.str()));
        o.reset();
    }
    ~SecretString() { destroy(); }

    SecretString& operator=(const SecretString& o) {
        if (this != &o) assign(o.view());
        return *this;
    }
    SecretString& operator=(SecretString&& o) noexcept {
        if (this != &o) {
            destroy();
            ::new (static_cast<void*>(&storage_)) Str(std::move(o.str()));
            o.reset();
        }
        return *this;
    }
    SecretString& operator=(std::string_view s) { return assign(s); }
    SecretString& operator=(const char* s) { return assign(std::string_view(s)); }

    // Replace the contents: the old bytes (the whole capacity) are zeroed first.
    SecretString& assign(std::string_view s) {
        clear();
        str().append(s.data(), s.size());
        return *this;
    }
    SecretString& append(std::string_view s) {
        str().append(s.data(), s.size());
        return *this;
    }
    SecretString& append(std::size_t n, char c) {
        str().append(n, c);
        return *this;
    }
    SecretString& operator+=(std::string_view s) { return append(s); }
    SecretString& operator+=(char c) {
        str().push_back(c);
        return *this;
    }
    void push_back(char c) { str().push_back(c); }
    void pop_back() {
        Str& s = str();
        if (!s.empty()) {
            s.back() = '\0';
            s.pop_back();
        }
    }
    void reserve(std::size_t n) { str().reserve(n); }

    // Zero every byte of the buffer (all of its capacity, not only the used part), then make the string empty.
    void clear() noexcept {
        Str& s = str();
        secure_wipe(&s[0], s.capacity());
        s.clear();
    }

    const char* data() const noexcept { return str().data(); }
    const char* c_str() const noexcept { return str().c_str(); }
    std::size_t size() const noexcept { return str().size(); }
    std::size_t length() const noexcept { return str().size(); }
    std::size_t capacity() const noexcept { return str().capacity(); }
    bool empty() const noexcept { return str().empty(); }
    char operator[](std::size_t i) const noexcept { return str()[i]; }
    char back() const noexcept { return str().back(); }
    std::string_view view() const noexcept { return std::string_view(str().data(), str().size()); }
    operator std::string_view() const noexcept { return view(); }

    std::size_t find(std::string_view needle, std::size_t pos = 0) const noexcept { return view().find(needle, pos); }
    std::size_t find(char c, std::size_t pos = 0) const noexcept { return view().find(c, pos); }
    std::size_t rfind(std::string_view needle, std::size_t pos = npos) const noexcept {
        return view().rfind(needle, pos);
    }

    friend bool operator==(const SecretString& a, const SecretString& b) noexcept { return a.view() == b.view(); }
    friend bool operator==(const SecretString& a, std::string_view b) noexcept { return a.view() == b; }
    friend bool operator==(std::string_view a, const SecretString& b) noexcept { return a == b.view(); }
    friend bool operator==(const SecretString& a, const char* b) noexcept { return a.view() == std::string_view(b); }
    friend bool operator==(const char* a, const SecretString& b) noexcept { return std::string_view(a) == b.view(); }
    friend bool operator!=(const SecretString& a, const SecretString& b) noexcept { return !(a == b); }
    friend bool operator!=(const SecretString& a, std::string_view b) noexcept { return !(a == b); }
    friend bool operator!=(std::string_view a, const SecretString& b) noexcept { return !(a == b); }
    friend bool operator!=(const SecretString& a, const char* b) noexcept { return !(a == b); }
    friend bool operator!=(const char* a, const SecretString& b) noexcept { return !(a == b); }

private:
    using Str = WipingBasicString;

    Str& str() noexcept { return *std::launder(reinterpret_cast<Str*>(&storage_)); }
    const Str& str() const noexcept { return *std::launder(reinterpret_cast<const Str*>(&storage_)); }

    // Zero the contents, end the string (its heap block is zeroed again by WipingAllocator), then zero the object's own
    // bytes: a short string's characters, and anything a growth from the inline buffer left behind in it.
    void destroy() noexcept {
        clear();
        str().~Str();
        secure_wipe(&storage_, sizeof(storage_));
    }
    void reset() noexcept {
        destroy();
        ::new (static_cast<void*>(&storage_)) Str();
    }

    alignas(Str) unsigned char storage_[sizeof(Str)];
};

// One SecretString holding the parts in order, allocated once at its final size (no intermediate copies).
SecretString secret_concat(std::initializer_list<std::string_view> parts);

}  // namespace nexus::app::broker
