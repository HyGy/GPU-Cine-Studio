#pragma once
#include <QByteArray>
#include <QStringList>

// Lets a network do its largest attention steps a few heads at a time. Such a step compares
// every piece of the picture with every other: for SAM 3 twice 860 MB of video memory with
// 16-bit numbers, all heads at once. The heads do not depend on each other, so the answer is
// the same to the last bit, and as fast. Measured 2026-12-28 (SAM 3, 16 bits): 3.3 -> 1.9 GB.
namespace AttentionParts {

// steps: the names of the Softmax outputs end with these. The file is changed only in
// memory: `file` in place (the old nodes become a field that readers skip), and what is
// returned belongs behind it. Empty = nothing found, nothing changed.
QByteArray split(char *file, qint64 size, const QStringList &steps, int heads, int parts);

} // namespace AttentionParts
