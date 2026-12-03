#pragma once

#include "klina/common/Error.h"

#include <utility>
#include <variant>

namespace klina::common
{

// Minimal value-or-error result. T must be movable; Error describes the
// failure. Result<void> is the no-value specialization.
template <typename T>
class Result
{
public:
    static Result Ok(T value) { return Result(std::move(value)); }
    static Result Err(Error error) { return Result(std::move(error)); }

    bool ok() const noexcept { return std::holds_alternative<T>(storage_); }
    explicit operator bool() const noexcept { return ok(); }

    const T& Value() const& { return std::get<T>(storage_); }
    T& Value() & { return std::get<T>(storage_); }
    T&& Value() && { return std::get<T>(std::move(storage_)); }

    const Error& GetError() const& { return std::get<Error>(storage_); }

private:
    explicit Result(T value) : storage_(std::move(value)) {}
    explicit Result(Error error) : storage_(std::move(error)) {}

    std::variant<Error, T> storage_;
};

template <>
class Result<void>
{
public:
    static Result Ok() { return Result(); }
    static Result Err(Error error) { return Result(std::move(error)); }

    bool ok() const noexcept { return std::holds_alternative<std::monostate>(storage_); }
    explicit operator bool() const noexcept { return ok(); }

    const Error& GetError() const& { return std::get<Error>(storage_); }

private:
    Result() = default;
    explicit Result(Error error) : storage_(std::move(error)) {}

    std::variant<std::monostate, Error> storage_;
};

} // namespace klina::common
