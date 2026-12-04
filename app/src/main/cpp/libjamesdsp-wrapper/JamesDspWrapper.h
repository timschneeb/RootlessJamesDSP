#ifndef DSPHOST_H
#define DSPHOST_H

#include <jni.h>

typedef struct
{
    void* dsp;
    JNIEnv* env;
    jobject callbackInterface;
} JamesDspWrapper;

#endif // DSPHOST_H
