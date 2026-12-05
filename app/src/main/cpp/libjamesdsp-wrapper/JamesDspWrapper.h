#ifndef DSPHOST_H
#define DSPHOST_H

#include <jni.h>

#include "fgsbass/FgsBassProcessor.h"

typedef struct
{
    void* dsp;
    JNIEnv* env;
    jobject callbackInterface;
    /* FGSBass psychoacoustic bass extension, owned by this wrapper instance. */
    fgsbass::Processor* fgsbass;
} JamesDspWrapper;

#endif // DSPHOST_H
