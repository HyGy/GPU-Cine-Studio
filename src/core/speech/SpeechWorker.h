#pragma once
#include <QJsonObject>

// `gpu-cine-studio --speech-worker`: one process per recognition, started by
// Speech (Speech.h). It gets one line of JSON on stdin and answers with lines
// of JSON on stdout; stderr is the log. When stdin closes it ends at once, so
// Cancel and the end of the editor need nothing more, and a crash or no memory
// never touches the editor.
//
// Request: media, model, vad (files), libs (folder of whisper.cpp), heads
// ("small" | "large-v3" | "large-v3-turbo", for the word times), language ("" =
// detect), gpu {vendors, deviceId, gpuName} (missing = processor only: nothing
// of the GPU is opened), test (true: no media, a second of silence).
// For a model as its makers publish it (SafetensorsModel.h): model = the
// .safetensors, vocabulary = its vocab.json, narrow (true: 8-bit numbers).
// Answers: {bits} (of the model's numbers as it was loaded), {note} (what to tell the user), {stage: "sound" | "model" | "speech"}, {language}, {progress: 0..1},
//          {lines: [{s, e, text}]}, and last {done: true, device, ms} or
//          {error, gpu: true when the GPU is to blame}.
//
// How: the whole sound as 16 kHz mono; Silero VAD finds where somebody speaks;
// whisper.cpp gets pieces of up to 28 s of that (nothing is made up in long
// silences, and it is faster); the word times come from its attention (DTW).
namespace SpeechWorker {
int run(int argc, char *argv[]);
}
