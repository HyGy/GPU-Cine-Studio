#pragma once
#include "AiMessage.h"
#include <functional>
#include <map>

// How the networks of the SAM 2 family (SAM 2.1, SAM 3) follow an object from picture to
// picture: what is remembered of the pictures before, and what of it the next one is shown.
// Lives in the AI worker process, so that only a small picture goes in and a mask comes out
// for every frame. The networks themselves are run by `run`.
//
// It starts from a finished mask, not from clicks: exactly what the user sees is followed,
// also when a part of the object was taken out of it (measured 2026-12-29: a cut mask stays
// cut; as good as clicks, and any frame can be the first).
class SamMemory
{
public:
    // network ("vision_encoder.onnx", ...), its inputs, the outputs wanted -> those outputs
    using Run = std::function<QList<AiTensor>(const QString &, const QList<AiTensor> &, const QStringList &)>;
    struct Look { int size = 0; float mean[3] = {}, dev[3] = {}; QByteArray memory, times; };   // the two tables of the model

    // "" = fine, else what is wrong with the tables
    static QString problem(const Look &look);
    SamMemory(Look look, Run run) : m_look(std::move(look)), m_run(std::move(run)) {}

    struct Seen { QByteArray mask; float score = 0; };              // size x size, 0..255; above 0 = the object is there
    // rgb: size x size x 3 bytes; mask: size x size bytes
    void start(const QByteArray &rgb, const QByteArray &mask);      // forgets everything before
    Seen next(const QByteArray &rgb);

private:
    struct Eyes { AiTensor f0, f1, f2, pos; };                      // a picture as the networks see it
    Eyes look(const QByteArray &rgb);
    void remember(const AiTensor &feats, std::vector<float> mask, float score, QByteArray pointer, bool first);

    Look m_look;
    Run m_run;
    struct Memory { QByteArray tokens, positions; };
    std::map<int, Memory> m_memories;                               // of the first picture and the last six
    std::map<int, QByteArray> m_pointers;                           // of the first and the last fifteen
    int m_at = 0;                                                   // number of the next picture
};
