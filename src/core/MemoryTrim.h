#ifndef MEMORYTRIM_H
#define MEMORYTRIM_H

#include <QObject>
#include <QTimer>

// Gives freed memory back to the system while the program rests.
// glibc keeps up to two pictures of the canvas' size in the arena of every
// streaming thread after they are freed: several GB with a 4K canvas
// (2026-12-26). Fixed limits (mallopt) make renders 6 % slower, so
// malloc_trim() runs on a thread of its own when the process has used little
// CPU for a few seconds (no playback, no render, no proxies) and has grown.
class MemoryTrim : public QObject {
public:
    explicit MemoryTrim(QObject *parent = nullptr);

private:
    void look();
    QTimer m_timer;
    qint64 m_cpuMs = 0;
    qint64 m_baseMb = 0;   // memory in use after the last trim
    bool m_measure = false;
};

#endif // MEMORYTRIM_H
