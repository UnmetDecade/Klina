#pragma once

// The courtesy gate that decides whether a turn is a subject to visualise.
//
// A wake-up greeting ("在吗", "你好") answered by a short courtesy line ("在的，
// 先生。有什么我可以帮忙的吗？") is not a subject for a 3D scene. The desktop
// keeps the orb turning and goes straight to listening instead of building a
// document for it.

#include <cstddef>
#include <string>

namespace klina::scene
{

// Code points, not bytes: a Chinese label of 6 characters must count as 6.
std::size_t Utf8Length(const std::string& text);

// True when the reply is a short, formulaic help offer or acknowledgement.
bool IsCourtesyExchange(const std::string& command, const std::string& reply);

} // namespace klina::scene
