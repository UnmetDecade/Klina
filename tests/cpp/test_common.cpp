#include "doctest.h"

#include <string>

#include "klina/common/Error.h"
#include "klina/common/Json.h"
#include "klina/common/Result.h"
#include "klina/common/StrongId.h"

using klina::common::Error;
using klina::common::ErrorCode;
using klina::common::JsonValue;
using klina::common::Result;

TEST_CASE("Result carries either a value or an error")
{
    const Result<int> ok = Result<int>::Ok(42);
    CHECK(ok.ok());
    CHECK(ok.Value() == 42);

    const Result<int> err = Result<int>::Err(
        Error{ErrorCode::NotFound, "missing"});
    CHECK_FALSE(err.ok());
    CHECK(err.GetError().code == ErrorCode::NotFound);
    CHECK(err.GetError().message == "missing");

    const Result<void> void_ok = Result<void>::Ok();
    CHECK(void_ok.ok());

    const Result<void> void_err = Result<void>::Err(
        Error{ErrorCode::Conflict, "duplicate"});
    CHECK_FALSE(void_err.ok());
    CHECK(void_err.GetError().code == ErrorCode::Conflict);
}

TEST_CASE("Error code names stay stable")
{
    CHECK(std::string(klina::common::ErrorCodeName(ErrorCode::InvalidArgument))
          == "InvalidArgument");
    CHECK(std::string(klina::common::ErrorCodeName(ErrorCode::EmergencyStop))
          == "EmergencyStop");
    CHECK(std::string(klina::common::ErrorCodeName(ErrorCode::WriteGateClosed))
          == "WriteGateClosed");
}

TEST_CASE("JsonValue parses and serializes deterministically")
{
    Error error;
    JsonValue value;
    REQUIRE(JsonValue::TryParse(
        R"({"b":2,"a":1,"nested":{"z":true,"y":[1,2,3]}})", value, &error));
    REQUIRE(value.IsObject());

    const JsonValue* a = value.Find("a");
    REQUIRE(a != nullptr);
    CHECK(a->AsInt() == 1);
    CHECK(value.IntOr("b", 0) == 2);
    CHECK(value.StringOr("missing", "fallback") == "fallback");

    CHECK(value.Dump()
          == R"({"a":1,"b":2,"nested":{"y":[1,2,3],"z":true}})");
}

TEST_CASE("JsonValue rejects malformed input and excessive depth")
{
    Error error;
    JsonValue value;
    CHECK_FALSE(JsonValue::TryParse("{", value, &error));
    CHECK(error.code != ErrorCode::Unknown);

    std::string deep;
    for (int i = 0; i < 80; ++i)
    {
        deep.push_back('[');
    }
    for (int i = 0; i < 80; ++i)
    {
        deep.push_back(']');
    }
    CHECK_FALSE(JsonValue::TryParse(deep, value));
}

TEST_CASE("StrongId is type-safe, nil-aware and hashable")
{
    struct LeftTag;
    struct RightTag;
    using Left = klina::common::StrongId<LeftTag, std::string>;
    using Right = klina::common::StrongId<RightTag, std::string>;

    const Left nil;
    CHECK(nil.IsNil());

    const Left one{std::string("a")};
    const Left same{std::string("a")};
    const Left other{std::string("b")};
    CHECK_FALSE(one.IsNil());
    CHECK(one == same);
    CHECK(one != other);
    CHECK(one < other);

    // Different tags are distinct types even with the same representation.
    const Right right{std::string("a")};
    CHECK(right.Value() == one.Value());
}
