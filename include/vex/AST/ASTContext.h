
#pragma once
// ============================================================================
// vex/AST/ASTContext.h
//
// Owns all AST node memory through an arena allocator.
//
// Nodes are allocated in the arena and remain alive until ASTContext is
// destroyed. Non-trivial node destructors are executed in reverse allocation
// order before the arena releases its memory.
//
// This is important because AST nodes contain std::vector, std::string,
// and other members that own memory outside the arena.
// ============================================================================

#include "vex/AST/ASTNode.h"
#include "vex/Lexer/Token.h"
#include <deque>

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace vex {

// ============================================================================
// ArenaAllocator
// ============================================================================

class ArenaAllocator {
public:
    explicit ArenaAllocator(size_t blockSize = 1024 * 1024)
        : blockSize_(blockSize) {
        allocNewBlock();
    }

    ~ArenaAllocator() {
        for (auto* block : blocks_)
            ::free(block);
    }

    ArenaAllocator(const ArenaAllocator&) = delete;
    ArenaAllocator& operator=(const ArenaAllocator&) = delete;

    void* allocate(
        size_t n,
        size_t align = alignof(std::max_align_t)
    ) {
        size_t rem =
            reinterpret_cast<uintptr_t>(cur_) % align;

        if (rem != 0)
            cur_ += align - rem;

        if (cur_ + n > end_)
            allocNewBlock(n > blockSize_ ? n : blockSize_);

        void* ptr = cur_;
        cur_ += n;

        return ptr;
    }

    void* allocateZero(
        size_t n,
        size_t align = alignof(std::max_align_t)
    ) {
        void* ptr = allocate(n, align);
        std::memset(ptr, 0, n);
        return ptr;
    }

    size_t bytesAllocated() const {
        size_t total = 0;

        for (auto* block : blocks_) {
            (void)block;
            total += blockSize_;
        }

        return total;
    }

private:
    std::vector<char*> blocks_;

    char* cur_ = nullptr;
    char* end_ = nullptr;

    size_t blockSize_;

    void allocNewBlock(size_t size = 0) {
        const size_t bs = size > 0 ? size : blockSize_;

        char* block = static_cast<char*>(::malloc(bs));

        if (!block)
            throw std::bad_alloc();

        blocks_.push_back(block);

        cur_ = block;
        end_ = block + bs;
    }
};

// ============================================================================
// ASTContext
// ============================================================================

class ASTContext {
public:
    ASTContext() = default;

    ~ASTContext() {
        // Destroy AST nodes in reverse construction order.
        //
        // Their destructors release heap allocations owned by vectors,
        // strings, and other non-trivial members.
        //
        // The arena is still alive here because it is destroyed only after
        // this destructor body finishes.

        for (auto it = destructors_.rbegin();
             it != destructors_.rend();
             ++it) {
            it->destroy(it->object);
        }
    }

    ASTContext(const ASTContext&) = delete;
    ASTContext& operator=(const ASTContext&) = delete;

    ASTContext(ASTContext&&) = delete;
    ASTContext& operator=(ASTContext&&) = delete;

    // ------------------------------------------------------------------------
    // AST node allocation
    // ------------------------------------------------------------------------

    template<typename T, typename... Args>
    T* make(Args&&... args) {
        static_assert(
            std::is_base_of_v<ASTNode, T>,
            "ASTContext::make() only creates ASTNode subclasses"
        );

        void* mem = arena_.allocate(sizeof(T), alignof(T));

        T* object = new (mem) T(std::forward<Args>(args)...);

        if constexpr (!std::is_trivially_destructible_v<T>) {
            try {
                destructors_.push_back({
                    object,
                    [](void* ptr) noexcept {
                        static_cast<T*>(ptr)->~T();
                    }
                });
            } catch (...) {
                object->~T();
                throw;
            }
        }

        return object;
    }

    // ------------------------------------------------------------------------
    // String interning
    // ------------------------------------------------------------------------

    std::string_view intern(std::string_view s) {
        char* buf = static_cast<char*>(
            arena_.allocate(s.size() + 1, 1)
        );

        std::memcpy(buf, s.data(), s.size());
        buf[s.size()] = '\0';

        return {buf, s.size()};
    }

    // ------------------------------------------------------------------------
    // Pointer array allocation
    // ------------------------------------------------------------------------

    template<typename T>
    T** allocArray(size_t n) {
        if (n == 0)
            return nullptr;

        return static_cast<T**>(
            arena_.allocate(
                n * sizeof(T*),
                alignof(T*)
            )
        );
    }

    // ------------------------------------------------------------------------
    // Memory statistics
    // ------------------------------------------------------------------------

    size_t bytesAllocated() const {
        return arena_.bytesAllocated();
    }

    // Keeps the tokens of a generic declaration alive so it can be re-parsed for each
    // instantiation (monomorphisation, RULE G10).
    const std::vector<Token>* keepTokens(std::vector<Token> tokens) {
        tokenSlices_.push_back(std::move(tokens));
        return &tokenSlices_.back();
    }

private:
    struct DestructorEntry {
        void* object;

        void (*destroy)(void*) noexcept;
    };

    // Keep the arena alive until all AST destructors have executed.
    std::deque<std::vector<Token>> tokenSlices_;
    ArenaAllocator arena_;

    // Tracks only objects that require destructor calls.
    std::vector<DestructorEntry> destructors_;
};

} // namespace vex
