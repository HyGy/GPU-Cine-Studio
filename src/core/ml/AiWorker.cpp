#include "AiWorker.h"
#include "AiMessage.h"
#include "AttentionParts.h"
#include "SamMemory.h"

#include "third_party/onnxruntime/onnxruntime_c_api.h"

#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonArray>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <dlfcn.h>
#include <mutex>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>

namespace {

// An error text for the user; gpu = the GPU is to blame.
struct Problem {
    QString text;
    bool gpu = false;
    QJsonObject more;
};

const OrtApi *ort = nullptr;
OrtEnv *env = nullptr;
bool pluginLoaded = false;
QString adapterName;            // "" = no GPU session was made in this process

void check(OrtStatus *status, bool gpu = false)
{
    if (!status) return;
    QString text = QString::fromUtf8(ort->GetErrorMessage(status));
    ort->ReleaseStatus(status);
    // "/file.cc:246 function(...) condition was false. The reason"
    const qsizetype at = text.lastIndexOf(QLatin1String(" was false. "));
    if (at >= 0) text = text.mid(at + 12);
    throw Problem{text.simplified().left(400), gpu, {}};
}

QString typeName(ONNXTensorElementDataType t)
{
    switch (t) {
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT: return QStringLiteral("f32");
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16: return QStringLiteral("f16");
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64: return QStringLiteral("i64");
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32: return QStringLiteral("i32");
    case ONNX_TENSOR_ELEMENT_DATA_TYPE_BOOL: return QStringLiteral("bool");
    default: return QStringLiteral("type %1").arg(int(t));
    }
}

ONNXTensorElementDataType typeOf(const QString &name)
{
    return name == QLatin1String("f32") ? ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
         : name == QLatin1String("f16") ? ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16
         : name == QLatin1String("i32") ? ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32
         : name == QLatin1String("bool") ? ONNX_TENSOR_ELEMENT_DATA_TYPE_BOOL : ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64;
}

// ---- which GPU -------------------------------------------------------------

struct Gpu { QString name; quint32 vendor = 0, device = 0; bool software = false; };

// The Vulkan devices, asked directly: only what is needed of vulkan.h is
// declared here, so that nothing more is needed to build the program.
QList<Gpu> vulkanDevices()
{
    struct InstanceInfo { int sType; const void *next; quint32 flags; const void *app; quint32 nLayers; const char *const *layers;
                          quint32 nExt; const char *const *ext; };
    struct alignas(8) Properties { quint32 api, driver, vendor, device; int type; char name[256]; char rest[2048]; };
    using Handle = void *;
    void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) throw Problem{QStringLiteral("the Vulkan library (libvulkan.so.1) is not installed"), true, {}};
    const auto create = reinterpret_cast<int (*)(const InstanceInfo *, const void *, Handle *)>(dlsym(lib, "vkCreateInstance"));
    const auto destroy = reinterpret_cast<void (*)(Handle, const void *)>(dlsym(lib, "vkDestroyInstance"));
    const auto list = reinterpret_cast<int (*)(Handle, quint32 *, Handle *)>(dlsym(lib, "vkEnumeratePhysicalDevices"));
    const auto get = reinterpret_cast<void (*)(Handle, Properties *)>(dlsym(lib, "vkGetPhysicalDeviceProperties"));
    QList<Gpu> out;
    InstanceInfo info{1, nullptr, 0, nullptr, 0, nullptr, 0, nullptr};
    Handle instance = nullptr;
    if (!create || !destroy || !list || !get || create(&info, nullptr, &instance) != 0) return out;
    quint32 n = 0;
    std::vector<Handle> devices;
    if (list(instance, &n, nullptr) == 0 && n > 0) {
        devices.resize(n);
        if (list(instance, &n, devices.data()) < 0) n = 0;
    }
    for (quint32 i = 0; i < n; ++i) {
        Properties p{};
        get(devices[i], &p);
        out << Gpu{QString::fromUtf8(p.name), p.vendor, p.device, p.type == 4};
    }
    destroy(instance, nullptr);
    return out;
}

// The place of the wanted GPU in the list, -1 = it is not there.
int findGpu(const QList<Gpu> &all, const QJsonObject &want)
{
    const QJsonArray vendors = want.value(QLatin1String("vendors")).toArray();
    const quint32 device = quint32(want.value(QLatin1String("deviceId")).toInt());
    const QString name = want.value(QLatin1String("gpuName")).toString();
    int best = -1, bestScore = 0;
    for (int i = 0; i < all.size(); ++i) {
        if (all[i].software || !vendors.contains(QJsonValue(int(all[i].vendor)))) continue;
        const int score = 1 + (device && all[i].device == device ? 2 : 0) + (all[i].name == name ? 1 : 0);
        if (score > bestScore) { best = i; bestScore = score; }
    }
    return best;
}

// The runtime does not say which GPU it uses, and it may be another one than
// was asked for. The Vulkan loader does: with VK_LOADER_DEBUG=driver it names
// the device of every vkCreateDevice call on stderr, which is read here.
class DeviceNote {
public:
    DeviceNote() : m_file(memfd_create("vk", MFD_CLOEXEC)), m_stderr(dup(2))
    {
        if (m_file >= 0 && m_stderr >= 0) { fflush(stderr); dup2(m_file, 2); }
    }
    ~DeviceNote() { stop(); }
    QString stop()
    {
        if (m_stderr < 0) return m_name;
        fflush(stderr);
        dup2(m_stderr, 2);
        ::close(m_stderr);
        m_stderr = -1;
        QByteArray text(lseek(m_file, 0, SEEK_END), '\0');
        if (pread(m_file, text.data(), size_t(text.size()), 0) != text.size()) text.clear();
        ::close(m_file);
        for (const QByteArray &line : text.split('\n')) {
            const qsizetype a = line.indexOf("Using \""), b = line.indexOf("\" with driver");
            if (a >= 0 && b > a) m_name = QString::fromUtf8(line.mid(a + 7, b - a - 7));
            else if (!line.isEmpty() && !isChatter(line)) fprintf(stderr, "%s\n", line.constData());
        }
        return m_name;
    }
private:
    // what the loader (older ones without "INFO | ") and Dawn say each time
    static bool isChatter(const QByteArray &line)
    {
        return line.contains("DRIVER:") || line.startsWith("DEBUG") || line.startsWith("LAYER")
            || (line.startsWith("Warning: max") && line.contains("artificially reduced"));
    }
    int m_file, m_stderr;
    QString m_name;
};

// ---- models ----------------------------------------------------------------

struct Port { QString name, type; QList<qint64> shape; };
struct Model { OrtSession *session = nullptr; QList<Port> inputs, outputs; bool gpu = false; };
QHash<QString, Model> models;

void loadRuntime(const QString &library)
{
    if (env) return;
    void *lib = dlopen(QFile::encodeName(library).constData(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) throw Problem{QStringLiteral("ONNX Runtime cannot be loaded: ") + QString::fromLocal8Bit(dlerror()), false, {}};
    const auto base = reinterpret_cast<const OrtApiBase *(*)()>(dlsym(lib, "OrtGetApiBase"));
    ort = base ? base()->GetApi(ORT_API_VERSION) : nullptr;
    if (!ort) throw Problem{QStringLiteral("this ONNX Runtime does not fit the program"), false, {}};
    check(ort->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "gcs-ai", &env));
    check(ort->DisableTelemetryEvents(env));
}

QList<Port> portsOf(OrtSession *s, bool inputs)
{
    QList<Port> out;
    OrtAllocator *alloc = nullptr;
    check(ort->GetAllocatorWithDefaultOptions(&alloc));
    size_t n = 0;
    check(inputs ? ort->SessionGetInputCount(s, &n) : ort->SessionGetOutputCount(s, &n));
    for (size_t i = 0; i < n; ++i) {
        Port one;
        char *name = nullptr;
        check(inputs ? ort->SessionGetInputName(s, i, alloc, &name) : ort->SessionGetOutputName(s, i, alloc, &name));
        one.name = QString::fromUtf8(name);
        check(ort->AllocatorFree(alloc, name));
        OrtTypeInfo *type = nullptr;
        check(inputs ? ort->SessionGetInputTypeInfo(s, i, &type) : ort->SessionGetOutputTypeInfo(s, i, &type));
        const OrtTensorTypeAndShapeInfo *t = nullptr;
        check(ort->CastTypeInfoToTensorInfo(type, &t));
        if (t) {
            ONNXTensorElementDataType e = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
            size_t rank = 0;
            check(ort->GetTensorElementType(t, &e));
            check(ort->GetDimensionsCount(t, &rank));
            std::vector<int64_t> dims(rank);
            check(ort->GetDimensions(t, dims.data(), rank));
            one.type = typeName(e);
            for (const int64_t d : dims) one.shape << (d < 0 ? -1 : d);
        } else {
            one.type = QStringLiteral("not a tensor");
        }
        ort->ReleaseTypeInfo(type);
        out << one;
    }
    return out;
}

QJsonArray toJson(const QList<Port> &list)
{
    QJsonArray a;
    for (const Port &s : list) {
        QJsonArray shape;
        for (const qint64 d : s.shape) shape.append(d);
        a.append(QJsonObject{{QStringLiteral("name"), s.name}, {QStringLiteral("type"), s.type}, {QStringLiteral("shape"), shape}});
    }
    return a;
}

void addGpu(OrtSessionOptions *options, const QJsonObject &rq, int *index, int *count, QString *wanted)
{
    const QList<Gpu> all = vulkanDevices();
    *count = int(all.size());
    const int found = findGpu(all, rq);
    if (found < 0)
        throw Problem{QStringLiteral("Vulkan does not offer %1").arg(rq.value(QLatin1String("gpuName")).toString()), true, {}};
    *wanted = all[found].name;
    *index = rq.value(QLatin1String("adapterIndex")).toInt(-1);
    if (*index < 0) *index = found;

    if (!pluginLoaded) {
        const QByteArray plugin = QFile::encodeName(rq.value(QLatin1String("plugin")).toString());
        check(ort->RegisterExecutionProviderLibrary(env, "webgpu", plugin.constData()), true);
        pluginLoaded = true;
    }
    const OrtEpDevice *const *devices = nullptr;
    size_t n = 0;
    check(ort->GetEpDevices(env, &devices, &n), true);
    const OrtEpDevice *use = nullptr;       // (which one does not matter: adapterIndex selects the GPU)
    for (size_t i = 0; i < n && !use; ++i)
        if (strcmp(ort->EpDevice_EpName(devices[i]), "WebGpuExecutionProvider") == 0) use = devices[i];
    if (!use) throw Problem{QStringLiteral("the GPU plugin finds no GPU"), true, {}};
    const QByteArray at = QByteArray::number(*index);
    // smallMemory: buffers no longer used go back to the driver instead of being kept
    // and soon: with fewer steps waiting the finished ones let go of theirs
    const char *keys[] = {"adapterIndex", "storageBufferCacheMode", "maxNumPendingDispatches"}, *values[] = {at.constData(), "disabled", "4"};
    check(ort->SessionOptionsAppendExecutionProvider_V2(options, env, &use, 1, keys, values,
                                                        rq.value(QLatin1String("smallMemory")).toBool() ? 3 : 1), true);
}

// An ONNX file is one protobuf message, and two messages one after the other are read as
// one: this piece, put behind the file, adds a value of the network to its outputs.
QByteArray outputToo(const QByteArray &name)
{
    const auto field = [](char number, const QByteArray &body) {
        if (body.size() > 127) throw Problem{QStringLiteral("the name of an inner value is too long"), false, {}};
        return QByteArray(1, char(number << 3 | 2)) + char(body.size()) + body;
    };
    return field(7, field(12, field(1, name) + field(2, field(1, QByteArray("\x08\x01", 2)))));     // model.graph.output{name, tensor f32}
}

// A model's file in memory, to be changed there. Mapped, not read: the original SAM 3 is 1.8 GB.
struct Changed {
    char *data = nullptr;
    qint64 size = 0, room = 0;
    ~Changed() { if (data) munmap(data, size_t(room)); }
    void open(const QString &path)
    {
        constexpr qint64 kMore = 1 << 20;
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) throw Problem{QStringLiteral("the model's file cannot be read"), false, {}};
        size = f.size();
        room = size + kMore;
        // memory for all of it, then the file over its beginning
        void *all = mmap(nullptr, size_t(room), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (all == MAP_FAILED) throw Problem{QStringLiteral("there is not enough memory"), false, {}};
        data = static_cast<char *>(all);
        if (size && mmap(data, size_t(size), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_NORESERVE, f.handle(), 0) == MAP_FAILED)
            throw Problem{QStringLiteral("the model's file cannot be read"), false, {}};
    }
    void append(const QByteArray &more)
    {
        if (size + more.size() > room) throw Problem{QStringLiteral("the changes to the model are too long"), false, {}};
        std::memcpy(data + size, more.constData(), size_t(more.size()));
        size += more.size();
    }
};

void load(const QJsonObject &rq, AiMessage *answer)
{
    const QString key = rq.value(QLatin1String("model")).toString();
    const QByteArray path = QFile::encodeName(rq.value(QLatin1String("path")).toString());
    const bool gpu = rq.contains(QLatin1String("plugin"));
    if (!models.contains(key)) {
        loadRuntime(rq.value(QLatin1String("library")).toString());
        OrtSessionOptions *options = nullptr;
        check(ort->CreateSessionOptions(&options));
        // At most half of the processor, and no waiting in a loop for work.
        cpu_set_t set;
        const int cpus = sched_getaffinity(0, sizeof set, &set) == 0 ? CPU_COUNT(&set) : 2;
        check(ort->SetIntraOpNumThreads(options, std::max(1, cpus / 2)));
        check(ort->SetInterOpNumThreads(options, 1));
        check(ort->AddSessionConfigEntry(options, "session.intra_op.allow_spinning", "0"));
        const QJsonObject fixed = rq.value(QLatin1String("fixed")).toObject();
        for (auto i = fixed.begin(); i != fixed.end(); ++i)
            check(ort->AddFreeDimensionOverrideByName(options, i.key().toUtf8().constData(), i.value().toInt()));
        Changed changed;                    // the file with more outputs, or with steps taken apart
        QByteArray more;
        for (const QJsonValue &v : rq.value(QLatin1String("inner")).toArray()) more += outputToo(v.toString().toUtf8());
        const QJsonObject parts = gpu ? rq.value(QLatin1String("split")).toObject() : QJsonObject();
        if (!more.isEmpty() || !parts.isEmpty()) {
            changed.open(QFile::decodeName(path));
            more += AttentionParts::split(changed.data, changed.size, parts.value(QLatin1String("steps")).toVariant().toStringList(),
                                          parts.value(QLatin1String("heads")).toInt(), parts.value(QLatin1String("parts")).toInt(), parts.value(QLatin1String("rows")).toBool());
            changed.append(more);
        }
        const auto create = [&](OrtSessionOptions *o, OrtSession **s) {
            return !changed.data ? ort->CreateSession(env, path.constData(), o, s)
                                     : ort->CreateSessionFromArray(env, changed.data, size_t(changed.size), o, s);
        };
        int index = -1, count = 0;
        QString wanted;
        Model m;
        if (gpu) {
            DeviceNote note;
            addGpu(options, rq, &index, &count, &wanted);
            OrtStatus *status = create(options, &m.session);
            const QString real = note.stop();
            if (!real.isEmpty()) adapterName = real;
            if (!status && adapterName != wanted) {
                ort->ReleaseSession(m.session);
                ort->ReleaseSessionOptions(options);
                throw Problem{adapterName.isEmpty() ? QStringLiteral("it is not known which GPU was used")
                              : QStringLiteral("%1 was used instead of %2").arg(adapterName, wanted), true,
                              QJsonObject{{QStringLiteral("adapters"), adapterName.isEmpty() ? 0 : count},
                                          {QStringLiteral("adapterIndex"), index}}};
            }
            check(status, true);
        } else {
            check(create(options, &m.session));
        }
        ort->ReleaseSessionOptions(options);
        m.inputs = portsOf(m.session, true);
        m.outputs = portsOf(m.session, false);
        m.gpu = gpu;
        models.insert(key, m);
    }
    answer->header[QStringLiteral("inputs")] = toJson(models[key].inputs);
    answer->header[QStringLiteral("outputs")] = toJson(models[key].outputs);
    answer->header[QStringLiteral("device")] = gpu ? QStringLiteral("gpu") : QStringLiteral("cpu");
    if (gpu) answer->header[QStringLiteral("adapter")] = adapterName;
}

QString shapeText(const QList<qint64> &shape)
{
    QStringList l;
    for (const qint64 d : shape) l << (d < 0 ? QStringLiteral("any") : QString::number(d));
    return QLatin1Char('[') + l.join(QStringLiteral(", ")) + QLatin1Char(']');
}

// Tests (AiWorkerHost::setForTests): the GPU is full as many times as there are files in this folder;
// those in its folder "next" count only when a followed object gets its next picture.
void testFull(const QString &sub = QString())
{
    const QString top = qEnvironmentVariable("GCS_AI_TEST_FULL");
    if (top.isEmpty()) return;
    const QDir dir(top + sub);
    const QStringList left = dir.entryList(QDir::Files);
    if (!left.isEmpty() && QFile::remove(dir.filePath(left.first()))) throw Problem{QStringLiteral("VK_ERROR_OUT_OF_DEVICE_MEMORY (a test)"), true, {}};
}

void runModel(const AiMessage &rq, AiMessage *answer)
{
    const QString key = rq.header.value(QLatin1String("model")).toString();
    if (!models.contains(key)) throw Problem{QStringLiteral("the model is not loaded"), false, {}};
    const Model &m = models[key];
    if (m.gpu) testFull();

    // what the model asks for, checked here for a clear message
    for (const Port &in : m.inputs) {
        const auto t = std::find_if(rq.tensors.begin(), rq.tensors.end(), [&in](const AiTensor &x) { return x.name == in.name; });
        if (t == rq.tensors.end()) throw Problem{QStringLiteral("the input \"%1\" is missing").arg(in.name), false, {}};
        bool fits = t->type == in.type && t->shape.size() == in.shape.size();
        for (int i = 0; fits && i < in.shape.size(); ++i) fits = in.shape[i] < 0 || in.shape[i] == t->shape[i];
        if (!fits)
            throw Problem{QStringLiteral("the input \"%1\" must be %2 %3, not %4 %5")
                          .arg(in.name, in.type, shapeText(in.shape), t->type, shapeText(t->shape)), false, {}};
    }
    QList<QByteArray> names;
    for (const QJsonValue &v : rq.header.value(QLatin1String("outputs")).toArray()) {
        const QString want = v.toString();
        if (std::none_of(m.outputs.begin(), m.outputs.end(), [&want](const Port &o) { return o.name == want; }))
            throw Problem{QStringLiteral("the model has no output \"%1\"").arg(want), false, {}};
        names << want.toUtf8();
    }
    if (names.isEmpty()) for (const Port &o : m.outputs) names << o.name.toUtf8();

    struct Values {
        std::vector<OrtValue *> v;
        ~Values() { for (OrtValue *x : v) if (x) ort->ReleaseValue(x); }
    } in, out;
    OrtMemoryInfo *memory = nullptr;
    check(ort->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memory));
    std::vector<QByteArray> inNames;
    for (const Port &slot : m.inputs)
        for (const AiTensor &t : rq.tensors) {
            if (t.name != slot.name) continue;
            OrtValue *v = nullptr;
            const std::vector<int64_t> shape(t.shape.begin(), t.shape.end());
            check(ort->CreateTensorWithDataAsOrtValue(memory, const_cast<char *>(t.data.constData()), size_t(t.data.size()),
                                                      shape.data(), shape.size(), typeOf(t.type), &v));
            in.v.push_back(v);
            inNames.push_back(t.name.toUtf8());
            break;
        }
    ort->ReleaseMemoryInfo(memory);
    std::vector<const char *> inPtr, outPtr;
    for (const QByteArray &n : inNames) inPtr.push_back(n.constData());
    for (const QByteArray &n : names) outPtr.push_back(n.constData());
    out.v.resize(outPtr.size(), nullptr);
    check(ort->Run(m.session, nullptr, inPtr.data(), in.v.data(), in.v.size(), outPtr.data(), outPtr.size(), out.v.data()),
          !adapterName.isEmpty());

    for (size_t i = 0; i < out.v.size(); ++i) {
        AiTensor t;
        t.name = QString::fromUtf8(names[qsizetype(i)]);
        int isTensor = 0;
        if (out.v[i]) check(ort->IsTensor(out.v[i], &isTensor));
        if (!isTensor) throw Problem{QStringLiteral("the output \"%1\" is not a tensor").arg(t.name), false, {}};
        OrtTensorTypeAndShapeInfo *info = nullptr;
        check(ort->GetTensorTypeAndShape(out.v[i], &info));
        ONNXTensorElementDataType e = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
        size_t rank = 0;
        check(ort->GetTensorElementType(info, &e));
        check(ort->GetDimensionsCount(info, &rank));
        std::vector<int64_t> dims(rank);
        check(ort->GetDimensions(info, dims.data(), rank));
        ort->ReleaseTensorTypeAndShapeInfo(info);
        t.type = typeName(e);
        t.shape = QList<qint64>(dims.begin(), dims.end());
        const qint64 bytes = AiMessage::bytesOf(t.type, t.shape);
        if (bytes < 0) throw Problem{QStringLiteral("the output \"%1\" (%2 %3) is not supported").arg(t.name, t.type, shapeText(t.shape)), false, {}};
        void *data = nullptr;
        check(ort->GetTensorMutableData(out.v[i], &data));
        t.data = QByteArray(static_cast<const char *>(data), bytes);
        answer->tensors << t;
    }
}

// ---- following an object ---------------------------------------------------

std::unique_ptr<SamMemory> following;

// {picture u8 [n, n, 3]} -> {mask u8 [n, n], score}. With "start" there is a mask too: from it on.
void track(const AiMessage &rq, AiMessage *answer)
{
    const QJsonObject &h = rq.header;
    const auto given = [&rq](const char *name) {
        for (const AiTensor &t : rq.tensors) if (t.name == QLatin1String(name)) return t.data;
        return QByteArray();
    };
    const qint64 n = h.value(QLatin1String("size")).toInt();
    if (given("picture").size() != n * n * 3) throw Problem{QStringLiteral("the picture has a wrong size"), false, {}};
    if (h.value(QLatin1String("start")).toBool()) {
        SamMemory::Look look;
        look.size = int(n);
        for (int i = 0; i < 3; ++i) {
            look.mean[i] = float(h.value(QLatin1String("mean")).toArray().at(i).toDouble());
            look.dev[i] = float(h.value(QLatin1String("dev")).toArray().at(i).toDouble());
        }
        for (const auto &[key, to] : {std::pair{"memory", &look.memory}, {"times", &look.times}}) {
            QFile f(h.value(QLatin1String(key)).toString());
            if (f.open(QIODevice::ReadOnly)) *to = f.read(1 << 20);
        }
        if (const QString why = SamMemory::problem(look); !why.isEmpty()) throw Problem{why, false, {}};
        if (given("mask").size() != n * n) throw Problem{QStringLiteral("the mask has a wrong size"), false, {}};
        following = std::make_unique<SamMemory>(look, [model = h.value(QLatin1String("model")).toString()](const QString &net, const QList<AiTensor> &in, const QStringList &out) {
            AiMessage ask, got;
            ask.header = {{QStringLiteral("model"), model + QLatin1Char('/') + net}, {QStringLiteral("outputs"), QJsonArray::fromStringList(out)}};
            ask.tensors = in;
            runModel(ask, &got);
            return got.tensors;
        });
        following->start(given("picture"), given("mask"));
        return;
    }
    // (the process that knew it is gone)
    if (!following) throw Problem{QStringLiteral("nothing is being followed"), false, {{QStringLiteral("forgotten"), true}}};
    if (std::any_of(models.begin(), models.end(), [](const auto &m) { return m.gpu; })) testFull(QStringLiteral("/next"));
    const SamMemory::Seen s = following->next(given("picture"));
    answer->tensors << AiTensor{QStringLiteral("mask"), QStringLiteral("u8"), {n, n}, s.mask};
    answer->header[QStringLiteral("score")] = double(s.score);
}

// ---- messages --------------------------------------------------------------

std::mutex mutex;
std::condition_variable arrived;
std::deque<AiMessage> inbox;

// Its own thread, so that the end of the editor (stdin closes) ends this
// process at once, also in the middle of a run.
void readInput()
{
    AiMessageReader reader;
    std::vector<char> buf(1024 * 1024);
    for (;;) {
        const ssize_t n = ::read(STDIN_FILENO, buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) _exit(0);
        reader.feed(QByteArray(buf.data(), qsizetype(n)));
        AiMessage m;
        while (reader.next(&m)) {
            const std::lock_guard<std::mutex> l(mutex);
            inbox.push_back(m);
            arrived.notify_one();
        }
        if (!reader.error().isEmpty()) {
            fprintf(stderr, "ai-worker: broken input: %s\n", qPrintable(reader.error()));
            _exit(2);
        }
    }
}

void send(int fd, const QByteArray &bytes)
{
    for (qsizetype at = 0; at < bytes.size();) {
        const ssize_t n = ::write(fd, bytes.constData() + at, size_t(bytes.size() - at));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) _exit(0);           // the editor is gone
        at += n;
    }
}
}

QString AiWorker::vulkanName(const QJsonObject &want)
{
    try {
        const QList<Gpu> all = vulkanDevices();
        const int i = findGpu(all, want);
        return i < 0 ? QString() : all[i].name;
    } catch (const Problem &) {
        return {};
    }
}

int AiWorker::run(int, char **)
{
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, SIG_IGN);            // Ctrl+C in the editor's terminal: the editor ends us
    // Before anything of ONNX Runtime is loaded: the official builds (and the
    // GPU plugin) report their use to Microsoft unless this is set.
    setenv("ORT_DISABLE_TELEMETRY", "1", 1);
    setenv("VK_LOADER_DEBUG", "driver", 1);     // see DeviceNote
    setpriority(PRIO_PROCESS, 0, 10);
    // When the memory runs out, this process goes, not the editor.
    if (FILE *f = fopen("/proc/self/oom_score_adj", "w")) { fputs("500", f); fclose(f); }
    // Whatever a library prints must not get between the answers.
    const int out = dup(STDOUT_FILENO);
    dup2(STDERR_FILENO, STDOUT_FILENO);
    std::thread(readInput).detach();

    for (;;) {
        AiMessage rq;
        {
            std::unique_lock<std::mutex> l(mutex);
            arrived.wait(l, [] { return !inbox.empty(); });
            rq = std::move(inbox.front());
            inbox.pop_front();
        }
        AiMessage answer;
        QElapsedTimer clock;
        clock.start();
        const QString cmd = rq.header.value(QLatin1String("cmd")).toString();
        Problem bad;
        try {
            if (cmd == QLatin1String("load")) {
                load(rq.header, &answer);
            } else if (cmd == QLatin1String("run")) {
                runModel(rq, &answer);
            } else if (cmd == QLatin1String("track")) {
                track(rq, &answer);
            } else if (cmd == QLatin1String("unload")) {
                const Model m = models.take(rq.header.value(QLatin1String("model")).toString());
                if (m.session) ort->ReleaseSession(m.session);
            } else if (cmd != QLatin1String("ping")) {
                bad.text = QStringLiteral("unknown command");
            }
        } catch (const Problem &p) {
            bad = p;
        } catch (const std::bad_alloc &) {
            bad.text = QStringLiteral("not enough memory");
        }
        if (bad.text.isEmpty()) {
            answer.header[QStringLiteral("ok")] = true;
        } else {
            answer = AiMessage();
            answer.header = bad.more;
            answer.header[QStringLiteral("error")] = bad.text;
            if (bad.gpu) answer.header[QStringLiteral("gpu")] = true;
        }
        answer.header[QStringLiteral("id")] = rq.header.value(QLatin1String("id"));
        answer.header[QStringLiteral("ms")] = double(clock.nsecsElapsed()) / 1e6;
        QString why;
        QByteArray bytes = answer.encode(&why);
        if (bytes.isEmpty()) {
            answer.tensors.clear();
            answer.header.remove(QStringLiteral("ok"));
            answer.header[QStringLiteral("error")] = QStringLiteral("the result cannot be sent: ") + why;
            bytes = answer.encode();
        }
        send(out, bytes);
    }
}
