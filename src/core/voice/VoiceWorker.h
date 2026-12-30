#pragma once

// `gpu-cine-studio --voice-worker`: cleans the sound of one recording, started by CleanVoice
// (CleanVoice.h). One line of JSON on stdin, lines of JSON on stdout, the log on stderr; when stdin
// closes it ends at once.
//
// Request: program (the model: DeepFilterNet's own program, with the network in it), media, out (the
// WAV file to make: 48 kHz, 16 bit, 1 or 2 channels, from media time 0), or test (true: a second of
// quiet noise, no media and no out).
// Answers: {progress: 0..1}, and last {done: true, ms} or {error}.
//
// The recording is read and cleaned in pieces of two minutes, so a long one needs no more memory
// than a short one. The network listens to what came before: each piece starts ten seconds early,
// and the last twentieth of a second of that is a cross-fade.
namespace VoiceWorker {
int run(int argc, char *argv[]);
}
