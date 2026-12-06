#include <android/log.h>

#define TAG "JamesDspWrapper_JNI"
#include <Log.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <jni.h>

#include "JamesDspWrapper.h"

extern "C" {
#include <jdsp_header.h>
}

// C interop
inline JamesDSPLib* cast(void* raw){
    if(raw == nullptr)
    {
        LOGE("JamesDspWrapper::cast: JamesDSPLib pointer is NULL")
    }
    return static_cast<JamesDSPLib*>(raw);
}

inline JamesDspWrapper* castWrapper(jlong raw){
    if(raw == 0)
    {
        LOGE("JamesDspWrapper::castWrapper: JamesDspWrapper pointer is NULL")
    }
    return reinterpret_cast<JamesDspWrapper*>(raw);
}

#define RETURN_IF_NULL(name, retval) \
    if(name == nullptr)      \
        return retval;

#define DECLARE_WRAPPER(retval) \
     if(self == 0L) \
        return retval; \
     auto* wrapper = castWrapper(self); \
     RETURN_IF_NULL(wrapper, retval)

#define DECLARE_DSP(retval) \
    DECLARE_WRAPPER(retval) \
    auto* dsp = cast(wrapper->dsp); \
    RETURN_IF_NULL(dsp, retval)

#define DECLARE_WRAPPER_V DECLARE_WRAPPER()
#define DECLARE_DSP_V DECLARE_DSP()
#define DECLARE_WRAPPER_B DECLARE_WRAPPER(false)
#define DECLARE_DSP_B DECLARE_DSP(false)

namespace {

/* The whole wrapper pipeline works on interleaved stereo frames. */
constexpr int kInterleavedChannels = 2;
/* Frames converted per iteration when bridging integer PCM to the float DSP. */
constexpr int kFgsBassChunkFrames = 256;

/** Number of usable samples of a JNI array, honouring an optional length hint. */
jsize resolveSampleCount(JNIEnv* env, jarray array, jint size)
{
    const jsize arrayLength = env->GetArrayLength(array);
    if (size >= 0 && size < arrayLength)
        return size;
    return arrayLength;
}

/** Clamps an offset into the valid range of the array. */
jsize resolveOffset(jint offset, jsize length)
{
    if (offset < 0)
        return 0;
    if (offset > length)
        return length;
    return offset;
}

/** Runs FGSBass on int16 PCM, chunk by chunk, without allocating on the audio thread. */
void applyFgsBassShort(fgsbass::Processor* processor, jshort* samples, int frames)
{
    if (processor == nullptr || !processor->isEnabled() || samples == nullptr || frames <= 0)
        return;

    float chunk[kFgsBassChunkFrames * kInterleavedChannels];
    int remaining = frames;

    while (remaining > 0) {
        const int count = remaining < kFgsBassChunkFrames ? remaining : kFgsBassChunkFrames;
        const int sampleCount = count * kInterleavedChannels;

        for (int i = 0; i < sampleCount; ++i)
            chunk[i] = static_cast<float>(samples[i]) * (1.0f / 32768.0f);

        processor->process(chunk, count, kInterleavedChannels);

        for (int i = 0; i < sampleCount; ++i) {
            float value = chunk[i];
            if (value > 1.0f)
                value = 1.0f;
            else if (value < -1.0f)
                value = -1.0f;
            samples[i] = static_cast<jshort>(std::lrintf(value * 32767.0f));
        }

        samples += sampleCount;
        remaining -= count;
    }
}

/** Runs FGSBass on int32 PCM. */
void applyFgsBassInt(fgsbass::Processor* processor, jint* samples, int frames)
{
    if (processor == nullptr || !processor->isEnabled() || samples == nullptr || frames <= 0)
        return;

    float chunk[kFgsBassChunkFrames * kInterleavedChannels];
    int remaining = frames;

    while (remaining > 0) {
        const int count = remaining < kFgsBassChunkFrames ? remaining : kFgsBassChunkFrames;
        const int sampleCount = count * kInterleavedChannels;

        for (int i = 0; i < sampleCount; ++i)
            chunk[i] = static_cast<float>(static_cast<double>(samples[i]) / 2147483648.0);

        processor->process(chunk, count, kInterleavedChannels);

        for (int i = 0; i < sampleCount; ++i) {
            float value = chunk[i];
            if (value > 1.0f)
                value = 1.0f;
            else if (value < -1.0f)
                value = -1.0f;
            samples[i] = static_cast<jint>(std::lrintf(static_cast<double>(value) * 2147483647.0));
        }

        samples += sampleCount;
        remaining -= count;
    }
}

} // namespace

extern "C" JNIEXPORT jlong JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_alloc(JNIEnv *env, jobject obj, jobject callback)
{
    auto* self = new (std::nothrow) JamesDspWrapper();
    if (self == nullptr)
    {
        LOGE("JamesDspWrapper::ctor: Failed to allocate wrapper object");
        return 0;
    }

    self->callbackInterface = env->NewGlobalRef(callback);
    self->env = env;
    if (self->callbackInterface == nullptr)
    {
        LOGE("JamesDspWrapper::ctor: Failed to create callback global reference");
        delete self;
        return 0;
    }

    auto* _dsp = static_cast<JamesDSPLib*>(malloc(sizeof(JamesDSPLib)));
    if (_dsp == nullptr)
    {
        LOGE("JamesDspWrapper::ctor: Failed to allocate memory for libjamesdsp class object");
        env->DeleteGlobalRef(self->callbackInterface);
        delete self;
        return 0;
    }
    memset(_dsp, 0, sizeof(JamesDSPLib));

    JamesDSPGlobalMemoryAllocation();
    JamesDSPInit(_dsp, 128, 48000);

    if(!JamesDSPGetMutexStatus(_dsp))
    {
        LOGE("JamesDspWrapper::ctor: JamesDSPGetMutexStatus returned false. "
                    "Cannot run safely in multi-threaded environment.");
        JamesDSPFree(_dsp);
        free(_dsp);
        JamesDSPGlobalMemoryDeallocation();
        env->DeleteGlobalRef(self->callbackInterface);
        delete self;
        return 0;
    }

    self->dsp = _dsp;

    // FGSBass starts bypassed; the engine pushes the preference state after init.
    self->fgsbass = new (std::nothrow) fgsbass::Processor();
    if (self->fgsbass == nullptr)
    {
        LOGE("JamesDspWrapper::ctor: Failed to allocate FGSBass processor");
        JamesDSPFree(_dsp);
        free(_dsp);
        self->dsp = nullptr;
        JamesDSPGlobalMemoryDeallocation();
        env->DeleteGlobalRef(self->callbackInterface);
        delete self;
        return 0;
    }
    self->fgsbass->setSampleRate(48000.0f);
    self->fgsbass->configure(false, fgsbass::kDefaultFrequencyHz, fgsbass::kDefaultHarmonicsGainDb,
                             fgsbass::kDefaultDecay, fgsbass::kDefaultDynamics, true);

    LOGD("JamesDspWrapper::ctor: memory allocated at %lx", (long)self);
    return (long)self;
}

extern "C" JNIEXPORT void JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_free(JNIEnv *env, jobject obj, jlong self)
{
    DECLARE_DSP_V

    LOGD("JamesDspWrapper::dtor: freeing memory allocated at %lx", (long)self);

    JamesDSPFree(dsp);
    free(dsp);
    wrapper->dsp = nullptr;

    delete wrapper->fgsbass;
    wrapper->fgsbass = nullptr;

    JamesDSPGlobalMemoryDeallocation();

    env->DeleteGlobalRef(wrapper->callbackInterface);
    delete wrapper;

    LOGD("JamesDspWrapper::dtor: memory freed");
}

extern "C" JNIEXPORT jint JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_getBenchmarkSize(JNIEnv *env, jobject obj) {
    return MAX_BENCHMARK;
}

extern "C" JNIEXPORT void JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_runBenchmark(JNIEnv *env, jobject obj, jdoubleArray jc0, jdoubleArray jc1)
{
    LOGD("JamesDspWrapper::runBenchmark: started");

    auto c0 = env->GetDoubleArrayElements(jc0, nullptr);
    auto c1 = env->GetDoubleArrayElements(jc1, nullptr);

    JamesDSP_Start_benchmark();
    JamesDSP_Save_benchmark(c0, c1);

    env->ReleaseDoubleArrayElements(jc0, c0, 0);
    env->ReleaseDoubleArrayElements(jc1, c1, 0);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_setFgsBass(JNIEnv *env, jobject obj, jlong self,
                                                                          jboolean enable, jfloat frequencyHz,
                                                                          jfloat harmonicsGainDb, jfloat decay,
                                                                          jfloat dynamics)
{
    DECLARE_WRAPPER_B
    RETURN_IF_NULL(wrapper->fgsbass, false)

    wrapper->fgsbass->configure(enable, frequencyHz, harmonicsGainDb, decay, dynamics, true);
    return true;
}

extern "C" JNIEXPORT void JNICALL Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_loadBenchmark(JNIEnv *env, jobject obj, jdoubleArray jc0, jdoubleArray jc1)
{
    LOGD("JamesDspWrapper::loadBenchmark: loading data");

    auto c0 = env->GetDoubleArrayElements(jc0, nullptr);
    auto c1 = env->GetDoubleArrayElements(jc1, nullptr);

    JamesDSP_Load_benchmark(c0, c1);

    env->ReleaseDoubleArrayElements(jc0, c0, JNI_ABORT);
    env->ReleaseDoubleArrayElements(jc1, c1, JNI_ABORT);
}

extern "C"
JNIEXPORT void JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_setSamplingRate(JNIEnv *env,
                                                                                 jobject obj,
                                                                                 jlong self,
                                                                                 jfloat sample_rate,
                                                                                 jboolean force_refresh)
{
    DECLARE_DSP_V
    JamesDSPSetSampleRate(dsp, sample_rate, force_refresh);

    // FGSBass must follow the engine sample rate or its crossovers drift.
    if (wrapper->fgsbass != nullptr)
        wrapper->fgsbass->setSampleRate(sample_rate);
}


extern "C" JNIEXPORT jboolean JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_isHandleValid(JNIEnv *env, jobject obj, jlong self)
{
    DECLARE_DSP_B // This macro returns false if the DSP object can't be accessed
    return true;
}

extern "C"
JNIEXPORT void JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_processInt16(JNIEnv *env, jobject obj, jlong self, jshortArray inputObj, jshortArray outputObj, jint offset, jint size)
{
    DECLARE_DSP_V

    const jsize inputLength = resolveSampleCount(env, inputObj, size);
    const jsize startOffset = resolveOffset(offset, inputLength);
    const int frames = static_cast<int>((inputLength - startOffset) / kInterleavedChannels);
    if(frames <= 0)
        return;

    auto input = env->GetShortArrayElements(inputObj, nullptr);
    auto output = env->GetShortArrayElements(outputObj, nullptr);

    // FGSBass first: the residual must pass through the limiter that follows.
    applyFgsBassShort(wrapper->fgsbass, input + startOffset, frames);

    dsp->processInt16Multiplexd(dsp, input + startOffset, output, frames);
    env->ReleaseShortArrayElements(inputObj, input, JNI_ABORT);
    env->ReleaseShortArrayElements(outputObj, output, 0);
}

extern "C"
JNIEXPORT void JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_processInt32(JNIEnv *env, jobject obj, jlong self, jintArray inputObj, jintArray outputObj, jint offset, jint size)
{
    DECLARE_DSP_V

    const jsize inputLength = resolveSampleCount(env, inputObj, size);
    const jsize startOffset = resolveOffset(offset, inputLength);
    const int frames = static_cast<int>((inputLength - startOffset) / kInterleavedChannels);
    if(frames <= 0)
        return;

    auto input = env->GetIntArrayElements(inputObj, nullptr);
    auto output = env->GetIntArrayElements(outputObj, nullptr);

    applyFgsBassInt(wrapper->fgsbass, input + startOffset, frames);

    dsp->processInt32Multiplexd(dsp, input + startOffset, output, frames);
    env->ReleaseIntArrayElements(inputObj, input, JNI_ABORT);
    env->ReleaseIntArrayElements(outputObj, output, 0);
}

extern "C"
JNIEXPORT jbooleanArray JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_processInt24Packed(JNIEnv *env, jobject obj, jlong self, jbooleanArray inputObj)
{
    /* We need to use jbooleanArray (= unsigned 8-bit) instead of jbyteArray (= signed 8-bit) here! */

    // Return inputObj if DECLARE failed
    DECLARE_DSP(inputObj)

    auto inputLength = env->GetArrayLength(inputObj);
    auto outputObj = env->NewBooleanArray(inputLength);

    auto input = env->GetBooleanArrayElements(inputObj, nullptr);
    auto output = env->GetBooleanArrayElements(outputObj, nullptr);
    dsp->processInt24PackedMultiplexd(dsp, input, output, inputLength / 2);
    env->ReleaseBooleanArrayElements(inputObj, input, JNI_ABORT);
    env->ReleaseBooleanArrayElements(outputObj, output, 0);
    return outputObj;
}

extern "C"
JNIEXPORT jintArray JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_processInt8U24(JNIEnv *env, jobject obj, jlong self, jintArray inputObj)
{
    // Return inputObj if DECLARE failed
    DECLARE_DSP(inputObj)

    auto inputLength = env->GetArrayLength(inputObj);
    auto outputObj = env->NewIntArray(inputLength);

    auto input = env->GetIntArrayElements(inputObj, nullptr);
    auto output = env->GetIntArrayElements(outputObj, nullptr);
    dsp->processInt8_24Multiplexd(dsp, input, output, inputLength / 2);
    env->ReleaseIntArrayElements(inputObj, input, JNI_ABORT);
    env->ReleaseIntArrayElements(outputObj, output, 0);
    return outputObj;
}

extern "C"
JNIEXPORT void JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_processFloat(JNIEnv *env, jobject obj, jlong self, jfloatArray inputObj, jfloatArray outputObj, jint offset, jint size)
{
    DECLARE_DSP_V

    const jsize inputLength = resolveSampleCount(env, inputObj, size);
    const jsize startOffset = resolveOffset(offset, inputLength);
    const int frames = static_cast<int>((inputLength - startOffset) / kInterleavedChannels);
    if(frames <= 0)
        return;

    auto input = env->GetFloatArrayElements(inputObj, nullptr);
    auto output = env->GetFloatArrayElements(outputObj, nullptr);

    // In place on the JNI staging copy: the Java array is left untouched
    // (released with JNI_ABORT below).
    if (wrapper->fgsbass != nullptr)
        wrapper->fgsbass->process(input + startOffset, frames, kInterleavedChannels);

    dsp->processFloatMultiplexd(dsp, input + startOffset, output, frames);

    env->ReleaseFloatArrayElements(inputObj, input, JNI_ABORT);
    env->ReleaseFloatArrayElements(outputObj, output, 0);
}

extern "C" JNIEXPORT jboolean JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_setLimiter(JNIEnv *env, jobject obj, jlong self, jfloat threshold, jfloat release)
{
    DECLARE_DSP_B
    JLimiterSetCoefficients(dsp, threshold, release);
    return true;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_setPostGain(JNIEnv *env, jobject obj, jlong self, jfloat gain)
{
    DECLARE_DSP_B
    JamesDSPSetPostGain(dsp, gain);
    return true;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_me_timschneeberger_rootlessjamesdsp_interop_JamesDspWrapper_setConvolver(JNIEnv *env, jobject obj, jlong self,
                                                                             jboolean enable, jfloatArray impulseResponse,
                                                                             jint irChannels, jint irFrames)
{
    DECLARE_DSP_B

    int success = 1;
    if(env->GetArrayLength(impulseResponse) <= 0)
    {
        LOGW("JamesDspWrapper::setConvolver: Impulse response array is empty. Disabling convolver");
        enable = false;
    }

    if(enable)
    {
        if(irFrames <= 0)
        {
            LOGW("JamesDspWrapper::setConvolver: Impulse response has zero frames");
        }

        LOGD("JamesDspWrapper::setConvolver: Impulse response loaded: channels=%d, frames=%d", irChannels, irFrames);

        Convolver1DDisable(dsp);

        auto* nativeImpulse = (env->GetFloatArrayElements(impulseResponse, nullptr));
        success = Convolver1DLoadImpulseResponse(dsp, nativeImpulse, irChannels, irFrames, 1);
        env->ReleaseFloatArrayElements(impulseResponse, nativeImpulse, JNI_ABORT);
    }

    if(enable)
        Convolver1DEnable(dsp);
    else
        Convolver1DDisable(dsp);

    if(success <= 0)
    {
        LOGD("JamesDspWrapper::setConvolver: Failed to update convolver. Convolver1DLoadImpulseResponse returned an error.");
        return false;
    }

    return true;
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *, void *)
{
#ifndef NO_CRASHLYTICS
    firebase::crashlytics::Initialize();
#endif
    LOGD("JNI_OnLoad called")
    return JNI_VERSION_1_6;
}
