#pragma once

#include <memory_resource>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <cassert>
#include <array>
#include <algorithm>

namespace artaxerces::detail {
// Addresses survive rehashing. Reference counts allow erased subtrees and
// obsolete names to release their strings, rather than growing a permanent
// document-wide intern table. A bounded short-string cache avoids allocation
// churn in repeated create/rename/erase batches. Empty strings need no entry.
struct DomAtom {
    std::pmr::string text;
    mutable std::size_t references = 1;
    DomAtom(std::string_view value, std::pmr::memory_resource* resource) : text(value, resource) {}
    DomAtom(const DomAtom&) = delete;
    DomAtom(DomAtom&&) = delete;
};
class DomAtoms {
    struct Hash {
        using is_transparent = void;
        std::size_t operator()(std::string_view value) const noexcept { return std::hash<std::string_view>{}(value); }
        std::size_t operator()(const DomAtom& value) const noexcept { return (*this)(std::string_view(value.text)); }
    };
    struct Equal {
        using is_transparent = void;
        bool operator()(const DomAtom& a, const DomAtom& b) const noexcept { return a.text == b.text; }
        bool operator()(const DomAtom& a, std::string_view b) const noexcept { return a.text == b; }
        bool operator()(std::string_view a, const DomAtom& b) const noexcept { return a == b.text; }
    };
    std::pmr::unordered_set<DomAtom, Hash, Equal> atoms_;
    std::array<const DomAtom*, 8> unused_{};
    std::size_t unused_count_ = 0;
    void erase(const DomAtom* atom) noexcept {
        const auto found = atoms_.find(std::string_view(atom->text));
        assert(found != atoms_.end());
        atoms_.erase(found);
    }
public:
    class Ref {
        DomAtoms* pool_;
        const DomAtom* atom_;
        friend class DomAtoms;
        Ref(DomAtoms* pool, const DomAtom* atom) : pool_(pool), atom_(atom) {}
    public:
        Ref(const Ref&) = delete;
        Ref(Ref&& other) noexcept : pool_(other.pool_), atom_(std::exchange(other.atom_, nullptr)) {}
        ~Ref() { pool_->release(atom_); }
        void swap_into(const DomAtom*& target) noexcept { std::swap(atom_, target); }
    };
    explicit DomAtoms(std::pmr::memory_resource* resource) : atoms_(resource) {}
    static std::string_view view(const DomAtom* atom) noexcept { return atom ? std::string_view(atom->text) : std::string_view{}; }
    Ref get(std::string_view text) {
        if (text.empty()) return Ref(this, nullptr);
        if (const auto found = atoms_.find(text); found != atoms_.end()) {
            if (!found->references) {
                const auto end = unused_.begin() + static_cast<std::ptrdiff_t>(unused_count_);
                const auto slot = std::find(unused_.begin(), end, &*found);
                assert(slot != end);
                std::move(slot + 1, end, slot); --unused_count_;
            }
            ++found->references;
            return Ref(this, &*found);
        }
        const auto [position, inserted] = atoms_.emplace(text, atoms_.get_allocator().resource());
        (void)inserted;
        return Ref(this, &*position);
    }
    void assign(const DomAtom*& target, std::string_view value) { auto ref = get(value); ref.swap_into(target); }
    void release(const DomAtom* atom) noexcept {
        if (!atom || --atom->references) return;
        if (atom->text.size() > 16) { erase(atom); return; }
        if (unused_count_ == unused_.size()) {
            erase(unused_.front());
            std::move(unused_.begin() + 1, unused_.end(), unused_.begin()); --unused_count_;
        }
        unused_[unused_count_++] = atom;
    }
};
} // namespace artaxerces::detail
