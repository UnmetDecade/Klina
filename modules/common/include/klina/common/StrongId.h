#pragma once

#include <cstddef>
#include <functional>
#include <utility>

namespace klina::common
{

// Strongly typed identifier. The Tag type keeps unrelated IDs from being
// interchangeable; the representation is supplied by the caller (Uuid for
// semantic IDs, integers for local indices).
template <typename Tag, typename Rep>
class StrongId
{
public:
    using TagType = Tag;
    using RepType = Rep;

    StrongId() = default;
    explicit StrongId(Rep value) : value_(std::move(value)) {}

    const Rep& Value() const noexcept { return value_; }
    bool IsNil() const noexcept { return value_ == Rep{}; }

    friend bool operator==(const StrongId& lhs, const StrongId& rhs) { return lhs.value_ == rhs.value_; }
    friend bool operator!=(const StrongId& lhs, const StrongId& rhs) { return !(lhs == rhs); }
    friend bool operator<(const StrongId& lhs, const StrongId& rhs) { return lhs.value_ < rhs.value_; }

private:
    Rep value_{};
};

} // namespace klina::common

namespace std
{
template <typename Tag, typename Rep>
struct hash<klina::common::StrongId<Tag, Rep>>
{
    size_t operator()(const klina::common::StrongId<Tag, Rep>& id) const noexcept
    {
        return std::hash<Rep>{}(id.Value());
    }
};
} // namespace std
