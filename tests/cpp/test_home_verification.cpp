// K-015: a fan's reported percentage is quantized by its device step. The
// verifier accepts one step of error, never "any powered speed".

#include "doctest.h"

#include "klina/home/HomeAssistantAdapter.h"

TEST_CASE("fan percentage verification accepts one device step")
{
    using klina::home::PercentageWithinOneStep;
    CHECK(PercentageWithinOneStep(80, 80, 33.0));
    CHECK(PercentageWithinOneStep(80, 66, 33.0));
    CHECK(PercentageWithinOneStep(80, 100, 33.0));
    // The old rule accepted any powered value; a 1% report after an 80%
    // request must fail.
    CHECK_FALSE(PercentageWithinOneStep(80, 1, 33.0));
    CHECK_FALSE(PercentageWithinOneStep(80, 46, 33.0));
}

TEST_CASE("an unknown step only accepts the exact value")
{
    using klina::home::PercentageWithinOneStep;
    CHECK(PercentageWithinOneStep(80, 80, 0.0));
    CHECK_FALSE(PercentageWithinOneStep(80, 79, 0.0));
    CHECK_FALSE(PercentageWithinOneStep(80, 81, 0.0));
}

TEST_CASE("a smaller step tightens the tolerance")
{
    using klina::home::PercentageWithinOneStep;
    CHECK(PercentageWithinOneStep(80, 90, 10.0));
    CHECK_FALSE(PercentageWithinOneStep(80, 91, 10.0));
    CHECK(PercentageWithinOneStep(80, 70, 10.0));
    CHECK_FALSE(PercentageWithinOneStep(80, 69, 10.0));
}
