#ifndef JAMES_DSP_WRAPPER_H
#define JAMES_DSP_WRAPPER_H

#include <jni.h>

#include <future>

#include "fgsbass/FgsBassProcessor.h"

typedef struct
{
    void* dsp;
    JNIEnv* env;
    jobject callbackInterface;
    /* FGSBass psychoacoustic bass extension, owned by this wrapper instance. */
    fgsbass::Processor* fgsbass;
} JamesDspWrapper;

#endif // JAMES_DSP_WRAPPER_H
