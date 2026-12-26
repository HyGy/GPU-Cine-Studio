#pragma once
#include <QJsonObject>
#include <QString>

// `gpu-cine-studio --ai-worker`: the process that runs the AI models, started
// by AiWorkerHost. Reads requests from stdin and answers on stdout (AiMessage),
// stderr is the log. A crash or no memory here never touches the editor.
//
// cmd "load":   model (a name for it), path, library (ONNX Runtime), threads;
//               for the GPU also plugin, vendors, deviceId, gpuName,
//               adapterIndex (-1 = find it)
//        ->     inputs, outputs [{name, type, shape (-1 = free)}], device,
//               adapter (the GPU that really runs it, as its driver says)
// cmd "run":    model + tensors, outputs [names] (none = all)  ->  tensors
// cmd "unload": model
// cmd "ping"
// Answers: the same id + ok, ms; or error (+ gpu: true when the GPU is to
// blame, so that the CPU can be tried; + adapters, adapterIndex when another
// GPU than the wanted one came up).
//
// ONNX Runtime and its GPU plugin are loaded with dlopen. Their telemetry is
// switched off before that (ORT_DISABLE_TELEMETRY).
namespace AiWorker {
int run(int argc, char *argv[]);

// The name Vulkan has for the wanted GPU {vendors, deviceId, gpuName}, "" =
// it is not there (also for SpeechWorker).
QString vulkanName(const QJsonObject &want);
}
