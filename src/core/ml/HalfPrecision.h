#pragma once
#include <QString>
#include <atomic>
#include <functional>

// Writes an ONNX network again with 16-bit numbers where it had 32-bit ones: half the
// file, about half the memory, faster on a GPU. Its inputs and outputs stay as they were.
// What does not depend on the input (tables the network works out at the start) keeps its
// 32 bits. For files up to 2 GB with their numbers inside.
namespace HalfPrecision {
// -> "" or why not. progress 0..1, from the calling thread.
QString convert(const QString &from, const QString &to, const std::atomic_bool &cancel,
                const std::function<void(double)> &progress = {});
}
