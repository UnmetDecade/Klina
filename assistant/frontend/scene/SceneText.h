#pragma once

// Shared text alignment for the atlas renderer. It used to live in the
// readout params of the retired scene plan; text is still a first-class
// primitive, so the enum stays as a tiny standalone contract.

namespace klina::scene
{

enum class TextAlign
{
    Left,
    Center,
    Right,
};

} // namespace klina::scene
